"""从 Windows 终端调用 MiniEngine 本机 GM 命令。"""

import argparse
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
import json
import math
import os
import sys
import time
from typing import Any

from transport import (
    AmbiguousInstanceError,
    InstanceTimeoutError,
    NoInstanceError,
    TransportError,
    list_instances,
    select_instance,
    send_request,
    wait_for_instance,
)


_kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
_kernel32.LocalFree.argtypes = (wintypes.HLOCAL,)
_kernel32.LocalFree.restype = wintypes.HLOCAL

_shell32 = ctypes.WinDLL("shell32", use_last_error=True)
_shell32.CommandLineToArgvW.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int))
_shell32.CommandLineToArgvW.restype = ctypes.POINTER(wintypes.LPWSTR)


def split_windows_command_line(line):
    count = ctypes.c_int()
    argv = _shell32.CommandLineToArgvW("gm " + line, ctypes.byref(count))
    if not argv:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return argv[1:count.value]
    finally:
        _kernel32.LocalFree(ctypes.cast(argv, wintypes.HLOCAL))


DEFAULT_TIMEOUT = 10.0
GLOBAL_OPTIONS = ("--pid", "--json")
METADATA_CACHE_TTL = 5.0

CLIENT_COMMANDS = {
    "list": {
        "name": "list",
        "description": "列出就绪实例。",
        "parameters": [],
    },
    "wait": {
        "name": "wait",
        "description": "等待实例就绪。",
        "parameters": [
            {
                "name": "timeout",
                "type": "number",
                "description": "最长等待秒数。",
                "required": False,
                "positional": False,
            },
        ],
    },
    "help": {
        "name": "help",
        "description": "查询可用命令或参数。",
        "parameters": [
            {
                "name": "command",
                "type": "string",
                "description": "要查询的命令名。",
                "required": False,
                "positional": True,
            },
        ],
    },
}


class GMError(Exception):
    pass


@dataclass
class ExecutionResult:
    reply: dict[str, Any]
    view: str = "data"  # "data" | "help"


def parse_number(text):
    value = float(text)
    if not math.isfinite(value):
        raise ValueError(text)
    return value


def parse_bool(text):
    lowered = text.lower()
    if lowered in ("true", "1", "yes", "on"):
        return True
    if lowered in ("false", "0", "no", "off"):
        return False
    raise ValueError(text)


PARAMETER_TYPES = {
    "string": {"type": str},
    "path": {"type": os.path.abspath},
    "float3": {"nargs": 3, "type": parse_number},
    "number": {"type": parse_number},
    "int": {"type": int},
    "bool": {"type": parse_bool},
}


class ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        raise GMError(message)

    def _parse_optional(self, token):
        # argparse 默认会把 -1e-6 和 -1. 误判为选项。
        if token.startswith("-") and not token.startswith("--"):
            try:
                parse_number(token)
            except ValueError:
                pass
            else:
                return None
        return super()._parse_optional(token)


def global_parser():
    parser = ArgumentParser(add_help=False, allow_abbrev=False)
    parser.add_argument("--pid", type=int)
    parser.add_argument("--json", action="store_true")
    return parser


def parse_command_arguments(description, argv):
    parser = ArgumentParser(prog="gm " + description["name"], add_help=False, allow_abbrev=False)
    for parameter in description["parameters"]:
        name = parameter["name"]
        options = {}
        if parameter["positional"]:
            if not parameter["required"]:
                options["nargs"] = "?"
        else:
            name = "--" + name
            options["required"] = parameter["required"]
        type_spec = PARAMETER_TYPES.get(parameter["type"])
        if type_spec is None:
            raise GMError(f"不支持的参数类型：{parameter['type']}")
        options.update(type_spec)
        parser.add_argument(name, **options)
    return {name: value for name, value in vars(parser.parse_args(argv)).items() if value is not None}


def format_transport_error(error):
    if isinstance(error, AmbiguousInstanceError):
        return "有多个 MiniEngine GM 实例，请用 --pid 指定 PID。" + "、".join(map(str, error.pids))
    if isinstance(error, NoInstanceError):
        return "没有就绪的 MiniEngine GM 实例。可用 wait 等待。"
    if isinstance(error, InstanceTimeoutError):
        target = f" PID {error.pid}" if error.pid is not None else ""
        return f"等待 MiniEngine GM 实例{target} 就绪超时。"
    return str(error)


