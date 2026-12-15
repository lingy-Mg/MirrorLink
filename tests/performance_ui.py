"""Optional Windows UI Automation smoke test with isolated, read-only ADB fixtures.

Usage: python tests/performance_ui.py MirrorLink.exe CoreTests.exe adaptive.apk
Requires pywin32 and comtypes. Run with the main window closed.
Times include UI Automation overhead, not compositor frame times.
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

import comtypes.client as com
import win32gui
import win32process
import win32api
import win32con

com.gen_dir = None
uia = com.GetModule("UIAutomationCore.dll")
automation = com.CreateObject(uia.CUIAutomation, interface=uia.IUIAutomation)
clock = time.perf_counter


def directory_data():
    rows = []
    for i in range(10000):
        name = f"file-{i:05d}.txt".encode()
        rows.append(struct.pack("<4sIQQIIIIQqqqI", b"DNT2", 0, 1, i, 0o100644, 1,
                                2000, 2000, i, 0, 1700000000 + i, 0, len(name)) + name)
    return b"".join(rows) + b"DONE" + bytes(72)


class Fixture(socketserver.StreamRequestHandler):
    listing = directory_data()

    def read_block(self, size):
        data = self.rfile.read(size)
        if len(data) != size:
            raise ConnectionAbortedError()
        return data

    def shell(self, serial, command):
        if command.startswith(b"set -- input keyevent"):
            self.wfile.write(b"FAIL0006legacy")
            return
        self.wfile.write(b"OKAY")
        assert self.read_block(5) == struct.pack("<BI", 4, 0)
        if command in (b"getprop ro.serialno", b"am get-current-user"):
            time.sleep(0.22)
            data = (serial if command == b"getprop ro.serialno" else b"10") + b"\n"
        elif command.endswith(b"/system/bin MirrorLinkPackages"):
            self.server.events.append(("apps_request", clock()))
            if self.server.slow:
                time.sleep(1.5)
            data = b"MLPKG1\t10\n" + b"".join(
                f"org.fixture.app{i}\tFixture {i}\t1.0\t0\t0\t42\n".encode() for i in range(800))
        elif b"MirrorLinkPackages icons" in command:
            if self.server.trace:
                with self.server.trace.open("ab") as f:
                    f.write(command + b"\n")
            data = b"MLICON1\t10\n"
        else:
            raise AssertionError(command)
        self.wfile.write(struct.pack("<BI", 1, len(data)) + data + struct.pack("<BIB", 3, 1, 0))
        if command.endswith(b"/system/bin MirrorLinkPackages"):
            self.server.events.append(("apps_sent", clock()))

    def handle(self):
        def request():
            return self.read_block(int(self.read_block(4), 16))

        def frame(data):
            self.wfile.write(b"OKAY" + f"{len(data):04x}".encode() + data)

        self.connection.settimeout(5)
        try:
            service = request()
            if service == b"host:devices-l":
                frame(b"fixture device model:Pixel_9 transport_id:1\n"
                      b"fixture2 device model:Pixel_8 transport_id:2\n")
            elif service in (b"host-serial:fixture:features", b"host-serial:fixture2:features"):
                frame(b"ls_v2,shell_v2")
            elif service in (b"host:transport:fixture", b"host:transport:fixture2"):
                serial = service.split(b":")[-1]
                self.wfile.write(b"OKAY")
                service = request()
                if service.startswith(b"shell,v2,raw:"):
                    self.shell(serial, service.split(b":", 1)[1])
                    return
                assert service == b"sync:"
                self.wfile.write(b"OKAY")
                cmd, n = struct.unpack("<4sI", self.read_block(8))
                path = self.read_block(n)
                if cmd == b"SEND":
                    self.server.events.append(("helper_upload", clock()))
                    assert path == b"/data/local/tmp/mirrorlink-packages-v3.dex,33188"
                    payload = bytearray()
                    while True:
                        block, size = struct.unpack("<4sI", self.read_block(8))
                        if block == b"DONE":
                            break
                        assert block == b"DATA" and 0 < size <= 65536
                        payload.extend(self.read_block(size))
                    assert payload.startswith(b"dex\n")
                    self.wfile.write(struct.pack("<4sI", b"OKAY", 0))
                    return
                assert cmd == b"LIS2" and path in (b"/sdcard", b"/sdcard/subfixture")
                self.server.directories.append(path)
                self.wfile.write(self.listing if path == b"/sdcard" else b"DONE" + bytes(72))
        except (ConnectionError, TimeoutError):
            pass
        except Exception as error:
            self.server.errors.append(repr(error))


def wait_for(probe, label):
    until = clock() + 10
    while clock() < until:
        result = probe()
        if result:
            return result
        time.sleep(0.008)
    raise TimeoutError(label)


def visible_window(process):
    if process.poll() is not None:
        raise RuntimeError(f"Window exited with code {process.returncode}")
    found = []

    def check(hwnd, _):
        if (win32process.GetWindowThreadProcessId(hwnd)[1] == process.pid
                and win32gui.IsWindowVisible(hwnd) and "镜连" in win32gui.GetWindowText(hwnd)):
            found.append(hwnd)

    win32gui.EnumWindows(check, None)
    return found[0] if found else None


def pattern(element, name):
    pattern_id = getattr(uia, f"UIA_{name}PatternId")
    return element.GetCurrentPattern(pattern_id).QueryInterface(getattr(uia, f"IUIAutomation{name}Pattern"))


def check_cast(find, process, env):
    pattern(find("Pixel 9 · USB · fixture · 投屏", True), "Invoke").Invoke()
    if "MIRRORLINK_FAKE_CAST" not in env:
        find("工具目录缺少 scrcpy-server，请选择完整的 scrcpy 文件夹。")
        return
    title = env["MIRRORLINK_FAKE_CAST"]
    cast = wait_for(lambda: win32gui.FindWindow(None, title), "fixture cast")

    def toolbar():
        windows = []

        def match(hwnd, _):
            if (win32process.GetWindowThreadProcessId(hwnd)[1] == process.pid
                    and win32gui.IsWindowVisible(hwnd)
                    and win32gui.GetWindowText(hwnd).startswith("镜连投屏工具栏")):
                windows.append(hwnd)

        win32gui.EnumWindows(match, None)
        return windows[0] if windows else None

    try:
        rail = wait_for(toolbar, "toolbar")
        old = win32gui.GetWindowRect(rail)
        x, y, right, bottom = win32gui.GetWindowRect(cast)
        win32gui.MoveWindow(cast, x + 60, y, right - x, bottom - y, True)
        wait_for(lambda: win32gui.GetWindowRect(rail) != old, "toolbar follows cast")
    finally:
        win32gui.PostMessage(cast, 0x0010, 0, 0)
    wait_for(lambda: not toolbar(), "toolbar hidden")


def measure(args, env, apk=False, server=None):
    command = [str(args.app)]
    if apk:
        command += ["--install-apk", str(args.apk)]
    elif args.stress or args.timeline:
        command.append("--diagnostics")
        report = Path(env["LOCALAPPDATA"]) / "MirrorLink" / "ui-diagnostics.txt"
        report.unlink(missing_ok=True)
    results = {}

    def mark(name, start):
        results[name] = round((clock() - start) * 1000)

    start = clock()
    process = subprocess.Popen(command, env=env)
    hwnd = None
    try:
        hwnd = wait_for(lambda: visible_window(process), "visible window")
        mark("apk_window" if apk else "main_window", start)
        root = automation.ElementFromHandle(hwnd)

        def find(name, enabled=False):
            condition = automation.CreatePropertyCondition(uia.UIA_NamePropertyId, name)

            def probe():
                item = root.FindFirst(uia.TreeScope_Descendants, condition)
                return item if item and (not enabled or item.CurrentIsEnabled) else None

            return wait_for(probe, name)

        if apk:
            find("确认安装 APK 到所选设备的当前用户", True)
            mark("apk_ready", start)
            if args.check:
                second = find("Pixel 8 · USB · fixture2 · 用户 10", True)
                pattern(second, "SelectionItem").Select()
                find("目标　Pixel 8 · USB · fixture2 · 用户 10")
                pattern(find("刷新设备", True), "Invoke").Invoke()
                find("确认安装 APK 到所选设备的当前用户", True)
                find("目标　Pixel 8 · USB · fixture2 · 用户 10")
            return results

        manage = find("Pixel 9 · 管理", True)
        mark("devices", start)
        start = clock()
        invoke = pattern(manage, "Invoke")
        pattern_ready = clock()
        invoke.Invoke()
        invoked = clock()
        if args.interrupt:
            find("正在读取应用…")
            assert find("文件").CurrentIsEnabled
        else:
            find("800 个应用")
            mark("apps", start)
            if args.timeline:
                phases = [("pattern_ready", pattern_ready), ("invoked", invoked),
                          *server.events, ("count_visible", clock())]
                print("apps_timeline_ms", {k: round((t - start) * 1000, 1) for k, t in phases},
                      flush=True)
                if results["apps"] > 500:
                    wait_for(lambda: report.exists() and report.stat().st_size > 0, "UI timing")
                    print("slow_open", [s for s in report.read_text().splitlines()
                                        if "max_" in s], flush=True)
        files = find("文件", True)
        start = clock()
        pattern(files, "SelectionItem").Select()
        find("10000 个项目")
        mark("files", start)
        listing = find("文件列表")
        if args.scroll:
            handle = win32api.OpenProcess(win32con.PROCESS_QUERY_INFORMATION |
                                          win32con.PROCESS_VM_READ, False, process.pid)
            try:
                find("file-00000.txt")
                scroll = pattern(listing, "Scroll")
                def commit_kib():
                    return win32process.GetProcessMemoryInfo(handle)["PagefileUsage"] // 1024
                def sweep():
                    for pos in range(0, 100):
                        scroll.SetScrollPercent(-1, pos)
                        time.sleep(0.024)
                    time.sleep(0.12)
                    scroll.SetScrollPercent(-1, 100)
                    find("file-09999.txt")
                time.sleep(0.2)
                before = commit_kib()
                sweep()
                time.sleep(0.2)
                results["scroll_delta_kib"] = commit_kib() - before
                sweep()
                time.sleep(0.2)
                results["two_scrolls_delta_kib"] = commit_kib() - before
            finally:
                handle.Close()
        if args.check:
            find("file-00000.txt")
            pattern(listing, "Scroll").SetScrollPercent(-1, 100)
            find("file-09999.txt")
            item = listing.FindFirst(uia.TreeScope_Descendants, automation.CreatePropertyCondition(
                uia.UIA_ControlTypePropertyId, uia.UIA_ListItemControlTypeId))
            pattern(item, "SelectionItem").Select()
            find("下载", True)
            scroll_position = pattern(listing, "Scroll").CurrentVerticalScrollPercent
        if args.interrupt:
            time.sleep(1.7)
            find("10000 个项目")
            pattern(find("应用", True), "SelectionItem").Select()
            find("正在读取应用…")
            assert find("返回设备").CurrentIsEnabled
        else:
            apps = find("应用", True)
            start = clock()
            pattern(apps, "SelectionItem").Select()
            find("800 个应用")
            mark("apps_cached", start)
            if args.check:
                trace = Path(env["MIRRORLINK_FAKE_TRACE"])
                time.sleep(0.45)
                commands = [line for line in trace.read_text().splitlines()
                            if "MirrorLinkPackages icons" in line]
                assert commands and sum(s.count("org.fixture.app") for s in commands) <= 24, commands
            search = pattern(find("搜索应用名称或包名"), "Value")
            start = clock()
            search.SetValue("APP777")
            find("1 个应用")
            mark("filter", start)
            if args.stress:
                def read_samples():
                    if not report.exists():
                        return {}
                    lines = report.read_text().splitlines()
                    return {k: int(v) for k, _, v in (line.partition("=") for line in lines)
                            if v.isdecimal()}

                for offset in (100, 0, 80, 20, 60, 40):
                    search = pattern(find("搜索应用名称或包名"), "Value")
                    search.SetValue("")
                    find("800 个应用")
                    pattern(find("文件", True), "SelectionItem").Select()
                    find("10000 个项目")
                    pattern(find("文件列表"), "Scroll").SetScrollPercent(-1, offset)
                    pattern(find("应用", True), "SelectionItem").Select()
                    find("800 个应用")
                    pattern(find("搜索应用名称或包名"), "Value").SetValue("APP777")
                    find("1 个应用")
                samples = read_samples().get("samples", 0)
                wait_for(lambda: read_samples().get("samples", 0) > samples, "dispatcher sample")
                print("dispatcher", read_samples(), flush=True)
            if args.check:
                find("Fixture 777")
                result = find("应用列表").FindFirst(uia.TreeScope_Descendants,
                    automation.CreatePropertyCondition(uia.UIA_ControlTypePropertyId,
                                                       uia.UIA_ListItemControlTypeId))
                pattern(result, "SelectionItem").Select()
                find("禁用", True)
                find("卸载", True)
                search.SetValue("")
                find("800 个应用")
                find("卸载", True)
                pattern(find("文件", True), "SelectionItem").Select()
                find("10000 个项目")
                find("下载", True)
                restored = pattern(find("文件列表"), "Scroll").CurrentVerticalScrollPercent
                assert 98 < restored <= 100 and abs(restored - scroll_position) < 1, restored
                if not args.scroll:
                    pattern(find("编辑设备路径", True), "Invoke").Invoke()
                    pattern(find("设备路径", True), "Value").SetValue("/sdcard/subfixture")
                    pattern(find("刷新文件", True), "Invoke").Invoke()
                    find("0 个项目")
                    pattern(find("上一级目录", True), "Invoke").Invoke()
                    find("10000 个项目")
                    assert server.directories == [b"/sdcard", b"/sdcard/subfixture"], server.directories
                    pattern(find("刷新文件", True), "Invoke").Invoke()
                    wait_for(lambda: len(server.directories) == 3, "forced directory refresh")
                    find("刷新文件", True)
                    assert server.directories[-1] == b"/sdcard"
        pattern(find("返回设备", True), "Invoke").Invoke()
        pattern(find("设置", True), "Invoke").Invoke()
        pattern(find("取消", True), "Invoke").Invoke()
        find("手动连接", True)
        if args.check:
            check_cast(find, process, env)
        return results
    finally:
        if hwnd and process.poll() is None:
            win32gui.PostMessage(hwnd, 0x0010, 0, 0)
        process.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser()
    for arg in ("app", "core", "apk"):
        parser.add_argument(arg, type=lambda s: Path(s).resolve(strict=True))
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--interrupt", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--stress", action="store_true",
                        help="repeat search, tab switches and scrolling with --diagnostics")
    parser.add_argument("--scroll", action="store_true",
                        help="also sample process commit across two directory sweeps")
    parser.add_argument("--timeline", action="store_true", help="report native app loading steps")
    args = parser.parse_args()
    if args.repeat < 1 or (args.stress and (args.interrupt or args.check)):
        parser.error("use a positive --repeat and run --stress separately from --check/--interrupt")
    if win32gui.FindWindow(None, "镜连 · scrcpy"):
        raise RuntimeError("Close the main window before testing")
    base = Path(__file__).resolve().parents[1] / "artifacts" / "tests"
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=base) as temp, \
            socketserver.ThreadingTCPServer(("127.0.0.1", 0), Fixture) as server:
        server.slow = args.interrupt
        server.errors = []
        server.trace = None
        tools = Path(temp) / "tools"
        tools.mkdir()
        shutil.copyfile(args.core, tools / "adb.exe")
        config = Path(temp) / "MirrorLink"
        config.mkdir()
        (config / "settings.ini").write_text(
            f"[app]\ntools={tools}\nsearch=0\nreconnect=0\n", encoding="utf-16")
        env = dict(os.environ, LOCALAPPDATA=temp, MIRRORLINK_FAKE_ADB="1",
                   MIRRORLINK_FAKE_PERF="slow" if args.interrupt else "normal",
                   ANDROID_ADB_SERVER_PORT=str(server.server_address[1]))
        env.pop("ADB_SERVER_SOCKET", None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        if args.check:
            shutil.copyfile(args.core, tools / "scrcpy.exe")
            if not args.interrupt:
                (tools / "scrcpy-server").touch()
                env["MIRRORLINK_FAKE_CAST"] = "MirrorLink-Test-" + Path(temp).name
        threading.Thread(target=server.serve_forever, daemon=True).start()
        runs = []
        try:
            for i in range(args.repeat + 1):
                if args.check:
                    env["MIRRORLINK_FAKE_TRACE"] = str(Path(temp) / f"trace-{i}.txt")
                    server.trace = Path(env["MIRRORLINK_FAKE_TRACE"])
                server.events = []
                server.directories = []
                data = measure(args, env, server=server) | measure(args, env, apk=True)
                assert not server.errors, server.errors
                print(i or "warmup", json.dumps(data), flush=True)
                if i:
                    runs.append(data)
        finally:
            server.shutdown()
        print("median_ms", json.dumps({k: statistics.median(d[k] for d in runs) for k in runs[0]}))


if __name__ == "__main__":
    main()
