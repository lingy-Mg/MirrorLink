#pragma once
#include "../src/Management.h"
#include "../src/CastInput.h"
#include "../src/Apk.h"
#include "../src/Association.h"
#include <shlobj.h>
#include <thumbcache.h>
#include <shlwapi.h>
#include <sstream>
static void managementTests() {
    check(!core::AdbHost({}, core::HostOperation::Disconnect, L"", 100).ok() &&
              !core::Shell({}, L"", L"am get-current-user", 100).ok(),
          "ADB refuses unscoped disconnect and shell commands");
    std::atomic_bool stopped{true};
    check(core::Shell({}, L"fixture", L"am get-current-user", 100, &stopped).cancelled &&
              core::DeviceSnapshot({}, &stopped).cancelled,
          "Cancelled reads skip both native ADB and CLI fallback");
    core::CastInput channel;
    check(!channel.Post(core::CastAction::Pin) && !channel.Post(static_cast<core::CastAction>(-1)),
          "Cast channel accepts only Android control keys");
    bool queued = true;
    for (int i = 0; i < 8; ++i)
        queued &= channel.Post(core::CastAction::VolumeUp);
    check(queued && !channel.Post(core::CastAction::Home), "Pending cast keys stay bounded");
    channel.Stop();
    check(!channel.Post(core::CastAction::Home), "Stopped cast channel refuses new keys");
    std::vector<core::Device> targets{{L"a", L"A", L"device"}, {L"b", L"B", L"device"}};
    check(core::PickInstallDevice(targets, {0, 10}, L"b") == 1,
          "APK defaults to the previously selected online device");
    check(core::PickInstallDevice(targets, {0, 10}, L"missing") == 0 &&
              core::PickInstallDevice(targets, {0, 10}, L"") == 0,
          "APK defaults to the first device when previous target is absent or unset");
    check(core::PickInstallDevice(targets, {-1, 10}, L"a") == 1 &&
              core::PickInstallDevice(targets, {-1, -1}, L"b") == -1,
          "APK default skips devices whose current Android user is unknown");
    check(core::PickInstallDevice(targets, {core::PendingUser, 10}, L"") == -1 &&
              core::PickInstallDevice(targets, {0, core::PendingUser}, L"b") == -1,
          "out-of-order replies wait for earlier or preferred installation targets");
    check(core::PickInstallDevice(targets, {core::PendingUser, 10}, L"b") == 1 &&
              core::PickInstallDevice(targets, {0, core::PendingUser}, L"") == 0,
          "ready installation target does not wait on lower-priority devices");
    targets[1].state = L"unauthorized";
    check(core::PickInstallDevice(targets, {0, 10}, L"b") == 0 &&
              core::PickInstallDevice({}, {}, L"a") == -1 &&
              core::PickInstallDevice(targets, {}, L"a") == -1,
          "APK default excludes unauthorized targets and safely handles an empty list");
    auto targetFile =
        (std::filesystem::temp_directory_path() /
         (L"mirrorlink-target-test-" + std::to_wstring(GetCurrentProcessId()) + L".dat"))
            .wstring();
    check(core::SaveApkTarget(L"设备-USB-1", targetFile) &&
              core::LoadApkTarget(targetFile) == L"设备-USB-1",
          "APK target persists Unicode atomically across launches");
    check(!core::SaveApkTarget(L"bad\nserial", targetFile) &&
              core::LoadApkTarget(targetFile) == L"设备-USB-1",
          "Invalid APK target does not overwrite the remembered device");
    DeleteFileW(targetFile.c_str());
    check(integration::ApkArgument({L"--install-apk", L"中文 path.APK"})
                  .ends_with(L"中文 path.APK") &&
              integration::ApkArgument({L"app.apk"}).ends_with(L"app.apk"),
          "APK file activation handles Chinese, spaces and uppercase extension");
    check(integration::ApkArgument({L"--install-apk"}).empty() &&
              integration::ApkArgument({L"app.apk", L"other.apk"}).empty() &&
              integration::ApkArgument({L"--diagnostics"}).empty() &&
              integration::ApkArgument({L"app.apk.exe"}).empty(),
          "APK activation rejects incomplete, multiple and unrelated arguments");
    check(core::ShellQuote(L"a'b;$(x)") == L"'a'\\''b;$(x)'",
          "Android shell quoting keeps metacharacters literal");
    check(core::RemotePath(L"/sdcard/a/../b//") == L"/sdcard/b", "remote path normalization");
    check(core::RemotePath(L"/../../") == L"/" && core::RemotePath(L"relative").empty(),
          "remote root boundary");
    check(core::JoinRemote(L"/sdcard", L"../escape").empty() &&
              core::JoinRemote(L"/sdcard", L"line\nbreak") == L"/sdcard/line\nbreak",
          "reject path traversal and preserve newline filenames");
    check(core::ValidPackage(L"com.example.test") && !core::ValidPackage(L"com.x; reboot"),
          "package identifier validation");
    auto apps = core::ParsePackages(L"noise\nMLPKG1\t10\ncom.x\t中文名称\t1.2\t0\t0\ncom."
                                    L"system\tSystem\t\t1\t1\nbad;cmd\tBad\t1\t0\t0\n");
    check(apps.result.ok() && apps.user == 10 && apps.items.size() == 2 &&
              apps.items[0].label == L"中文名称" && apps.items[1].disabled && apps.items[1].system,
          "package list preserves user, labels, empty version and flags");
    check(!core::ParsePackages(L"permission denied").result.ok(),
          "missing app protocol header is an error");
    auto transport = core::ParseDevices(L"fixture device model:Pixel transport_id:1234\n");
    check(transport.size() == 1 && transport.front().transportId == L"1234",
          "retain ADB transport id to discard stale hardware identity replies");
    auto models = core::ParseDevices(L"a device model:25019PNF3C\nb device model:MiTV_ANSP0\nc "
                                     L"device model:L50M5-AD\nd device model:unknown_exact_99\n");
    check(models.size() == 4 && models[0].name.find(L"15 Ultra") != std::wstring::npos &&
              models[1].name.find(L"65") != std::wstring::npos,
          "workbook phone and TV exact recognition");
    check(models[2].modelNote.find(L"歧义") != std::wstring::npos &&
              models[3].name == L"unknown exact 99",
          "ambiguous matches flagged and unknown models unchanged");
    for (auto name : {L"Tailscale", L"VMware VMnet8", L"vEthernet (Default Switch)",
                      L"WireGuard Tunnel", L"VPN Adapter"})
        check(core::IsExcludedAdapter(name), "exclude virtual or VPN adapter");
    check(!core::IsExcludedAdapter(L"Realtek Gaming 2.5GbE Family Controller"),
          "keep physical ethernet adapter");
    core::Network n{L"LAN", L"192.168.50.0/24", 0xC0A83264, 0xFFFFFF00};
    check(core::AllowedEndpoint(L"192.168.50.47:37123", {n}) &&
              !core::AllowedEndpoint(L"100.90.10.1:5555", {n}) &&
              !core::AllowedEndpoint(L"192.168.50.100:5555", {n}),
          "mDNS results restricted to physical LAN and exclude self");
    std::atomic_bool cancel{false};
    std::thread stop([&] {
        Sleep(90);
        cancel = true;
    });
    wchar_t exe[32768];
    GetModuleFileNameW(nullptr, exe, 32768);
    auto start = GetTickCount64();
    auto r = core::Run(exe, {L"--sleep"}, 10000, &cancel);
    stop.join();
    check(r.cancelled && !r.timedOut && GetTickCount64() - start < 1500,
          "long-running ADB process cancellation is prompt and distinct from timeout");
}

