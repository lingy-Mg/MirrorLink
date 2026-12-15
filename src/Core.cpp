#include <winsock2.h>
#include <ws2tcpip.h>
#include "Core.h"
#include "Management.h"
#include "AdbDiagnostics.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iphlpapi.h>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <shlwapi.h>
#include <sstream>
#include <string_view>
#include <thread>

namespace core {
namespace fs = std::filesystem;
std::wstring ExeDir() {
    wchar_t p[32768]{};
    GetModuleFileNameW(nullptr, p, 32768);
    return fs::path(p).parent_path().wstring();
}
std::wstring DataDir() {
    wchar_t p[32768]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", p, 32768);
    auto d = fs::path(p) / L"MirrorLink";
    std::error_code e;
    fs::create_directories(d, e);
    return d.wstring();
}
std::wstring Utf8(std::string const &s) {
    if (s.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring o(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n);
    return o;
}
std::string Utf8(std::wstring const &s) {
    if (s.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}
std::wstring Quote(std::wstring const &s) {
    std::wstring o = L"\"";
    unsigned slashes = 0;
    for (auto c : s) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') {
            o.append(slashes * 2 + 1, L'\\');
            o += c;
        } else {
            o.append(slashes, L'\\');
            o += c;
        }
        slashes = 0;
    }
    o.append(slashes * 2, L'\\');
    return o + L"\"";
}
std::wstring NormalizeEndpoint(std::wstring s) {
    auto a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    if (a == s.npos)
        return {};
    s = s.substr(a, b - a + 1);
    std::wstring host, port;
    bool ipv6 = s.front() == L'[';
    if (ipv6) {
        auto end = s.find(L']');
        if (end == s.npos || end + 1 >= s.size() || s[end + 1] != L':')
            return {};
        host = s.substr(1, end - 1);
        port = s.substr(end + 2);
        IN6_ADDR addr{};
        if (InetPtonW(AF_INET6, host.c_str(), &addr) != 1)
            return {};
    } else {
        auto colon = s.find(L':');
        host = s.substr(0, colon);
        port = colon == s.npos ? L"5555" : s.substr(colon + 1);
        if (host.empty() || host.size() > 253 || host.front() == L'-' || host.back() == L'-' ||
            host.front() == L'.')
            return {};
        for (auto c : host)
            if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                  (c >= L'0' && c <= L'9') || c == L'.' || c == L'-'))
                return {};
        if (host.find(L"..") != host.npos)
            return {};
        if (std::all_of(host.begin(), host.end(),
                        [](wchar_t c) { return (c >= L'0' && c <= L'9') || c == L'.'; })) {
            IN_ADDR addr{};
            if (InetPtonW(AF_INET, host.c_str(), &addr) != 1)
                return {};
        }
    }
    if (port.empty() || port.size() > 5 ||
        !std::all_of(port.begin(), port.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return {};
    int p = std::stoi(port);
    if (p < 1 || p > 65535)
        return {};
    return (ipv6 ? L"[" + host + L"]" : host) + L":" + std::to_wstring(p);
}
wchar_t const *TransportLabel(Transport transport) {
    switch (transport) {
    case Transport::Usb:
        return L"USB";
    case Transport::Ip:
        return L"IP";
    case Transport::WirelessDebug:
        return L"无线调试";
    case Transport::Emulator:
        return L"模拟器";
    default:
        return L"ADB";
    }
}
static Transport TransportFromSerial(std::wstring_view id) {
    constexpr std::wstring_view emulatorPrefix = L"emulator-";
    if (id.starts_with(emulatorPrefix) && id.size() > emulatorPrefix.size() &&
        std::ranges::all_of(id.substr(emulatorPrefix.size()),
                            [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return Transport::Emulator;

    if (id.ends_with(L"."))
        id.remove_suffix(1);
    if (id.ends_with(L".local"))
        id.remove_suffix(6);
    if (id.ends_with(L"._adb-tls-connect._tcp"))
        return Transport::WirelessDebug;
    if (id.find(L':') != id.npos || id.find(L"._tcp") != id.npos)
        return Transport::Ip;
    return Transport::Usb;
}
std::vector<Device> ParseDevices(std::wstring const &s) {
    std::vector<Device> out;
    std::wistringstream in(s);
    std::wstring line;
    while (std::getline(in, line)) {
        std::wistringstream row(line);
        Device d;
        row >> d.id >> d.state;
        if (d.state != L"device" && d.state != L"offline" && d.state != L"unauthorized" &&
            d.state != L"no")
            continue;
        if (d.state == L"no")
            d.state = L"unauthorized";
        d.transport = TransportFromSerial(d.id);
        std::wstring token;
        while (row >> token) {
            if (token.starts_with(L"usb:"))
                d.transport = Transport::Usb;
            if (token.starts_with(L"model:"))
                d.name = token.substr(6);
            if (token.starts_with(L"transport_id:"))
                d.transportId = token.substr(13);
        }
        d.model = d.name;
        std::replace(d.name.begin(), d.name.end(), L'_', L' ');
        bool network = d.transport == Transport::Ip || d.transport == Transport::WirelessDebug;
        if (d.name.empty())
            d.name = network ? L"网络设备" : L"Android 设备";
        if (network)
            d.endpoint = d.id;
        Identify(d);
        out.push_back(d);
    }
    return out;
}
std::vector<Device> ParseMdns(std::wstring const &s) {
    std::vector<Device> out;
    std::wistringstream in(s);
    std::wstring line;
    while (std::getline(in, line)) {
        std::wistringstream row(line);
        std::wstring service, type, address;
        row >> service >> type >> address;
        if (type.ends_with(L"."))
            type.pop_back();
        bool pairing = type == L"_adb-tls-pairing._tcp";
        bool wireless = pairing || type == L"_adb-tls-connect._tcp";
        if (!wireless && type != L"_adb._tcp")
            continue;
        auto ep = NormalizeEndpoint(address);
        if (ep.empty())
            continue;
        Device d;
        d.id = service;
        d.endpoint = ep;
        d.name = L"网络设备";
        d.transport = wireless ? Transport::WirelessDebug : Transport::Ip;
        d.pairing = pairing;
        d.state = d.pairing ? L"pair" : L"discovered";
        Identify(d);
        out.push_back(d);
    }
    return out;
}
std::vector<std::wstring> WifiEndpoints(std::wstring const &addresses,
                                        std::wstring const &wifiInterface,
                                        std::vector<Network> const &networks) {
    auto trim = [](std::wstring s) {
        auto start = s.find_first_not_of(L" \t\r\n");
        return start == s.npos ? L"" : s.substr(start, s.find_last_not_of(L" \t\r\n") - start + 1);
    };
    auto preferred = trim(wifiInterface);
    std::wistringstream lines(addresses);
    std::wstring line;
    std::vector<std::wstring> out;
    while (std::getline(lines, line)) {
        std::wistringstream row(line);
        std::wstring index, iface, family, address;
        row >> index >> iface >> family >> address;
        iface = iface.substr(0, iface.find(L'@'));
        // Never select the default Internet route: it may belong to mobile data or a VPN.
        bool wifi = preferred.empty() ? std::regex_match(iface, std::wregex(L"(wlan|wifi)[0-9]+"))
                                      : iface == preferred;
        if (!wifi || family != L"inet" || address.find(L'/') == address.npos)
            continue;
        auto ip = address.substr(0, address.find(L'/'));
        IN_ADDR raw{};
        if (InetPtonW(AF_INET, ip.c_str(), &raw) != 1)
            continue;
        auto value = ntohl(raw.s_addr);
        if ((value >> 24) == 0 || (value >> 24) == 127 || (value >> 24) >= 224 ||
            (value >> 16) == 0xA9FE)
            continue;
        auto endpoint = NormalizeEndpoint(ip + L":5555");
        if (!endpoint.empty() && AllowedEndpoint(endpoint, networks) &&
            std::find(out.begin(), out.end(), endpoint) == out.end())
            out.push_back(endpoint);
    }
    return out;
}
WirelessResult EnableWireless(Settings const &settings, Device const &device,
                              std::vector<Network> const &networks, std::atomic_bool &cancel,
                              AdbCommand command) {
    WirelessResult out;
    auto fail = [&](std::wstring message) {
        out.result = {1, std::move(message), false, cancel.load()};
        return out;
    };
    if (cancel)
        return fail(L"已取消无线连接。");
    if (device.transport != Transport::Usb || device.state != L"device" || device.id.empty())
        return fail(L"请先通过 USB 连接并授权目标设备。");
    auto adb = Tool(settings, L"adb.exe");
    if (!command)
        command = [&](auto const &args, DWORD timeout) {
            if (args[0] == L"connect")
                return AdbHost(settings, HostOperation::Connect, args[1], timeout, &cancel);
            if (args[0] == L"devices")
                return DeviceSnapshot(settings, &cancel, timeout);
            if (args.size() >= 4 && args[0] == L"-s" && args[2] == L"shell") {
                // Only the fixed getprop/ip argument lists below go through this path.
                std::wstring line;
                for (size_t i = 3; i < args.size(); ++i)
                    line += (i == 3 ? L"" : L" ") + ShellQuote(args[i]);
                return Shell(settings, args[1], line, timeout, &cancel);
            }
            return Run(adb, args, timeout, &cancel);
        };
    auto trim = [](std::wstring s) {
        auto start = s.find_first_not_of(L" \t\r\n");
        return start == s.npos ? L"" : s.substr(start, s.find_last_not_of(L" \t\r\n") - start + 1);
    };
    auto serial = command({L"-s", device.id, L"shell", L"getprop", L"ro.serialno"}, 4000);
    if (!serial.ok() || trim(serial.text).empty())
        return fail(L"无法读取 USB 设备标识，请保持 USB 连接并确认调试授权。\n" + serial.text);
    auto iface = command({L"-s", device.id, L"shell", L"getprop", L"wifi.interface"}, 4000);
    auto addresses =
        command({L"-s", device.id, L"shell", L"ip", L"-o", L"-4", L"addr", L"show", L"up"}, 4000);
    if (!addresses.ok())
        return fail(L"无法读取设备 Wi-Fi 地址，请保持 USB 连接。\n" + addresses.text);
    auto endpoints = WifiEndpoints(addresses.text, iface.ok() ? iface.text : L"", networks);
    if (endpoints.size() != 1)
        return fail(endpoints.empty()
                        ? L"未找到电脑所在物理局域网内的设备 Wi-Fi 地址，请确认双方连接同一局域网。"
                        : L"设备有多个可用 Wi-Fi 地址，无法确定目标，请手动连接。");
    out.endpoint = endpoints.front();
    if (cancel)
        return fail(L"已取消无线连接。");
    auto enabled = command({L"-s", device.id, L"tcpip", L"5555"}, 6000);
    if (!enabled.ok())
        return fail(L"开启 ADB 5555 失败。\n" + enabled.text);
    out.enabled = true;
    // adbd restarts asynchronously. A successful `adb connect` exit code alone is insufficient.
    auto deadline = GetTickCount64() + 25000;
    std::wstring detail;
    for (int attempt = 0; attempt < 6 && !cancel && GetTickCount64() < deadline; ++attempt) {
        for (int i = 0; i < 10 && !cancel; ++i)
            Sleep(50);
        if (cancel)
            break;
        auto connect = command({L"connect", out.endpoint}, 1800);
        detail = connect.text;
        auto list = command({L"devices", L"-l"}, 2000);
        if (!list.ok())
            continue;
        out.devices = ParseDevices(list.text);
        auto online = std::find_if(out.devices.begin(), out.devices.end(), [&](auto const &d) {
            return d.id == out.endpoint && d.state == L"device";
        });
        if (online == out.devices.end())
            continue;
        auto identity = command({L"-s", out.endpoint, L"shell", L"getprop", L"ro.serialno"}, 2000);
        if (!identity.ok())
            continue;
        if (trim(identity.text) != trim(serial.text))
            return fail(L"无线地址对应的设备与 USB 目标不一致，请检查网络后重试。");
        online->serial = trim(identity.text);
        online->identityChecked = true;
        out.result = {0, L"无线连接成功，可以拔掉 USB。"};
        return out;
    }
    return fail(L"ADB 5555 已开启，但无线连接尚未验证成功。请保留 USB，检查手机授权、Wi-Fi "
                L"和网络隔离后重试。\n" +
                detail);
}
std::wstring Tool(Settings const &s, std::wstring const &name) {
    std::error_code ec;
    if (!s.toolDir.empty()) {
        auto p = fs::path(s.toolDir) / name;
        return fs::exists(p, ec) ? p.wstring() : L"";
    }
    auto p = fs::path(ExeDir()) / L"tools" / name;
    if (fs::exists(p, ec))
        return p.wstring();
    p = fs::path(ExeDir()) / name;
    if (fs::exists(p, ec))
        return p.wstring();
    wchar_t buf[32768]{};
    auto n = SearchPathW(nullptr, name.c_str(), nullptr, 32768, buf, nullptr);
    return n > 0 && n < 32768 ? buf : L"";
}
Result Run(std::wstring const &exe, std::vector<std::wstring> const &args, DWORD timeout,
           std::atomic_bool *cancel, std::function<void(std::wstring)> progress) {
    Result r;
    if (cancel && *cancel)
        return {1, L"已取消", false, true};
    AdbTiming timing(AdbPhase::Cli);
    if (exe.empty()) {
        r.text = L"找不到 adb.exe，请在设置中检查工具目录。";
        return r;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE read{}, write{};
    // ADB can return many pages of package metadata or base64 icons at once.
    // Keep draining a full pipe instead of making the child wait one poll per page.
    constexpr DWORD pipeSize = 64 * 1024;
    if (!CreatePipe(&read, &write, &sa, pipeSize)) {
        r.text = L"无法创建进程输出管道。";
        return r;
    }
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write;
    si.hStdError = write;
    si.hStdInput = input;
    std::wstring command = Quote(exe);
    for (auto const &a : args)
        command += L" " + Quote(a);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, fs::path(exe).parent_path().c_str(), &si, &pi);
    auto err = GetLastError();
    CloseHandle(write);
    if (input != INVALID_HANDLE_VALUE)
        CloseHandle(input);
    if (!ok) {
        CloseHandle(read);
        r.text = L"无法启动工具，Windows 错误 " + std::to_wstring(err);
        return r;
    }
    CloseHandle(pi.hThread);
    auto start = GetTickCount64();
    std::string bytes;
    bool truncated = false;
    char buf[16384];
    auto drain = [&] {
        DWORD available{}, n{};
        size_t drained = 0;
        while (PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr) && available &&
               drained < pipeSize) {
            if (!ReadFile(read, buf, (DWORD)std::min<size_t>(sizeof(buf), available), &n,
                          nullptr) ||
                !n)
                break;
            drained += n;
            if (progress)
                progress(Utf8(std::string(buf, n)));
            if (bytes.size() + n <= 4 * 1024 * 1024)
                bytes.append(buf, n);
            else
                truncated = true;
        }
        return drained;
    };
    for (;;) {
        auto readBytes = drain();
        auto wait = readBytes >= pipeSize ? 0 : readBytes ? 2 : 20;
        if (WaitForSingleObject(pi.hProcess, wait) == WAIT_OBJECT_0)
            break;
        if ((cancel && *cancel) || GetTickCount64() - start > timeout) {
            r.cancelled = cancel && *cancel;
            r.timedOut = !r.cancelled;
            TerminateProcess(pi.hProcess, 124);
            WaitForSingleObject(pi.hProcess, 1000);
            break;
        }
    }
    drain();
    GetExitCodeProcess(pi.hProcess, &r.code);
    CloseHandle(pi.hProcess);
    CloseHandle(read);
    r.text = Utf8(bytes);
    if (truncated) {
        r.code = 1;
        r.text = L"输出超过大小限制，请缩小查询范围。\n" + r.text;
    }
    if (r.cancelled)
        r.text = L"操作已取消。\n" + r.text;
    if (r.timedOut)
        r.text = L"操作超时，请检查设备是否在线。\n" + r.text;
    return r;
}
static std::wstring const &Config() {
    static const auto path = DataDir() + L"\\settings.ini";
    return path;
}
static std::wstring Read(std::wstring const &section, std::wstring const &key,
                         std::wstring const &fallback = L"") {
    wchar_t b[4096]{};
    GetPrivateProfileStringW(section.c_str(), key.c_str(), fallback.c_str(), b, 4096,
                             Config().c_str());
    return b;
}
static void Write(std::wstring const &section, std::wstring const &key, std::wstring const &value) {
    static std::mutex mutex;
    std::lock_guard guard(mutex);
    auto f = Config();
    if (!fs::exists(f)) {
        std::ofstream stream(fs::path(f), std::ios::binary);
        stream.put('\xFF');
        stream.put('\xFE');
    }
    WritePrivateProfileStringW(section.c_str(), key.c_str(), value.c_str(), f.c_str());
}
MainWindowSize LoadMainWindowSize() {
    std::wistringstream input(Read(L"main_window", L"size"));
    MainWindowSize size;
    if (input >> size.width >> size.height && size.width > 0 && size.height > 0 &&
        (input >> std::ws).eof())
        return size;
    return {};
}
void SaveMainWindowSize(MainWindowSize const &size) {
    Write(L"main_window", L"size",
          std::to_wstring(size.width) + L" " + std::to_wstring(size.height));
}
Settings LoadSettings() {
    Settings s;
    s.toolDir = Read(L"app", L"tools");
    s.theme = std::clamp(GetPrivateProfileIntW(L"app", L"theme", 0, Config().c_str()), 0u, 2u);
    s.quality = std::clamp(GetPrivateProfileIntW(L"app", L"quality", 1, Config().c_str()), 0u, 2u);
    s.autoSearch = Read(L"app", L"search", L"1") == L"1";
    s.autoReconnect = Read(L"app", L"reconnect", L"0") == L"1";
    for (int i = 0; i < 8; ++i) {
        auto ep = NormalizeEndpoint(Read(L"recent", std::to_wstring(i)));
        if (!ep.empty())
            s.recent.push_back(ep);
    }
    return s;
}
void SaveSettings(Settings const &s) {
    Write(L"app", L"tools", s.toolDir);
    Write(L"app", L"theme", std::to_wstring(s.theme));
    Write(L"app", L"quality", std::to_wstring(s.quality));
    Write(L"app", L"search", s.autoSearch ? L"1" : L"0");
    Write(L"app", L"reconnect", s.autoReconnect ? L"1" : L"0");
    for (int i = 0; i < 8; ++i)
        Write(L"recent", std::to_wstring(i), i < (int)s.recent.size() ? s.recent[i] : L"");
}
std::wstring Alias(std::wstring const &id) { return Read(L"names", id); }
void SaveAlias(std::wstring const &id, std::wstring const &name) { Write(L"names", id, name); }
static std::wstring Ip(uint32_t a) {
    IN_ADDR addr{};
    addr.s_addr = htonl(a);
    wchar_t b[32]{};
    InetNtopW(AF_INET, &addr, b, 32);
    return b;
}
std::vector<Network> Networks() {
    ULONG size = 16000;
    std::vector<BYTE> bytes(size);
    auto p = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(bytes.data());
    auto code = GetAdaptersAddresses(AF_INET,
                                     GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                         GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
                                     nullptr, p, &size);
    if (code == ERROR_BUFFER_OVERFLOW) {
        bytes.resize(size);
        p = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(bytes.data());
        code = GetAdaptersAddresses(AF_INET,
                                    GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS,
                                    nullptr, p, &size);
    }
    std::vector<Network> out;
    if (code != NO_ERROR)
        return out;
    std::set<uint32_t> seen;
    for (auto a = p; a; a = a->Next)
        if (a->OperStatus == IfOperStatusUp &&
            (a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211) &&
            !IsExcludedAdapter(std::wstring(a->FriendlyName) + L" " + a->Description))
            for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
                MIB_IF_ROW2 physical{};
                physical.InterfaceLuid = a->Luid;
                if (GetIfEntry2(&physical) != NO_ERROR ||
                    !physical.InterfaceAndOperStatusFlags.HardwareInterface ||
                    physical.InterfaceAndOperStatusFlags.FilterInterface ||
                    physical.TunnelType != TUNNEL_TYPE_NONE)
                    continue;
                if (u->Address.lpSockaddr->sa_family != AF_INET)
                    continue;
                auto raw = reinterpret_cast<sockaddr_in *>(u->Address.lpSockaddr)->sin_addr;
                auto address = ntohl(raw.s_addr);
                if ((address >> 24) == 127 || (address >> 16) == 0xA9FE ||
                    u->OnLinkPrefixLength == 0 || u->OnLinkPrefixLength > 30)
                    continue;
                auto prefix = std::max(24u, (unsigned)u->OnLinkPrefixLength);
                uint32_t mask = 0xFFFFFFFFu << (32 - prefix);
                if (!seen.insert(address & mask).second)
                    continue;
                out.push_back({a->FriendlyName, Ip(address & mask) + L"/" + std::to_wstring(prefix),
                               address, mask, a->Ipv4Metric + (a->FirstGatewayAddress ? 0 : 10000),
                               a->IfIndex, 0xFFFFFFFFu << (32 - u->OnLinkPrefixLength)});
            }
    std::stable_sort(out.begin(), out.end(),
                     [](auto const &a, auto const &b) { return a.preference < b.preference; });
    return out;
}
bool IsAdb(std::wstring const &ip, unsigned port, uint32_t source, uint32_t interfaceIndex) {
    static const bool ready = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    if (!ready)
        return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return false;
    if (source) {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(source);
        if (bind(s, reinterpret_cast<sockaddr *>(&local), sizeof(local)) != 0) {
            closesocket(s);
            return false;
        }
        DWORD idx = htonl(interfaceIndex);
        if (interfaceIndex && setsockopt(s, IPPROTO_IP, IP_UNICAST_IF,
                                         reinterpret_cast<char *>(&idx), sizeof(idx)) != 0) {
            closesocket(s);
            return false;
        }
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    if (InetPtonW(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        return false;
    }
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
    connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
    fd_set writes;
    FD_ZERO(&writes);
    FD_SET(s, &writes);
    timeval tv{0, 250000};
    bool valid = false;
    if (select(0, nullptr, &writes, nullptr, &tv) > 0) {
        int error = 0, len = sizeof(error);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &len);
        if (!error) {
            mode = 0;
            ioctlsocket(s, FIONBIO, &mode);
            DWORD ms = 350;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char *>(&ms), sizeof(ms));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char *>(&ms), sizeof(ms));
            const char payload[] = "host::";
            uint32_t checksum = 0;
            for (char c : payload)
                checksum += (unsigned char)c;
            uint32_t packet[6]{0x4E584E43,      0x01000000, 4096,
                               sizeof(payload), checksum,   0x4E584E43 ^ 0xFFFFFFFF};
            char wire[sizeof(packet) + sizeof(payload)];
            memcpy(wire, packet, sizeof(packet));
            memcpy(wire + sizeof(packet), payload, sizeof(payload));
            if (send(s, wire, sizeof(wire), 0) == sizeof(wire)) {
                uint32_t reply[6]{};
                int got = 0;
                auto deadline = GetTickCount64() + 600;
                while (got < sizeof(reply) && GetTickCount64() < deadline) {
                    DWORD remaining = (DWORD)std::min<ULONGLONG>(350, deadline - GetTickCount64());
                    if (!remaining)
                        break;
                    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char *>(&remaining),
                               sizeof(remaining));
                    auto n = recv(s, reinterpret_cast<char *>(reply) + got, sizeof(reply) - got, 0);
                    if (n <= 0)
                        break;
                    got += n;
                }
                valid =
                    got == sizeof(reply) && reply[5] == (reply[0] ^ 0xFFFFFFFFu) &&
                    (reply[0] == 0x48545541 || reply[0] == 0x4E584E43 || reply[0] == 0x534C5453) &&
                    reply[3] <= 1024 * 1024;
            }
        }
    }
    closesocket(s);
    return valid;
}
void Scan(Network const &n, std::atomic_bool &cancel, std::function<void(Device)> const &found,
          std::function<void(int, int)> const &progress, std::vector<Device> const &existing) {
    uint32_t base = n.scanBase ? n.scanBase : (n.address & n.mask);
    bool wider = n.lanMask && n.lanMask < n.mask;
    uint32_t first = base + (wider ? 0 : 1), last = (base | ~n.mask) + (wider ? 1 : 0);
    int total = (int)(last - first);
    if (total < 1 || total > 256)
        return;
    std::atomic_int next{0}, done{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t)
        workers.emplace_back([&] {
            while (!cancel) {
                int i = next.fetch_add(1);
                if (i >= total)
                    break;
                auto ip = Ip(first + i);
                auto host = first + i;
                if (host != n.address &&
                    (!n.lanMask ||
                     (host != (n.address & n.lanMask) && host != (n.address | ~n.lanMask))) &&
                    std::none_of(existing.begin(), existing.end(),
                                 [&](auto const &d) {
                                     return d.state == L"device" && d.endpoint == ip + L":5555";
                                 }) &&
                    IsAdb(ip, 5555, n.address, n.interfaceIndex)) {
                    Device d;
                    d.id = d.endpoint = ip + L":5555";
                    d.transport = Transport::Ip;
                    d.state = L"discovered";
                    d.name = L"局域网设备";
                    found(d);
                }
                int count = ++done;
                progress(count, total);
            }
        });
    for (auto &t : workers)
        t.join();
}
Session::~Session() {
    if (process)
        CloseHandle(process);
}
bool Session::running() const { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
std::shared_ptr<Session> Launch(Settings const &settings, std::wstring const &id,
                                std::wstring const &name, std::wstring &error) {
    auto exe = Tool(settings, L"scrcpy.exe"), adb = Tool(settings, L"adb.exe");
    if (exe.empty() || adb.empty()) {
        error = L"找不到 scrcpy.exe 或 adb.exe，请检查工具目录。";
        return {};
    }
    std::error_code ec;
    if (!fs::exists(fs::path(exe).parent_path() / L"scrcpy-server", ec)) {
        error = L"工具目录缺少 scrcpy-server，请选择完整的 scrcpy 文件夹。";
        return {};
    }
    auto session = std::make_shared<Session>();
    session->adb = adb;
    session->log = DataDir() + L"\\scrcpy-" + std::to_wstring(GetTickCount64()) + L".log";
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(session->log.c_str(), GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        error = L"无法写入投屏日志。";
        return {};
    }
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, 0, nullptr);
    std::wstring command = Quote(exe) + L" --serial " + Quote(id) + L" --window-title " +
                           Quote(L"镜连 · " + name) + L" --no-audio";
    if (settings.quality == 0)
        command += L" --max-size=1024 --max-fps=30 --video-bit-rate=4M";
    else if (settings.quality == 1)
        command += L" --max-size=1920 --max-fps=60 --video-bit-rate=8M";
    else
        command += L" --max-fps=60 --video-bit-rate=16M";
    // Explicit child environment avoids modifying the user's global ADB
    // configuration.
    std::map<std::wstring, std::wstring> env;
    auto block = GetEnvironmentStringsW();
    for (auto p = block; *p; p += wcslen(p) + 1) {
        std::wstring entry = p;
        auto pos = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
        if (pos != entry.npos) {
            auto key = entry.substr(0, pos);
            std::transform(key.begin(), key.end(), key.begin(), towupper);
            env[key] = entry.substr(pos + 1);
        }
    }
    FreeEnvironmentStringsW(block);
    env[L"ADB"] = adb;
    env[L"SCRCPY_SERVER_PATH"] = (fs::path(exe).parent_path() / L"scrcpy-server").wstring();
    std::wstring child;
    for (auto const &[k, v] : env) {
        child += k + L"=" + v;
        child.push_back(0);
    }
    child.push_back(0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = input;
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, child.data(),
                             fs::path(exe).parent_path().c_str(), &si, &pi);
    auto e = GetLastError();
    CloseHandle(log);
    if (input != INVALID_HANDLE_VALUE)
        CloseHandle(input);
    if (!ok) {
        error = L"无法启动投屏，Windows 错误 " + std::to_wstring(e);
        return {};
    }
    CloseHandle(pi.hThread);
    session->process = pi.hProcess;
    session->pid = pi.dwProcessId;
    return session;
}
void Focus(DWORD pid) {
    EnumWindows(
        [](HWND hwnd, LPARAM p) -> BOOL {
            DWORD owner{};
            GetWindowThreadProcessId(hwnd, &owner);
            if (owner == (DWORD)p && IsWindowVisible(hwnd)) {
                ShowWindowAsync(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)pid);
}
std::wstring ReadLog(std::wstring const &file) {
    std::ifstream f(fs::path(file), std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), {});
    if (text.size() > 12000)
        text = text.substr(text.size() - 12000);
    return Utf8(text);
}
} // namespace core
