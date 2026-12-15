#pragma once
static void wirelessTests() {
    std::vector<core::Network> networks{{L"LAN", L"192.168.7.0/24", 0xC0A80702, 0xFFFFFF00}};
    std::wstring addresses = L"1: lo inet 127.0.0.1/8 scope host lo\n"
                             L"2: rmnet_data0 inet 10.0.0.7/24 scope global rmnet_data0\n"
                             L"3: tun0 inet 192.168.7.8/24 scope global tun0\n"
                             L"4: wlan0 inet 192.168.7.9/24 scope global wlan0\n";
    check(core::WifiEndpoints(addresses, L"\r\n", networks) ==
              std::vector<std::wstring>{L"192.168.7.9:5555"},
          "Wi-Fi address excludes cellular, VPN and loopback with empty property");
    check(core::WifiEndpoints(L"4: custom0@if2 inet 192.168.7.9/24 scope global custom0\n",
                              L"custom0\r\n", networks)
                  .size() == 1,
          "Wi-Fi interface property and interface peer suffix supported");
    check(core::WifiEndpoints(addresses, L"wlan1", networks).empty(),
          "Wi-Fi property never falls back to another interface");
    check(core::WifiEndpoints(L"4: wlan0 inet 192.168.9.9/24\n", L"", networks).empty(),
          "Wi-Fi outside physical LAN is rejected");
    check(core::WifiEndpoints(L"4: wlan0 inet bad/24\n5: wlan0 inet 127.0.0.1/8\n", L"", networks)
              .empty(),
          "malformed and loopback Wi-Fi addresses rejected");
    core::Device usb{L"usb-target", L"Test phone", L"device", L"", core::Transport::Usb};
    struct FakeAdb {
        std::wstring addresses, state = L"device", serial = L"hardware-id";
        bool enableFails = false, listFails = false, noIdentity = false;
        int enabled = 0, connected = 0, calls = 0;
        std::atomic_bool *cancelOnEnable = nullptr;
        core::Result operator()(std::vector<std::wstring> const &args, DWORD) {
            ++calls;
            auto has = [&](std::wstring const &word) {
                return std::find(args.begin(), args.end(), word) != args.end();
            };
            if (has(L"ro.serialno"))
                return {0, args[1] == L"usb-target" ? (noIdentity ? L"" : L"hardware-id\r\n")
                                                    : serial};
            if (has(L"wifi.interface"))
                return {0, L""};
            if (has(L"addr"))
                return {0, addresses};
            if (has(L"tcpip")) {
                check(args == std::vector<std::wstring>{L"-s", L"usb-target", L"tcpip", L"5555"},
                      "tcpip command explicitly targets selected USB serial");
                ++enabled;
                if (cancelOnEnable)
                    *cancelOnEnable = true;
                return {enableFails ? 1u : 0u, L"adbd restart"};
            }
            if (args[0] == L"connect") {
                check(args[1] == L"192.168.7.9:5555", "connect uses device Wi-Fi at port 5555");
                ++connected;
                return {0, L"cannot connect"}; // adb may exit zero even on failure.
            }
            if (args[0] == L"devices") {
                // First attempt has not restarted yet; later attempts may become online.
                return {listFails ? 1u : 0u, L"List of devices attached\n192.168.7.9:5555 " +
                                                 (connected == 1 ? L"offline" : state) + L"\n"};
            }
            throw std::runtime_error("unexpected wireless ADB command");
        }
    };
    std::atomic_bool cancel{false};
    auto run = [&](FakeAdb &fake, core::Device const &device) {
        return core::EnableWireless(
            {}, device, networks, cancel,
            [&](auto const &args, DWORD timeout) { return fake(args, timeout); });
    };
    FakeAdb success{addresses};
    auto result = run(success, usb);
    check(result.result.ok() && result.enabled && success.connected == 2 &&
              result.endpoint == L"192.168.7.9:5555" && result.devices.size() == 1,
          "USB wireless switch waits for restart and verifies online hardware identity");
    FakeAdb mismatch{addresses};
    mismatch.serial = L"another-phone";
    check(!run(mismatch, usb).result.ok(), "wireless address for another phone is never success");
    FakeAdb unauthorized{addresses};
    unauthorized.state = L"unauthorized";
    check(!run(unauthorized, usb).result.ok() && unauthorized.connected == 6,
          "zero connect exit code and unauthorized transport never mean success; retries bounded");
    FakeAdb failedList{addresses};
    failedList.listFails = true;
    check(!run(failedList, usb).result.ok(),
          "failed device snapshot cannot confirm wireless success");
    FakeAdb failedEnable{addresses};
    failedEnable.enableFails = true;
    check(!run(failedEnable, usb).result.ok() && failedEnable.connected == 0,
          "tcpip failure prevents automatic connect");
    FakeAdb noWifi{L"2: rmnet_data0 inet 192.168.7.9/24\n"};
    check(!run(noWifi, usb).result.ok() && noWifi.enabled == 0,
          "no Wi-Fi fails before modifying device");
    FakeAdb ambiguous{addresses + L"5: wlan1 inet 192.168.7.10/24\n"};
    check(!run(ambiguous, usb).result.ok() && ambiguous.enabled == 0,
          "ambiguous Wi-Fi addresses fail before modifying device");
    FakeAdb noIdentity{addresses};
    noIdentity.noIdentity = true;
    check(!run(noIdentity, usb).result.ok() && noIdentity.enabled == 0,
          "missing USB identity fails before modifying device");
    auto wireless = usb;
    wireless.transport = core::Transport::Ip;
    FakeAdb invalid{addresses};
    check(!run(invalid, wireless).result.ok() && invalid.calls == 0,
          "wireless transports cannot enter USB handoff");
    cancel = true;
    check(run(invalid, usb).result.cancelled && invalid.calls == 0,
          "cancelled wireless switch performs no ADB calls");
    cancel = false;
    FakeAdb interrupted{addresses};
    interrupted.cancelOnEnable = &cancel;
    check(run(interrupted, usb).result.cancelled && interrupted.connected == 0,
          "close cancellation after tcpip prevents further connections");
}
