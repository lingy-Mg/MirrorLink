#include "../src/Core.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <winsock2.h>
#include <ws2tcpip.h>
static int passed = 0;
static void check(bool condition, char const *name) {
    if (!condition)
        throw std::runtime_error(name);
    ++passed;
    std::cout << "PASS " << name << "\n";
}
#include "ManagementTests.h"
#include "WirelessTests.h"
#include "DeviceHistoryTests.h"
int wmain(int argc, wchar_t **argv) {
    wchar_t fake[16]{};
    wchar_t castTitle[128]{};
    if (GetEnvironmentVariableW(L"MIRRORLINK_FAKE_CAST", castTitle, 128) &&
        std::filesystem::path(argv[0]).filename() == L"scrcpy.exe") {
        if (argc < 3 || std::wstring(argv[1]) != L"--serial" || std::wstring(argv[2]) != L"fixture")
            return 2;
        Sleep(150);
        MessageBoxW(nullptr, L"模拟投屏窗口", castTitle, MB_OK);
        return 0;
    }
    if (GetEnvironmentVariableW(L"MIRRORLINK_FAKE_ADB", fake, 16) &&
        std::filesystem::path(argv[0]).filename() == L"adb.exe") {
        if (argc < 5 || std::wstring(argv[1]) != L"-s" ||
            (std::wstring(argv[2]) != L"fixture" && std::wstring(argv[2]) != L"fixture2"))
            return 2;
        std::wstring command = argv[argc - 1];
        wchar_t trace[32768]{};
        if (GetEnvironmentVariableW(L"MIRRORLINK_FAKE_TRACE", trace, 32768)) {
            std::ofstream output(std::filesystem::path(trace), std::ios::app);
            output << core::Utf8(command) << "\n";
        }
        wchar_t perf[16]{};
        if (GetEnvironmentVariableW(L"MIRRORLINK_FAKE_PERF", perf, 16)) {
            if (argc == 7 && std::wstring(argv[2]) == L"fixture" &&
                std::wstring(argv[3]) == L"shell" && std::wstring(argv[4]) == L"input" &&
                std::wstring(argv[5]) == L"keyevent" && command.starts_with(L"KEYCODE_"))
                return 0;
            if (command == L"ro.serialno" || command == L"getprop ro.serialno" ||
                command == L"am get-current-user") {
                Sleep(220);
                std::cout << (command == L"am get-current-user" ? "10"
                                                                : core::Utf8(std::wstring(argv[2])))
                          << "\n";
                return 0;
            }
            if (std::wstring(argv[3]) == L"push")
                return 0;
            if (command.ends_with(L"/system/bin MirrorLinkPackages")) {
                if (std::wstring(perf) == L"slow")
                    Sleep(1500);
                std::cout << "MLPKG1\t10\n";
                for (int i = 0; i < 800; ++i)
                    std::cout << "org.fixture.app" << i << "\tFixture " << i << "\t1.0\t0\t0\t42\n";
                return 0;
            }
        }
        if (command.find(L"pm install") != command.npos) {
            wchar_t failure[16]{};
            bool fail =
                GetEnvironmentVariableW(L"MIRRORLINK_FAKE_INSTALL_FAILURE", failure, 16) != 0;
            std::cout << (fail ? "Failure [fixture]" : "Success") << "\n";
            return fail ? 1 : 0;
        }
        if (command == L"am get-current-user") {
            std::cout << "10\n";
            return 0;
        }
        return command.rfind(L"rm -f '/data/local/tmp/mirrorlink-install-", 0) == 0 ? 0 : 2;
    }
    if (argc > 1) {
        auto handled = managementCommand(argc, argv);
        if (handled >= 0)
            return handled;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--sleep") {
        Sleep(3000);
        return 0;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--large-output") {
        std::cout << std::string(512 * 1024 + 13, 'x') << "end";
        return 0;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--echo") {
        for (int i = 2; i < argc; ++i)
            std::cout << core::Utf8(std::wstring(argv[i])) << "\n";
        return 0;
    }
    try {
        check(core::NormalizeEndpoint(L" 192.168.1.5 ") == L"192.168.1.5:5555",
              "IPv4 default port and trimming");
        check(core::NormalizeEndpoint(L"phone.local:37123") == L"phone.local:37123",
              "mDNS hostname and random port");
        check(core::NormalizeEndpoint(L"[::1]:5555") == L"[::1]:5555", "bracketed IPv6");
        for (auto invalid :
             {L"", L"-s phone", L"1.2.3.999:5555", L"1.2.3.4:0", L"host:65536", L"host:abc",
              L"host:5555 & calc", L"host\n:5555", L"host:1:2", L"a..b:12", L"[bad]:12"})
            check(core::NormalizeEndpoint(invalid).empty(), "reject invalid endpoint");
        auto devices =
            core::ParseDevices(L"* daemon started successfully *\nList of devices attached\nb5b1 "
                               L"device product:phone model:Pixel_9 device:test "
                               L"transport_id:1\n192.168.1.2:5555 offline\nsecret unauthorized "
                               L"usb:1-1\nemulator-5554 device model:sdk\n\n");
        check(devices.size() == 4, "ADB noise and blank lines ignored");
        check(devices[0].name == L"Pixel 9" && devices[0].transport == core::Transport::Usb,
              "USB serial and model recognized without USB path");
        check(devices[1].state == L"offline" && devices[1].transport == core::Transport::Ip,
              "offline IP transport preserved");
        check(devices[2].state == L"unauthorized" && devices[2].transport == core::Transport::Usb,
              "USB authorization state preserved");
        check(devices[3].transport == core::Transport::Emulator && devices[3].endpoint.empty(),
              "ADB emulator serial recognized independently of IP");
        auto connections =
            core::ParseDevices(L"[2001:db8::1]:5555 device\nhost.example.test:5555 device\n"
                               L"127.0.0.1:62001 device model:sdk\n"
                               L"adb-123._adb-tls-connect._tcp.local. device\n"
                               L"emulator-5556 device usb:1-2\n");
        check(connections.size() == 5 && connections[0].transport == core::Transport::Ip &&
                  connections[1].transport == core::Transport::Ip &&
                  connections[2].transport == core::Transport::Ip &&
                  connections[2].endpoint == L"127.0.0.1:62001",
              "IPv6, hostnames and emulator-like loopback models are IP transports");
        check(connections.size() == 5 &&
                  connections[3].transport == core::Transport::WirelessDebug &&
                  connections[3].endpoint == connections[3].id &&
                  connections[3].id == L"adb-123._adb-tls-connect._tcp.local.",
              "wireless debugging service retains its target serial");
        check(connections.size() == 5 && connections[4].transport == core::Transport::Usb &&
                  connections[4].endpoint.empty(),
              "explicit USB path takes precedence over serial shape");
        auto mdns =
            core::ParseMdns(L"List of discovered mdns services\nadb-abc _adb-tls-pairing._tcp "
                            L"192.168.1.2:34567\nadb-def _adb-tls-connect._tcp "
                            L"192.168.1.2:45678\nadb-ip _adb._tcp. 192.168.1.2:5555\n"
                            L"printer _ipp._tcp 192.168.1.3:631\n"
                            L"other _adb-other._tcp 192.168.1.3:5555\n"
                            L"bad _adb._tcp invalid:port\n");
        check(mdns.size() == 3, "only valid ADB mDNS services");
        check(mdns.size() == 3 && mdns[0].pairing && !mdns[1].pairing &&
                  mdns[0].endpoint != mdns[1].endpoint,
              "pair and connect ports remain distinct");
        check(mdns.size() == 3 && mdns[0].transport == core::Transport::WirelessDebug &&
                  mdns[1].transport == core::Transport::WirelessDebug &&
                  mdns[2].transport == core::Transport::Ip,
              "mDNS distinguishes wireless debugging from legacy IP");
        check(core::Utf8(core::Utf8(std::wstring(L"镜连 / 设备"))) == L"镜连 / 设备",
              "UTF8 Unicode round trip");
        wchar_t exe[32768]{};
        GetModuleFileNameW(nullptr, exe, 32768);
        std::vector<std::wstring> args{L"--echo",           L"a b", L"a\"b", L"C:\\folder\\", L"",
                                       L"; $(echo leak) &", L"中文"};
        auto result = core::Run(exe, args);
        check(result.ok(), "native child process launches");
        std::erase(result.text, L'\r');
        check(result.text == L"a b\na\"b\nC:\\folder\\\n\n; $(echo leak) &\n中文\n",
              "argument quoting preserves spaces, quotes, trailing slash and "
              "metacharacters");
        auto start = GetTickCount64();
        auto timeout = core::Run(exe, {L"--sleep"}, 120);
        check(timeout.timedOut && GetTickCount64() - start < 1800,
              "hung child is bounded and terminated");
        auto large = core::Run(exe, {L"--large-output"}, 5000);
        check(large.ok() && large.text.size() == 512 * 1024 + 16 && large.text.ends_with(L"end"),
              "multi-page ADB output is drained through the last partial pipe buffer");
        check(!core::Run(L"C:\\does-not-exist\\adb.exe", {}).ok(), "missing tool reports error");
        WSADATA ws;
        WSAStartup(MAKEWORD(2, 2), &ws);
        auto probe = [&](bool adb) {
            SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            a.sin_port = 0;
            bind(listener, (sockaddr *)&a, sizeof(a));
            listen(listener, 1);
            int len = sizeof(a);
            getsockname(listener, (sockaddr *)&a, &len);
            std::thread server([&] {
                SOCKET c = accept(listener, nullptr, nullptr);
                char request[64];
                recv(c, request, sizeof(request), 0);
                if (adb) {
                    uint32_t response[6]{0x48545541, 1, 0, 0, 0, 0x48545541 ^ 0xFFFFFFFFu};
                    send(c, (char *)response, sizeof(response), 0);
                } else {
                    const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
                    send(c, response, sizeof(response) - 1, 0);
                }
                closesocket(c);
            });
            bool found = core::IsAdb(L"127.0.0.1", ntohs(a.sin_port));
            server.join();
            closesocket(listener);
            return found;
        };
        check(probe(true), "network probe recognizes ADB AUTH");
        check(!probe(false), "network probe rejects ordinary TCP HTTP server");
        std::atomic_bool cancel{true};
        int found = 0;
        core::Network network{L"test", L"127.0.0.0/24", 0x7F000001, 0xFFFFFF00};
        core::Scan(network, cancel, [&](auto) { ++found; }, [](int, int) {});
        check(found == 0, "cancelled scan does no network probing");
        managementTests();
        wirelessTests();
        deviceHistoryTests();
        std::cout << "ALL " << passed << " CHECKS PASSED\n";
        return 0;
    } catch (std::exception const &e) {
        std::cerr << "FAIL " << e.what() << "\n";
        return 1;
    }
}