class GMClient:
    """管理与本机 GM 实例的命令元数据缓存和统一命令调度。"""

    def __init__(self, cache_ttl=METADATA_CACHE_TTL):
        self._cache_ttl = cache_ttl
        self._metadata_cache = {}
        self._local_handlers = {
            "list": self._run_list,
            "wait": self._run_wait,
            "help": self._run_help,
        }

    def _probe_ready(self, pid, deadline):
        reply = send_request(pid, "help", {}, deadline)
        if reply["ok"]:
            self._metadata_cache[pid] = (
                time.monotonic(),
                {item["name"]: item for item in reply["result"]},
            )
            return True
        return False

    def fetch_server_commands(self, pid, deadline, force_refresh=False):
        now = time.monotonic()
        if not force_refresh:
            cached = self._metadata_cache.get(pid)
            if cached is not None and now - cached[0] < self._cache_ttl:
                return cached[1]
        reply = send_request(pid, "help", {}, deadline)
        if not reply["ok"]:
            raise GMError(reply["error"])
        commands = {item["name"]: item for item in reply["result"]}
        self._metadata_cache[pid] = (time.monotonic(), commands)
        return commands

    def list_available_commands(self, pid=None, timeout=0.3):
        commands = dict(CLIENT_COMMANDS)
        try:
            target = select_instance(pid)
            commands.update(self.fetch_server_commands(target, time.monotonic() + timeout))
        except (GMError, TransportError, OSError, ValueError):
            pass
        return commands

    def _run_list(self, pid, parsed):
        del pid, parsed
        return ExecutionResult({"ok": True, "result": {"pids": list_instances()}})

    def _run_wait(self, pid, parsed):
        timeout = parsed.get("timeout", DEFAULT_TIMEOUT)
        if not math.isfinite(timeout) or timeout <= 0:
            raise GMError("--timeout 必须是正数。")
        ready_pid = wait_for_instance(pid, timeout, self._probe_ready)
        return ExecutionResult({"ok": True, "result": {"pid": ready_pid}})

    def _run_help(self, pid, parsed):
        target_cmd = parsed.get("command")
        deadline = time.monotonic() + DEFAULT_TIMEOUT

        if target_cmd is not None:
            if target_cmd in CLIENT_COMMANDS:
                return ExecutionResult({"ok": True, "result": CLIENT_COMMANDS[target_cmd]}, view="help")
            target_pid = select_instance(pid)
            reply = send_request(target_pid, "help", {"command": target_cmd}, deadline)
            return ExecutionResult(reply, view="help")

        merged = dict(CLIENT_COMMANDS)
        try:
            target_pid = select_instance(pid)
            server_commands = self.fetch_server_commands(target_pid, deadline, force_refresh=True)
            for name, description in server_commands.items():
                if name not in CLIENT_COMMANDS:
                    merged[name] = description
        except NoInstanceError:
            if pid is not None:
                raise
        return ExecutionResult({"ok": True, "result": list(merged.values())}, view="help")

    def execute(self, command_argv, pid=None):
        try:
            if pid is not None and pid <= 0:
                raise GMError("--pid 必须是正整数。")
            if not command_argv:
                raise GMError("请指定命令。")

            command, *args = command_argv
            local_handler = self._local_handlers.get(command)
            if local_handler is not None:
                parsed = parse_command_arguments(CLIENT_COMMANDS[command], args)
                return local_handler(pid, parsed)

            target_pid = select_instance(pid)
            deadline = time.monotonic() + DEFAULT_TIMEOUT
            server_commands = self.fetch_server_commands(target_pid, deadline)
            metadata = server_commands.get(command)
            if metadata is None:
                server_commands = self.fetch_server_commands(target_pid, deadline, force_refresh=True)
                metadata = server_commands.get(command)
            if metadata is None:
                return ExecutionResult({"ok": False, "error": f"未知命令。{command}"})

            parsed = parse_command_arguments(metadata, args)
            reply = send_request(target_pid, command, parsed, deadline)
            return ExecutionResult(reply)
        except TransportError as error:
            return ExecutionResult({"ok": False, "error": format_transport_error(error)})
        except (GMError, OSError, ValueError) as error:
            return ExecutionResult({"ok": False, "error": str(error)})


