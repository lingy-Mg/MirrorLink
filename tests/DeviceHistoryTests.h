#pragma once
static void deviceHistoryTests() {
    core::DeviceHistory history;
    auto usb = core::ParseDevices(L"usb-a device model:25019PNF3C\n").front();
    usb.serial = L"hardware-a";
    history.Remember(usb);
    history.Rename(usb, L"我的手机 \"主力\"\\测试");
    auto wifi = core::ParseDevices(L"192.168.7.9:5555 device model:25019PNF3C\n").front();
    wifi.serial = usb.serial;
    check(history.Remember(wifi), "new verified Wi-Fi address changes device history");
    history.Apply(wifi);
    check(wifi.alias == L"我的手机 \"主力\"\\测试" && history.items.size() == 1,
          "USB and Wi-Fi share note only after matching hardware identity");
    check(!history.Remember(wifi), "unchanged device history does not trigger persistence");
    core::Device nearby{L"mdns-service", L"网络设备", L"discovered", wifi.id,
                        core::Transport::WirelessDebug};
    history.Apply(nearby);
    check(nearby.name == usb.name && nearby.alias == wifi.alias && nearby.model == usb.model &&
              nearby.modelNote == usb.modelNote && nearby.remembered,
          "discovery restores exact name, model, source and note as historical information");
    core::Device moved = wifi;
    moved.id = moved.endpoint = L"192.168.7.10:5555";
    history.Remember(moved);
    history.Apply(moved);
    check(moved.alias == wifi.alias, "verified identity retains note when IP changes");
    history.Rename(usb, L"");
    history.Apply(wifi);
    check(wifi.alias.empty() && !wifi.name.empty(),
          "clearing a note restores device name across transports");
    history.Rename(usb, L"旧手机");
    auto other = wifi;
    other.serial = L"hardware-b";
    other.alias.clear();
    history.Remember(other);
    history.Apply(other);
    check(other.alias.empty(), "reused IP never transfers a verified different phone's note");
    core::Device reused{wifi.id, L"网络设备", L"discovered", wifi.id, core::Transport::Ip};
    history.Apply(reused);
    check(reused.alias.empty(), "rediscovery uses most recently verified IP owner");
    core::Device unknown{L"new-service", L"网络设备", L"discovered", L"192.168.7.99:5555",
                         core::Transport::Ip};
    history.Apply(unknown);
    check(unknown.model.empty() && unknown.alias.empty(),
          "unknown discovery never guesses hardware identity");
    core::DeviceHistory provisional;
    core::Device unconnected{wifi.id, L"网络设备", L"discovered", wifi.id, core::Transport::Ip};
    provisional.Rename(unconnected, L"预先备注");
    provisional.Remember(wifi);
    provisional.Apply(wifi);
    check(wifi.alias == L"预先备注" && provisional.items.size() == 1,
          "discovery note migrates when hardware identity becomes available");
    auto file = (std::filesystem::temp_directory_path() /
                 (L"mirrorlink-history-test-" + std::to_wstring(GetCurrentProcessId()) + L".dat"));
    check(core::SaveDeviceHistory(history, file.wstring()), "device history saves atomically");
    auto restored = core::LoadDeviceHistory(file.wstring());
    restored.Apply(usb);
    check(restored.items.size() == history.items.size() && usb.alias == L"旧手机" &&
              restored.items.front().info.modelNote == history.items.front().info.modelNote,
          "history round trip preserves Chinese notes and multiline model provenance");
    std::ofstream corrupt(file, std::ios::binary | std::ios::trunc);
    corrupt << "MirrorLinkDevices1 999999\n";
    corrupt.close();
    check(core::LoadDeviceHistory(file.wstring()).items.empty(),
          "corrupt history is bounded and ignored");
    std::filesystem::remove(file);
}
