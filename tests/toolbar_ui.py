"""Windows UIA timing with a local fixture. Run with the main window closed.

python -B tests/toolbar_ui.py MirrorLink.exe CoreTests.exe [--legacy | --hold-replies]
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import socketserver
import statistics
import struct
import subprocess
import tempfile
import threading
import time

import win32con
import win32gui
import win32process

from performance_ui import automation, clock, pattern, uia, visible_window, wait_for


class CastFixture(socketserver.StreamRequestHandler):
    def handle(self):
        def request():
            return self.rfile.read(int(self.rfile.read(4), 16))

        self.connection.settimeout(15)
        try:
            if (service := request()) == b"host:devices-l":
                devices = b"fixture device model:Pixel_9 transport_id:1\n"
                self.wfile.write(b"OKAY" + f"{len(devices):04x}".encode() + devices)
                return
            if service == b"host-serial:fixture:features":
                self.wfile.write(b"OKAY0000")
                return
            assert service == b"host:transport:fixture", service
            self.wfile.write(b"OKAY")
            shell = request()
            assert shell.startswith(b"shell,v2,raw:") and b"input keyevent" in shell, shell
            self.server.channels += 1
            self.wfile.write(b"OKAY" + struct.pack("<BIc", 1, 1, b"R"))
            count = 0
            while header := self.rfile.read(5):
                packet, length = struct.unpack("<BI", header)
                assert packet == 0 and 0 < length < 64
                key = self.rfile.read(length)
                with self.server.trace.open("ab") as stream:
                    stream.write(key)
                count += 1
                batch = 8 if self.server.hold and count > 16 else 1
                if count % batch == 0:
                    self.wfile.write(struct.pack("<BI", 1, batch) + b"K" * batch)
        except (ConnectionError, TimeoutError):
            pass
        except Exception as error:
            self.server.errors.append(error)


def button(hwnd, name):
    root = automation.ElementFromHandle(hwnd)
    condition = automation.CreatePropertyCondition(uia.UIA_NamePropertyId, name)
    item = wait_for(lambda: root.FindFirst(uia.TreeScope_Descendants, condition), name)
    return pattern(item, "Invoke")


def elapsed(start, done):
    while not done():
        if clock() - start > 4:
            raise TimeoutError("No response from fixture")
        time.sleep(0.001)
    return round((clock() - start) * 1000, 2)


def measure(process, hwnd, env, server):
    def toolbar():
        windows = []

        def match(handle, _):
            if (win32process.GetWindowThreadProcessId(handle)[1] == process.pid
                    and win32gui.IsWindowVisible(handle)
                    and win32gui.GetWindowText(handle).startswith("镜连投屏工具栏")):
                windows.append(handle)

        win32gui.EnumWindows(match, None)
        return windows[0] if windows else None

    title = env["MIRRORLINK_FAKE_CAST"]
    button(hwnd, "Pixel 9 · USB · fixture · 投屏").Invoke()
    cast = wait_for(lambda: win32gui.FindWindow(None, title), "fixture cast")
    try:
        rail = wait_for(toolbar, "toolbar")
        buttons = [button(rail, "Pixel 9 · " + label) for label in
                   ("返回", "主页", "最近任务", "增大音量", "减小音量")]
        codes = ("BACK", "HOME", "APP_SWITCH", "VOLUME_UP", "VOLUME_DOWN")
        expected = []

        def keys(*indices):
            expected.extend("KEYCODE_" + codes[i] for i in indices)

            def received():
                if not server.trace.exists():
                    return False
                logged = [line for line in server.trace.read_text().splitlines()
                          if line.startswith("KEYCODE_")]
                if len(logged) >= len(expected):
                    assert logged == expected, logged
                    return True
                return False

            start = clock()
            for i in indices:
                buttons[i].Invoke()
            return elapsed(start, received)

        first = keys(3)
        singles, bursts = [], []
        for i in range(15):
            time.sleep(0.06)
            singles.append(keys(i % 5))
        for _ in range(5):
            time.sleep(0.08)
            bursts.append(keys(3, 3, 4, 3, 4, 4, 3, 4))
        time.sleep(0.08)
        logged = [line for line in server.trace.read_text().splitlines()
                  if line.startswith("KEYCODE_")]
        assert logged == expected
        print(json.dumps(dict(first_ms=first, single_ms=statistics.median(singles),
                              eight_ms=statistics.median(bursts), keys=len(logged),
                              channels=server.channels)), flush=True)
    finally:
        win32gui.PostMessage(cast, win32con.WM_CLOSE, 0, 0)
    wait_for(lambda: not toolbar(), "cast closed")
    assert not server.errors, server.errors


def main():
    parser = argparse.ArgumentParser()
    for arg in ("app", "core"):
        parser.add_argument(arg, type=lambda s: Path(s).resolve(strict=True))
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--legacy", action="store_true", help="compare a pre-1.5.5 build")
    modes.add_argument("--hold-replies", action="store_true",
                       help="wait for all eight volume keys before acknowledging the burst")
    args = parser.parse_args()
    if win32gui.FindWindow(None, "镜连 · scrcpy"):
        raise RuntimeError("Close the main window before testing")
    base = Path(__file__).resolve().parents[1] / "artifacts" / "tests"
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=base) as temp, \
            socketserver.ThreadingTCPServer(("127.0.0.1", 0), CastFixture) as server:
        server.trace = Path(temp) / "trace.txt"
        server.hold = args.hold_replies
        server.errors = []
        server.channels = 0
        tools = Path(temp) / "tools"
        tools.mkdir()
        for name in ("adb.exe", "scrcpy.exe"):
            shutil.copyfile(args.core, tools / name)
        (tools / "scrcpy-server").touch()
        config = Path(temp) / "MirrorLink"
        config.mkdir()
        (config / "settings.ini").write_text(
            f"[app]\ntools={tools}\nsearch=0\nreconnect=0\n", encoding="utf-16")
        env = dict(os.environ, LOCALAPPDATA=temp, MIRRORLINK_FAKE_ADB="1",
                   MIRRORLINK_FAKE_TRACE=str(server.trace), MIRRORLINK_FAKE_PERF="normal",
                   MIRRORLINK_FAKE_CAST="MirrorLink-Test-" + Path(temp).name,
                   ANDROID_ADB_SERVER_PORT=str(server.server_address[1]))
        env.pop("ADB_SERVER_SOCKET", None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        process = subprocess.Popen([str(args.app)], env=env)
        hwnd = None
        try:
            hwnd = wait_for(lambda: visible_window(process), "main window")
            measure(process, hwnd, env, server)
            assert server.channels == (0 if args.legacy else 1)
        finally:
            if hwnd and process.poll() is None:
                win32gui.PostMessage(hwnd, win32con.WM_CLOSE, 0, 0)
            process.wait(timeout=10)
            server.shutdown()


if __name__ == "__main__":
    main()