static int managementCommand(int argc, wchar_t **argv) {
    std::wstring command = argv[1];
    std::atomic_bool cancel{false};
    if (command == L"--cast-input" && argc == 3) {
        if (!GetEnvironmentVariableW(L"MIRRORLINK_FAKE_ADB", nullptr, 0) ||
            !GetEnvironmentVariableW(L"ANDROID_ADB_SERVER_PORT", nullptr, 0))
            return 2;
        core::Session cast;
        cast.process = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        cast.adb = argv[2];
        core::CastInput channel;
        std::thread worker([&] {
            channel.Run(cast, L"fixture",
                        [](bool ok) { std::cout << (ok ? "recovered" : "failed") << std::endl; });
        });
        char key{};
        bool accepted = true;
        while (std::cin >> key) {
            if (key == 'x')
                break;
            if (key == 'q') {
                SetEvent(cast.process);
                break;
            }
            accepted &= channel.Post(static_cast<core::CastAction>(key - '0'));
        }
        if (key != 'q')
            channel.Stop();
        worker.join();
        return accepted ? 0 : 1;
    }
    if (command == L"--apk" && argc >= 3) {
        auto info = apk::Read(argv[2]);
        std::cout << "valid=" << info.valid << " icon=" << bool(info.icon) << "\n"
                  << core::Utf8(info.package) << "\n"
                  << core::Utf8(info.label) << "\n"
                  << core::Utf8(info.version) << "\n"
                  << core::Utf8(info.iconKind) << "\n"
                  << core::Utf8(info.error) << "\n";
        if (info.icon && argc >= 4 && !apk::WritePng(info.icon, argv[3]))
            return 2;
        return info.valid ? 0 : 1;
    }
    if (command == L"--register-apk" && argc >= 3) {
        std::wstring error;
        auto ok = integration::RegisterApk(argv[2], error);
        std::cout << core::Utf8(error);
        return ok ? 0 : 1;
    }
    if (command == L"--association-exe" && argc >= 3) {
        wchar_t value[32768];
        DWORD size = 32768;
        auto hr =
            AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, L".apk", L"open", value, &size);
        if (FAILED(hr))
            return 1;
        std::cout << core::Utf8(std::wstring(value)) << "\n";
        return CompareStringOrdinal(value, -1, argv[2], -1, TRUE) == CSTR_EQUAL ? 0 : 1;
    }
    if (command == L"--unregister-apk" && argc >= 3) {
        std::wstring error;
        auto ok = integration::UnregisterApk(argv[2], error);
        std::cout << core::Utf8(error);
        return ok ? 0 : 1;
    }
    if ((command == L"--icons" && argc >= 5) || (command == L"--icons-all" && argc >= 4)) {
        core::Settings settings;
        settings.toolDir = argv[2];
        auto packages = core::LoadPackages(settings, argv[3], &cancel);
        if (!packages.result.ok())
            return 1;
        std::vector<core::Package> batch;
        if (command == L"--icons-all") {
            size_t count = 0;
            for (size_t i = 0; i < packages.items.size(); i += 24) {
                std::vector<core::Package> current(packages.items.begin() + i,
                                                   packages.items.begin() +
                                                       std::min(i + 24, packages.items.size()));
                count += core::LoadPackageIcons(settings, argv[3], packages.user, current, &cancel)
                             .size();
            }
            std::cout << "icons=" << count << " packages=" << packages.items.size() << "\n";
            return count == packages.items.size() ? 0 : 1;
        }
        for (int i = 4; i < argc; ++i)
            for (auto const &p : packages.items)
                if (p.id == argv[i])
                    batch.push_back(p);
        auto icons = core::LoadPackageIcons(settings, argv[3], packages.user, batch, &cancel);
        for (auto const &[id, path] : icons)
            std::cout << core::Utf8(id) << " | " << core::Utf8(path) << "\n";
        return icons.size() == batch.size() && !icons.empty() ? 0 : 1;
    }
    if (command == L"--shell-icon" && argc >= 4) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto dll = LoadLibraryW(argv[2]);
        if (!dll)
            return 1;
        auto get = reinterpret_cast<HRESULT(__stdcall *)(REFCLSID, REFIID, void **)>(
            GetProcAddress(dll, "DllGetClassObject"));
        auto unload =
            reinterpret_cast<HRESULT(__stdcall *)()>(GetProcAddress(dll, "DllCanUnloadNow"));
        CLSID clsid;
        CLSIDFromString(integration::IconClass, &clsid);
        IClassFactory *factory{};
        HRESULT hr = get ? get(clsid, IID_PPV_ARGS(&factory)) : E_FAIL;
        IPersistFile *file{};
        if (SUCCEEDED(hr))
            hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&file));
        IExtractIconW *extract{};
        if (SUCCEEDED(hr))
            hr = file->Load(argv[3], STGM_READ);
        if (SUCCEEDED(hr))
            hr = file->QueryInterface(IID_PPV_ARGS(&extract));
        HICON large{}, smallIcon{};
        if (SUCCEEDED(hr))
            hr = extract->Extract(L"", 0, &large, &smallIcon, MAKELONG(256, 32));
        bool ok = hr == S_OK && large && smallIcon;
        if (large)
            DestroyIcon(large);
        if (smallIcon)
            DestroyIcon(smallIcon);
        if (extract)
            extract->Release();
        if (file)
            file->Release();
        if (factory)
            factory->Release();
        ok = ok && unload && unload() == S_OK;
        FreeLibrary(dll);
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (command == L"--shell-thumbnail" && argc >= 4) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto dll = LoadLibraryW(argv[2]);
        if (!dll)
            return 1;
        auto get = reinterpret_cast<HRESULT(__stdcall *)(REFCLSID, REFIID, void **)>(
            GetProcAddress(dll, "DllGetClassObject"));
        CLSID clsid;
        CLSIDFromString(integration::IconClass, &clsid);
        IClassFactory *factory{};
        HRESULT hr = get ? get(clsid, IID_PPV_ARGS(&factory)) : E_FAIL;
        IInitializeWithStream *initialize{};
        if (SUCCEEDED(hr))
            hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&initialize));
        IStream *stream{};
        if (SUCCEEDED(hr))
            hr = SHCreateStreamOnFileEx(argv[3], STGM_READ | STGM_SHARE_DENY_WRITE,
                                        FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
        if (SUCCEEDED(hr))
            hr = initialize->Initialize(stream, STGM_READ);
        IThumbnailProvider *thumbnail{};
        if (SUCCEEDED(hr))
            hr = initialize->QueryInterface(IID_PPV_ARGS(&thumbnail));
        HBITMAP bitmap{};
        WTS_ALPHATYPE alpha{};
        if (SUCCEEDED(hr))
            hr = thumbnail->GetThumbnail(256, &bitmap, &alpha);
        bool ok = hr == S_OK && bitmap && alpha == WTSAT_ARGB;
        if (bitmap)
            DeleteObject(bitmap);
        if (thumbnail)
            thumbnail->Release();
        if (initialize)
            initialize->Release();
        if (stream)
            stream->Release();
        if (factory)
            factory->Release();
        FreeLibrary(dll);
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (command == L"--adb-fixture" && argc == 4) {
        if (!GetEnvironmentVariableW(L"MIRRORLINK_FAKE_ADB", nullptr, 0) ||
            !GetEnvironmentVariableW(L"ANDROID_ADB_SERVER_PORT", nullptr, 0))
            return 2;
        core::Settings settings;
        settings.toolDir = argv[2];
        std::wstring mode = argv[3];
        core::Result r;
        if (mode == L"mdns")
            r = core::AdbHost(settings, core::HostOperation::Mdns, {}, 1500);
        else if (mode == L"connect" || mode == L"disconnect")
            r = core::AdbHost(settings,
                              mode == L"connect" ? core::HostOperation::Connect
                                                 : core::HostOperation::Disconnect,
                              L"fixture:5555", 1500);
        else if (mode == L"action")
            r = core::PackageAction(settings, L"fixture", 10, L"org.fixture.app", L"uninstall",
                                    &cancel);
        else if (mode == L"batch" || mode == L"single") {
            core::UploadJobs jobs;
            for (int i = 0; i < 32; ++i)
                jobs.emplace_back((std::filesystem::path(argv[2]) / L"sample").wstring(),
                                  L"/sdcard/" + std::to_wstring(i));
            size_t completed = 0;
            if (mode == L"batch") {
                uint64_t previous = 0;
                r = core::UploadFiles(L"fixture", jobs, completed, &cancel,
                                      [&](uint64_t done, uint64_t total, std::wstring const &) {
                                          if (done < previous || done > total)
                                              throw std::runtime_error("Batch progress");
                                          previous = done;
                                      });
            } else {
                for (auto const &[local, remote] : jobs) {
                    r = core::TransferFile(L"fixture", local, remote, true, 0, 0, &cancel);
                    if (!r.ok())
                        break;
                    ++completed;
                }
            }
            std::cout << completed << "\n";
        } else {
            std::thread stop;
            if (mode == L"cancel")
                stop = std::thread([&] {
                    Sleep(180);
                    cancel = true;
                });
            for (int i = 0; i < (mode == L"repeat" ? 16 : 1); ++i) {
                r = core::Shell(settings, L"fixture", L"am get-current-user",
                                mode == L"timeout" ? 260 : 2500, &cancel);
                if (!r.ok())
                    break;
            }
            if (stop.joinable())
                stop.join();
        }
        std::cout << r.code << " " << r.timedOut << " " << r.cancelled << "\n"
                  << core::Utf8(r.text);
        return r.ok() ? 0 : 1;
    }
    if (command == L"--install-test" && argc >= 5) {
        core::Settings settings;
        settings.toolDir = argv[2];
        auto result =
            core::InstallPackage(settings, L"fixture", std::stoi(argv[4]), argv[3], &cancel,
                                 [&](uint64_t done, uint64_t total, std::wstring const &phase) {
                                     std::cout << "PROGRESS " << done << " " << total << " "
                                               << core::Utf8(phase) << "\n";
                                 });
        std::cout << core::Utf8(result.text) << "\n";
        return result.ok() ? 0 : 1;
    }
    if (command == L"--transfer" && argc >= 7) {
        std::wstring mode = argv[5];
        bool push = mode.find(L"push") != mode.npos;
        uint64_t last = 0;
        auto result =
            core::TransferFile(argv[2], argv[3], argv[4], push, std::stoull(argv[6]), 0, &cancel,
                               [&](uint64_t done, uint64_t total, std::wstring const &) {
                                   if (done < last)
                                       throw std::runtime_error("Nonmonotonic transfer progress");
                                   last = done;
                                   std::cout << "PROGRESS " << done << " " << total << "\n";
                                   if (done && mode.find(L"cancel") != mode.npos)
                                       cancel = true;
                               });
        if (!result.ok())
            std::cerr << core::Utf8(result.text) << "\n";
        return result.ok() ? 0 : 1;
    }
    if (command == L"--networks") {
        for (auto const &n : core::Networks())
            std::cout << core::Utf8(n.name) << " | " << core::Utf8(n.cidr) << " | "
                      << n.interfaceIndex << "\n";
        return 0;
    }
    if (command == L"--snapshot") {
        auto r = core::DeviceSnapshot({});
        std::cout << core::Utf8(r.text);
        return r.ok() ? 0 : 1;
    }
    if (command == L"--directory" && argc >= 4) {
        auto r = core::ListDirectory(argv[2], argv[3], &cancel);
        if (!r.result.ok()) {
            std::cerr << core::Utf8(r.result.text);
            return 1;
        }
        for (auto const &f : r.items)
            std::cout << f.size << " " << (f.directory ? "DIR " : "FILE ") << core::Utf8(f.name)
                      << "\n";
        return 0;
    }
    if (command == L"--apps" && argc >= 3) {
        auto r = core::LoadPackages({}, argv[2], &cancel);
        if (!r.result.ok()) {
            std::cerr << core::Utf8(r.result.text);
            return 1;
        }
        std::cout << "user=" << r.user << " count=" << r.items.size() << "\n";
        for (auto const &p : r.items)
            std::cout << core::Utf8(p.id) << " | " << core::Utf8(p.label) << "\n";
        return 0;
    }
    return -1;
}
