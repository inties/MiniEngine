"""从 Windows 终端调用 SceneViewer 的本机 GM 命令。"""

import argparse
import ctypes
from ctypes import wintypes
import json
import math
import os
import re
import sys
import time


PIPE_ROOT = r"\\.\pipe"
PIPE_PREFIX = "MiniEngine.GM."
DEFAULT_TIMEOUT = 10.0
CLIENT_COMMANDS = {
    "list": {"name": "list", "description": "列出就绪实例。", "parameters": []},
    "wait": {"name": "wait", "description": "等待实例就绪。", "parameters": [
        {"name": "timeout", "description": "最长等待秒数。", "positional": False},
    ]},
}
GLOBAL_OPTIONS = ("--pid", "--json")
PIPE_BUFFER_SIZE = 65536

kernel = ctypes.WinDLL("kernel32", use_last_error=True)
kernel.CreateFileW.argtypes = (
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
)
kernel.CreateFileW.restype = wintypes.HANDLE
kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
kernel.GetNamedPipeServerProcessId.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.ULONG))
kernel.PeekNamedPipe.argtypes = (
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD, wintypes.LPVOID,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
)
kernel.LocalFree.argtypes = (wintypes.HLOCAL,)
kernel.LocalFree.restype = wintypes.HLOCAL
INVALID_HANDLE = wintypes.HANDLE(-1).value


class GMError(Exception):
    pass


class ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        raise GMError(message)

    def _parse_optional(self, token):
        # argparse 默认会把 -1e-6 和 -1. 误判为选项。
        if token.startswith("-") and not token.startswith("--"):
            try:
                number(token)
            except ValueError:
                pass
            else:
                return None
        return super()._parse_optional(token)


def list_instances():
    pattern = re.compile(re.escape(PIPE_PREFIX) + r"([1-9]\d*)", re.ASCII)
    return sorted(int(match[1]) for name in os.listdir(PIPE_ROOT)
                  if (match := pattern.fullmatch(name)))


def single_instance(instances):
    if len(instances) > 1:
        raise GMError("有多个 SceneViewer 实例，请用 --pid 指定 PID。"
                      + "、".join(map(str, instances)))
    return instances[0] if instances else None


def select_instance(pid):
    if pid is not None:
        return pid
    target = single_instance(list_instances())
    if target is None:
        raise GMError("没有就绪的 SceneViewer 实例。可用 wait 等待。")
    return target


def request(pid, command, args, deadline):
    import msvcrt

    message = (json.dumps({"command": command, "args": args}, ensure_ascii=False,
                          allow_nan=False) + "\n").encode("utf-8")
    if len(message) > PIPE_BUFFER_SIZE:
        raise GMError("命令超过管道消息大小。")

    name = PIPE_ROOT + "\\" + PIPE_PREFIX + str(pid)
    while True:
        handle = kernel.CreateFileW(name, 0xC0000000, 0, None, 3, 0, None)
        if handle != INVALID_HANDLE:
            break
        error = ctypes.get_last_error()
        if error != 231 or time.monotonic() >= deadline:  # ERROR_PIPE_BUSY
            raise ctypes.WinError(error)
        time.sleep(0.01)

    server_pid = wintypes.ULONG()
    if not kernel.GetNamedPipeServerProcessId(handle, ctypes.byref(server_pid)):
        error = ctypes.get_last_error()
        kernel.CloseHandle(handle)
        raise ctypes.WinError(error)
    if server_pid.value != pid:
        kernel.CloseHandle(handle)
        raise GMError(f"管道服务进程与 PID {pid} 不符。")

    try:
        fd = msvcrt.open_osfhandle(handle, os.O_RDWR | os.O_BINARY)
    except OSError:
        kernel.CloseHandle(handle)
        raise

    with os.fdopen(fd, "r+b", buffering=0) as pipe:
        pipe.write(message)
        response = bytearray()
        available = wintypes.DWORD()
        while time.monotonic() < deadline:
            if not kernel.PeekNamedPipe(handle, None, 0, None, ctypes.byref(available), None):
                raise ctypes.WinError(ctypes.get_last_error())
            if available.value:
                response.extend(pipe.read(min(available.value, 4096)))
                if b"\n" in response:
                    return json.loads(response.partition(b"\n")[0])
            else:
                time.sleep(0.01)
    raise GMError(f"等待 PID {pid} 响应超时。")


def wait_for_instance(pid, timeout):
    if not math.isfinite(timeout) or timeout <= 0:
        raise GMError("--timeout 必须是正数。")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        target = pid if pid is not None else single_instance(list_instances())
        if target is not None:
            try:
                if request(target, "help", {}, deadline)["ok"]:
                    return {"pid": target}
            except OSError as error:
                if error.winerror not in (2, 109, 231, 233):
                    raise
            except GMError:
                if time.monotonic() < deadline:
                    raise
                break
        time.sleep(min(0.05, max(0, deadline - time.monotonic())))
    target = f" PID {pid}" if pid is not None else ""
    raise GMError(f"等待 SceneViewer{target} 就绪超时。")


def global_parser():
    parser = ArgumentParser(add_help=False, allow_abbrev=False)
    parser.add_argument("--pid", type=int)
    parser.add_argument("--json", action="store_true")
    return parser