def print_help(description):
    print(f'{description["name"]}  {description["description"]}')
    for parameter in description["parameters"]:
        prefix = "" if parameter["positional"] else "--"
        print(f'  {prefix}{parameter["name"]}    {parameter["description"]}')


def render_result(outcome, json_output=False):
    reply = outcome.reply
    if json_output:
        print(
            json.dumps(
                reply,
                ensure_ascii=sys.stdout.encoding is None or "utf" not in sys.stdout.encoding.lower(),
            )
        )
    elif not reply["ok"]:
        print(reply["error"], file=sys.stderr)
    elif outcome.view == "help":
        result = reply["result"]
        if isinstance(result, list):
            for description in result:
                print_help(description)
        else:
            print_help(result)
    else:
        result = reply["result"]
        if isinstance(result, dict):
            for name, value in result.items():
                print(f"{name}: {value}")
        else:
            print(result)
    return 0 if reply["ok"] else 1


def run_cli_argv(client, argv, default_pid=None):
    json_output = False
    try:
        options, remaining = global_parser().parse_known_args(argv)
        json_output = options.json
        pid = options.pid if options.pid is not None else default_pid
        outcome = client.execute(remaining, pid=pid)
    except GMError as error:
        outcome = ExecutionResult({"ok": False, "error": str(error)})
    return render_result(outcome, json_output=json_output)


def interactive(client, default_pid=None):
    try:
        from prompt_toolkit import PromptSession
        from prompt_toolkit.completion import Completer, Completion
    except ImportError:
        print(
            "请先安装依赖。python -m pip install -r MiniEngine/Tools/gm/requirements.txt",
            file=sys.stderr,
        )
        return 1

    if default_pid is not None:
        outcome = client.execute(["wait", "--timeout", "60"], pid=default_pid)
        if not outcome.reply["ok"]:
            return render_result(outcome)

    class GMCompleter(Completer):
        def get_completions(self, document, complete_event):
            del complete_event
            line = document.text_before_cursor
            word = document.get_word_before_cursor(WORD=True)
            tokens = split_windows_command_line(line)
            if word.startswith("-"):
                tokens = tokens[:-1]
            try:
                options, args = global_parser().parse_known_args(tokens)
            except GMError:
                return

            pid = options.pid if options.pid is not None else default_pid
            commands = client.list_available_commands(pid)
            candidates = list(GLOBAL_OPTIONS)
            if not args or (len(args) == 1 and word == args[0]):
                candidates.extend((*commands, "exit"))
            elif args[0] in commands:
                parameters = commands[args[0]]["parameters"]
                candidates.extend("--" + p["name"] for p in parameters if not p["positional"])
                if args[0] == "help":
                    candidates.extend(commands)

            for item in dict.fromkeys(candidates):
                if item.startswith(word):
                    yield Completion(item, start_position=-len(word))

    prompt = PromptSession(completer=GMCompleter(), complete_while_typing=False)
    while True:
        try:
            argv = split_windows_command_line(prompt.prompt("gm> "))
            if not argv:
                continue
            if argv == ["exit"]:
                return 0
            run_cli_argv(client, argv, default_pid=default_pid)
        except EOFError:
            return 0
        except KeyboardInterrupt:
            continue


def main(argv):
    client = GMClient()
    if not argv:
        return interactive(client)
    if argv[0] == "--interactive":
        parser = argparse.ArgumentParser(prog="gm --interactive", allow_abbrev=False)
        parser.add_argument("--pid", type=int, required=True)
        options = parser.parse_args(argv[1:])
        if options.pid <= 0:
            parser.error("--pid 必须是正整数。")
        return interactive(client, default_pid=options.pid)
    return run_cli_argv(client, argv)


if __name__ == "__main__":
    sys.stdout.reconfigure(errors="backslashreplace")
    sys.exit(main(sys.argv[1:]))
