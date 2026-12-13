"""Windows 命名管道传输与本机实例发现封装。"""

import ctypes
from ctypes import wintypes
import json
import math
import msvcrt
import os
import re
import time


PIPE_ROOT = r"\\.\pipe"
PIPE_PREFIX = "MiniEngine.GM."
PIPE_BUFFER_SIZE = 65536

_kernel = ctypes.WinDLL("kernel32", use_last_error=True)
_kernel.CreateFileW.argtypes = (
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
)
_kernel.CreateFileW.restype = wintypes.HANDLE
_kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
_kernel.GetNamedPipeServerProcessId.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.ULONG))
_kernel.PeekNamedPipe.argtypes = (
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD, wintypes.LPVOID,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
)

INVALID_HANDLE = wintypes.HANDLE(-1).value


class TransportError(Exception):
    pass


class NoInstanceError(TransportError):
    pass


class AmbiguousInstanceError(TransportError):
    def __init__(self, pids):
        self.pids = list(pids)
        super().__init__(f"发现多个活跃实例: {self.pids}")


class InstanceTimeoutError(TransportError):
    def __init__(self, pid=None):
        self.pid = pid
        target = f" PID {pid}" if pid is not None else ""
        super().__init__(f"等待实例{target} 就绪超时。")


def list_instances(pipe_prefix=PIPE_PREFIX):
    pattern = re.compile(re.escape(pipe_prefix) + r"([1-9]\d*)", re.ASCII)
    return sorted(
        int(match[1])
        for name in os.listdir(PIPE_ROOT)
        if (match := pattern.fullmatch(name))
    )


def select_instance(pid=None, pipe_prefix=PIPE_PREFIX):
    if pid is not None:
        return pid
    instances = list_instances(pipe_prefix)
    if not instances:
        raise NoInstanceError("没有活跃的本机管道实例。")
    if len(instances) > 1:
        raise AmbiguousInstanceError(instances)
    return instances[0]


def send_request(pid, command, args, deadline, pipe_prefix=PIPE_PREFIX):
    message = (
        json.dumps({"command": command, "args": args}, ensure_ascii=False, allow_nan=False) + "\n"
    ).encode("utf-8")
    if len(message) > PIPE_BUFFER_SIZE:
        raise TransportError("命令超过管道消息大小。")

    name = PIPE_ROOT + "\\" + pipe_prefix + str(pid)
    while True:
        handle = _kernel.CreateFileW(name, 0xC0000000, 0, None, 3, 0, None)
        if handle != INVALID_HANDLE:
            break
        error = ctypes.get_last_error()
        if error != 231 or time.monotonic() >= deadline:  # ERROR_PIPE_BUSY
            raise ctypes.WinError(error)
        time.sleep(0.01)

    server_pid = wintypes.ULONG()
    if not _kernel.GetNamedPipeServerProcessId(handle, ctypes.byref(server_pid)):
        error = ctypes.get_last_error()
        _kernel.CloseHandle(handle)
        raise ctypes.WinError(error)
    if server_pid.value != pid:
        _kernel.CloseHandle(handle)
        raise TransportError(f"管道服务进程与 PID {pid} 不符。")

    try:
        fd = msvcrt.open_osfhandle(handle, os.O_RDWR | os.O_BINARY)
    except OSError:
        _kernel.CloseHandle(handle)
        raise

    with os.fdopen(fd, "r+b", buffering=0) as pipe:
        pipe.write(message)
        response = bytearray()
        available = wintypes.DWORD()
        while time.monotonic() < deadline:
            if not _kernel.PeekNamedPipe(handle, None, 0, None, ctypes.byref(available), None):
                raise ctypes.WinError(ctypes.get_last_error())
            if available.value:
                response.extend(pipe.read(min(available.value, 4096)))
                if b"\n" in response:
                    return json.loads(response.partition(b"\n")[0])
            else:
                time.sleep(0.01)
    raise TransportError(f"等待 PID {pid} 响应超时。")


def wait_for_instance(pid, timeout, probe, pipe_prefix=PIPE_PREFIX):
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError("等待超时必须是正数。")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        target = pid
        if target is None:
            instances = list_instances(pipe_prefix)
            if len(instances) > 1:
                raise AmbiguousInstanceError(instances)
            target = instances[0] if instances else None

        if target is not None:
            try:
                if probe(target, deadline):
                    return target
            except OSError as error:
                if error.winerror not in (2, 109, 231, 233):
                    raise
            except TransportError:
                if time.monotonic() < deadline:
                    raise
                break
        time.sleep(min(0.05, max(0, deadline - time.monotonic())))
    raise InstanceTimeoutError(pid)
