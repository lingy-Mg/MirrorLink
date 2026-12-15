"""Exercise cast keys against loopback only. Usage: python tests/cast_input_tests.py CoreTests.exe"""
from contextlib import contextmanager
import os
from pathlib import Path
import queue
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time


def read(sock, length):
    data = bytearray()
    while len(data) < length:
        chunk = sock.recv(length - len(data))
        if not chunk:
            raise EOFError("key channel closed")
        data.extend(chunk)
    return bytes(data)


def request(sock):
    return read(sock, int(read(sock, 4), 16))


def reply(code):
    return struct.pack("<BIc", 1, 1, code)


def check_key(sock, code):
    stream, length = struct.unpack("<BI", read(sock, 5))
    assert stream == 0 and length < 64
    assert read(sock, length) == b"KEYCODE_" + code + b"\n"


def send(process, keys):
    process.stdin.write(keys + b"\n")
    process.stdin.flush()


@contextmanager
def channel(server, legacy=False):
    with server.accept()[0] as sock:
        sock.settimeout(3)
        assert request(sock) == b"host:transport:fixture"
        sock.sendall(b"OKAY")
        service = request(sock)
        assert service.startswith(b"shell,v2,raw:") and b"input keyevent" in service
        assert b"fixture" not in service and b"KEYCODE_" not in service
        if legacy:
            sock.sendall(b"FAIL0006legacy")
        else:
            sock.sendall(b"OKAY" + reply(b"R")[:2])
            sock.sendall(reply(b"R")[2:])
        yield sock, service.split(b":", 1)[1]


def test_shell(shell, script):
    # Execute only with mock functions. No Android command is run on the host.
    for asynchronous in (False, True):
        help_text = b"keyevent [--async]" if asynchronous else b"keyevent"
        mock = (b"cmd() { if [ \"$2\" = help ]; then echo '" + help_text +
                b"'; else [ \"$*\" = 'input keyevent --async KEYCODE_HOME' ]; fi; }; "
                b"input() { [ \"$*\" = 'keyevent KEYCODE_HOME' ]; }; ")
        mock += b"input() { return 1; }; " if asynchronous else b""
        result = subprocess.run([shell, "-c", (mock + script).decode()],
                                input=b"KEYCODE_HOME\nKEYCODE_BACK\n",
                                capture_output=True, check=True, timeout=5)
        assert result.stdout == b"RKE", (result.stdout, result.stderr)


def test(case, exe, adb, trace, shell):
    with socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        server.listen()
        server.settimeout(4)
        env = dict(os.environ, ANDROID_ADB_SERVER_PORT=str(server.getsockname()[1]),
                   MIRRORLINK_FAKE_ADB="1", MIRRORLINK_FAKE_PERF="normal",
                   MIRRORLINK_FAKE_TRACE=str(trace))
        env.pop("ADB_SERVER_SOCKET", None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        with subprocess.Popen([exe, "--cast-input", adb], env=env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as process:
            events = queue.Queue()

            def collect():
                for line in process.stdout:
                    events.put(line.strip())

            reader = threading.Thread(target=collect)
            reader.start()
            try:
                with channel(server, case == "legacy") as (sock, script):
                    if case == "burst":
                        send(process, b"01234334")
                        for code in (b"BACK", b"HOME", b"APP_SWITCH", b"VOLUME_UP",
                                     b"VOLUME_DOWN", b"VOLUME_UP", b"VOLUME_UP", b"VOLUME_DOWN"):
                            check_key(sock, code)
                        # Eight keys arrived without one ACK. A ninth must wait for a full ACK.
                        send(process, b"1")
                        sock.sendall(reply(b"K")[:3])
                        assert not select.select([sock], [], [], 0.08)[0]
                        sock.sendall(reply(b"K")[3:] + struct.pack("<BI", 1, 7) + b"K" * 7)
                        check_key(sock, b"HOME")
                        sock.sendall(reply(b"K"))
                        time.sleep(0.04)
                        send(process, b"0")
                        check_key(sock, b"BACK")
                        sock.sendall(reply(b"K"))
                    elif case == "legacy":
                        send(process, b"34")
                        deadline = time.monotonic() + 3
                        while not trace.exists() or len(trace.read_bytes().splitlines()) < 2:
                            assert time.monotonic() < deadline
                            time.sleep(0.01)
                    elif case == "idle":
                        send(process, b"q")
                    elif case == "shell":
                        test_shell(shell, script)
                    else:
                        send(process, b"3")
                        check_key(sock, b"VOLUME_UP")
                        if case == "reject":
                            sock.sendall(reply(b"E"))
                        elif case == "malformed":
                            sock.sendall(struct.pack("<BI", 1, 0xffffffff))
                        elif case == "disconnect":
                            sock.shutdown(socket.SHUT_RDWR)
                        elif case == "cancel":
                            send(process, b"x")
                        elif case == "timeout":
                            assert not select.select([sock], [], [], 0.1)[0]
                        if case != "cancel":
                            assert events.get(timeout=4) == b"failed"
                            assert not select.select([server], [], [], 0.06)[0]
                            send(process, b"4")
                            with channel(server) as (fresh, _):
                                check_key(fresh, b"VOLUME_DOWN")
                                fresh.sendall(reply(b"K"))
                                assert events.get(timeout=3) == b"recovered"
                    if case not in ("cancel", "idle"):
                        send(process, b"x")
                    assert process.wait(timeout=3) == 0
                reader.join(1)
                assert events.empty()
                if case == "legacy":
                    assert trace.read_bytes().splitlines() == [b"KEYCODE_VOLUME_UP",
                                                               b"KEYCODE_VOLUME_DOWN"]
                else:
                    assert not trace.exists(), "Unexpected CLI key replay"
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
                reader.join(2)
    print("PASS cast input", case)


def main():
    exe = Path(sys.argv[1]).resolve(strict=True)
    shell = sys.argv[2] if len(sys.argv) > 2 else None
    cases = ["burst", "disconnect", "reject", "malformed", "timeout", "cancel", "idle", "legacy"]
    if shell:
        cases.append("shell")
    base = Path(__file__).resolve().parents[1] / "artifacts" / "tests"
    base.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=base) as folder:
        adb = Path(folder) / "adb.exe"
        shutil.copyfile(exe, adb)
        for case in cases:
            test(case, exe, adb, Path(folder) / (case + ".txt"), shell)
    print("ALL", len(cases), "CAST INPUT FIXTURES PASSED")


if __name__ == "__main__":
    main()
