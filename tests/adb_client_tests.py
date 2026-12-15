"""Loopback only. Exercise native host/shell, legacy fallback and batch sync."""
import os
from pathlib import Path
import shutil
import socketserver
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time


def packet(kind, data):
    return struct.pack("<BI", kind, len(data)) + data


class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(4)
        try:
            self.serve()
        except BaseException as error:
            self.server.errors.append(repr(error))

    def read_service(self):
        return self.rfile.read(int(self.rfile.read(4), 16))

    def host_reply(self, data):
        self.wfile.write(b"OKAY" + f"{len(data):04x}".encode() + data)

    def serve(self):
        state = self.server
        mode = state.mode
        service = self.read_service()
        if service == b"host-serial:fixture:features":
            state.feature_queries += 1
            self.host_reply(b"not_shell_v2" if state.legacy else b"ls_v2,shell_v2,stat_v2")
            return
        if mode in ("mdns", "connect", "disconnect"):
            expected = b"host:mdns:services" if mode == "mdns" else b"host:" + mode.encode() + b":fixture:5555"
            assert service == expected, service
            state.commands.append(service)
            self.host_reply(b"fixture reply")
            return
        assert service == b"host:transport:fixture", service
        self.wfile.write(b"OKAY")
        request = self.read_service()
        if request == b"sync:":
            state.sync += 1
            self.wfile.write(b"OKAY")
            while block := self.rfile.read(8):
                op, length = struct.unpack("<4sI", block)
                assert op == b"SEND"
                path = self.rfile.read(length)
                if mode.startswith("install"):
                    assert path.startswith(b"/data/local/tmp/mirrorlink-install-")
                    state.remote = path.split(b",")[0]
                else:
                    assert path == f"/sdcard/{len(state.files)},33206".encode()
                payload = bytearray()
                while True:
                    op, length = struct.unpack("<4sI", self.rfile.read(8))
                    if op == b"DONE":
                        break
                    assert op == b"DATA" and 0 < length <= 65536
                    payload.extend(self.rfile.read(length))
                assert payload == state.payload
                state.files.append(path)
                if mode == "batch-error" and len(state.files) == 3:
                    self.wfile.write(struct.pack("<4sI", b"FAIL", 6) + b"denied")
                    return
                self.wfile.write(struct.pack("<4sI", b"OKAY", 0))
            return
        assert request.startswith(b"shell,v2,raw:"), request
        command = request.split(b":", 1)[1]
        state.commands.append(command)
        if mode == "lost-okay":
            return
        self.wfile.write(b"OKAY")
        assert self.rfile.read(5) == packet(4, b"")
        if mode in ("cancel", "timeout"):
            assert not self.rfile.read(1)
            return
        if mode == "malformed":
            self.wfile.write(struct.pack("<BI", 1, 0xffffffff))
            return
        if mode == "missing-exit":
            self.wfile.write(packet(1, b"10"))
            return
        if mode == "fragmented":
            data = "中文".encode()
            response = packet(1, data[:1]) + packet(1, data[1:]) + packet(2, b" warning") + packet(3, b"\x07")
            for byte in response:
                self.wfile.write(bytes([byte]))
            return
        if mode == "action":
            assert b"pm uninstall --user 10 'org.fixture.app'" in command
            assert b"am get-current-user" in command
            return  # Lost reply after sending. No replay is safe.
        if command == b"am get-current-user":
            output = b"10\n"
        elif b"pm install" in command:
            assert state.remote in command and b"am get-current-user" in command
            assert b"pm install --user 10 -r " in command
            if mode == "install-lost":
                return
            output = b"Success\n"
        else:
            assert command == b"rm -f '" + state.remote + b"'"
            output = b""
        self.wfile.write((packet(1, output) if output else b"") + packet(3, b"\x00"))


def case(exe, root, mode, legacy=False):
    trace = root / ("trace-" + mode + ".txt")
    with socketserver.TCPServer(("127.0.0.1", 0), Handler) as server:
        server.mode = mode
        server.errors, server.commands, server.files = [], [], []
        server.sync, server.legacy = 0, legacy
        server.feature_queries = 0
        server.payload = (root / "sample").read_bytes()
        env = dict(os.environ, ANDROID_ADB_SERVER_PORT=str(server.server_address[1]),
                   MIRRORLINK_FAKE_ADB="1", MIRRORLINK_FAKE_TRACE=str(trace))
        env.pop("ADB_SERVER_SOCKET", None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        thread = threading.Thread(target=server.serve_forever, args=(0.01,))
        thread.start()
        args = [exe, "--adb-fixture", root, "batch" if mode == "batch-error" else mode]
        if mode.startswith("install"):
            args = [exe, "--install-test", root, root / "sample", "10"]
        try:
            start = time.perf_counter()
            result = subprocess.run(args, capture_output=True, env=env, timeout=10)
            ms = (time.perf_counter() - start) * 1000
        finally:
            server.shutdown()
            thread.join(5)
        text = result.stdout.decode().replace("\r\n", "\n")
        assert not server.errors, (mode, server.errors, text)
        failed = mode in ("cancel", "timeout", "lost-okay", "malformed", "missing-exit",
                          "fragmented", "action", "batch-error", "install-lost")
        assert result.returncode == int(failed), (mode, text, result.stderr)
        if legacy:
            assert trace.read_text().splitlines() == ["am get-current-user"] * 16
            trace.unlink()
        else:
            assert not trace.exists(), (mode, "Unexpected CLI retry")
        if mode in ("batch", "single", "batch-error"):
            assert server.sync == (32 if mode == "single" else 1)
            assert len(server.files) == (3 if failed else 32)
            assert text.startswith("2\n" if failed else "32\n")
        elif mode.startswith("install"):
            assert len(server.files) == 1 and len(server.commands) == 3
            assert server.commands[-1].startswith(b"rm -f ")
        else:
            assert len(server.commands) == (0 if legacy else 16 if mode == "repeat" else 1)
            if mode == "repeat":
                assert server.feature_queries == 1
            if mode == "fragmented":
                assert text == "7 0 0\n中文 warning"
            if mode in ("cancel", "timeout"):
                assert text.startswith("1 0 1" if mode == "cancel" else "1 1 0") and ms < 1500
            if mode in ("mdns", "connect", "disconnect"):
                assert text.endswith("fixture reply")
        return ms


def main():
    exe = Path(sys.argv[1]).resolve(strict=True)
    base = Path(__file__).resolve().parents[1] / "artifacts" / "tests"
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=base) as temp:
        root = Path(temp)
        shutil.copyfile(exe, root / "adb.exe")
        (root / "sample").write_bytes(bytes(range(256)) * 4)
        cases = ("mdns", "connect", "disconnect", "fragmented", "malformed", "lost-okay",
                 "missing-exit", "action", "cancel", "timeout", "install", "install-lost",
                 "batch-error", "single", "batch", "repeat", "legacy")
        for mode in cases:
            repeats = 5 if "--bench" in sys.argv and mode in cases[-4:] else 1
            runs = [case(exe, root, "repeat" if mode == "legacy" else mode, mode == "legacy")
                    for _ in range(repeats)]
            print(f"PASS ADB {mode}: {statistics.median(runs):.2f} ms")
    print(f"ALL {len(cases)} ADB CLIENT FIXTURES PASSED")


if __name__ == "__main__":
    main()