def number(text):
    value = float(text)
    if not math.isfinite(value):
        raise ValueError(text)
    return value


def command_arguments(description, argv):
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
        if parameter["type"] == "float3":
            options.update(nargs=3, type=number)
        elif parameter["type"] == "path":
            options["type"] = os.path.abspath
        parser.add_argument(name, **options)
    return {name: value for name, value in vars(parser.parse_args(argv)).items() if value is not None}


def execute(argv):
    try:
        options, remaining = global_parser().parse_known_args(argv)
        if options.pid is not None and options.pid <= 0:
            raise GMError("--pid 必须是正整数。")
        if not remaining:
            raise GMError("请指定命令。")
        command, *args = remaining
        if command == "list":
            ArgumentParser(add_help=False).parse_args(args)
            result = {"pids": list_instances()}
        elif command == "wait":
            parser = ArgumentParser(add_help=False, allow_abbrev=False)
            parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT)
            result = wait_for_instance(options.pid, parser.parse_args(args).timeout)
        elif command == "help" and len(args) == 1 and args[0] in CLIENT_COMMANDS:
            result = CLIENT_COMMANDS[args[0]]
        else:
            pid = select_instance(options.pid)
            deadline = time.monotonic() + DEFAULT_TIMEOUT
            metadata = request(pid, "help", {"command": command}, deadline)
            if not metadata["ok"]:
                return metadata
            reply = request(pid, command, command_arguments(metadata["result"], args), deadline)
            if command == "help" and not args and reply["ok"]:
                reply["result"] = [*CLIENT_COMMANDS.values(), *reply["result"]]
            return reply
        return {"ok": True, "result": result}
    except (GMError, OSError, ValueError) as error:
        return {"ok": False, "error": str(error)}


def print_help(description):
    print(f'{description["name"]}  {description["description"]}')
    for parameter in description["parameters"]:
        prefix = "" if parameter["positional"] else "--"
        print(f'  {prefix}{parameter["name"]}    {parameter["description"]}')


def show_result(reply, json_output):
    if json_output:
        print(json.dumps(reply, ensure_ascii=sys.stdout.encoding is None
                         or "utf" not in sys.stdout.encoding.lower()))
    elif not reply["ok"]:
        print(reply["error"], file=sys.stderr)
    else:
        result = reply["result"]
        if isinstance(result, list):
            # 客户端和服务端命令使用同一帮助格式。
            for description in result:
                print_help(description)
        elif "parameters" in result:
            print_help(result)
        else:
            for name, value in result.items():
                print(f"{name}: {value}")
    return 0 if reply["ok"] else 1


def split_windows(line):
    split = ctypes.WinDLL("shell32", use_last_error=True).CommandLineToArgvW
    split.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int))
    split.restype = ctypes.POINTER(wintypes.LPWSTR)
    count = ctypes.c_int()
    argv = split("gm " + line, ctypes.byref(count))
    if not argv:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return argv[1:count.value]
    finally:
        kernel.LocalFree(ctypes.cast(argv, wintypes.HLOCAL))


def interactive():
    try:
        from prompt_toolkit import PromptSession
        from prompt_toolkit.completion import Completer, Completion
    except ImportError:
        print("请先安装依赖。python -m pip install -r MiniEngine/Tools/gm/requirements.txt",
              file=sys.stderr)
        return 1

    class GMCompleter(Completer):
        def get_completions(self, document, complete_event):
            del complete_event
            line = document.text_before_cursor
            word = document.get_word_before_cursor(WORD=True)
            descriptions = {}
            tokens = split_windows(line)
            if word.startswith("-"):
                tokens = tokens[:-1]
            try:
                options, args = global_parser().parse_known_args(tokens)
            except GMError:
                return
            try:
                pid = select_instance(options.pid)
                reply = request(pid, "help", {}, time.monotonic() + 0.3)
                if reply["ok"]:
                    descriptions = {item["name"]: item for item in reply["result"]}
            except (GMError, OSError, ValueError):
                pass

            candidates = list(GLOBAL_OPTIONS)
            if not args or (len(args) == 1 and word == args[0]):
                candidates.extend((*CLIENT_COMMANDS, "exit", *descriptions))
            elif args[0] == "wait":
                candidates.append("--timeout")
            elif args[0] in descriptions:
                parameters = descriptions[args[0]]["parameters"]
                candidates.extend("--" + p["name"] for p in parameters if not p["positional"])
                if args[0] == "help":
                    candidates.extend((*CLIENT_COMMANDS, *descriptions))

            for item in dict.fromkeys(candidates):
                if item.startswith(word):
                    yield Completion(item, start_position=-len(word))

    prompt = PromptSession(completer=GMCompleter(), complete_while_typing=False)
    while True:
        try:
            argv = split_windows(prompt.prompt("gm> "))
            if not argv:
                continue
            if argv == ["exit"]:
                return 0
            show_result(execute(argv), "--json" in argv)
        except EOFError:
            return 0
        except KeyboardInterrupt:
            continue


if __name__ == "__main__":
    sys.stdout.reconfigure(errors="backslashreplace")
    if len(sys.argv) == 1:
        sys.exit(interactive())
    sys.exit(show_result(execute(sys.argv[1:]), "--json" in sys.argv[1:]))

