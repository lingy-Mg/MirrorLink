#include <winsock2.h>
#include <ws2tcpip.h>
#include "Management.h"
#include "AdbSocket.h"
#include "AdbDiagnostics.h"
#include "Apk.h"
#include <wincrypt.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <chrono>
#include <iomanip>

#include <cstdio>
#include <cctype>
#include <ctime>

namespace core {
namespace fs = std::filesystem;
namespace {
std::mutex helperMutex;
std::set<std::wstring> preparedHelpers;
uint64_t helperGeneration = 0;
} // namespace
void ForgetDevice(std::wstring const &serial) {
    ForgetAdbFeatures(serial);
    std::lock_guard lock(helperMutex);
    ++helperGeneration;
    preparedHelpers.erase(serial);
}
enum class TransferPurpose { UserFile, AppHelper };
static Result TransferOne(std::unique_ptr<Socket> &connection, std::wstring const &serial,
                          std::wstring const &local, std::wstring const &remote, bool push,
                          uint64_t expectedSize, int64_t modified, std::atomic_bool *cancel,
                          TransferProgress const &progress,
                          TransferPurpose purpose = TransferPurpose::UserFile);
std::wstring ShellQuote(std::wstring const &s) {
    std::wstring out = L"'";
    for (auto c : s) {
        if (c == 0)
            throw std::runtime_error("Invalid path");
        out += c == L'\'' ? L"'\\''" : std::wstring(1, c);
    }
    return out + L"'";
}
bool ValidPackage(std::wstring const &s) {
    return !s.empty() && s.size() < 256 && s.front() != L'.' &&
           std::all_of(s.begin(), s.end(), [](auto c) {
               return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                      (c >= L'0' && c <= L'9') || c == L'_' || c == L'.';
           });
}
std::wstring RemotePath(std::wstring const &s) {
    if (s.empty() || s[0] != L'/' || s.size() > 1024 || s.find(L'\0') != s.npos)
        return {};
    std::vector<std::wstring> parts;
    std::wistringstream in(s);
    std::wstring p;
    while (std::getline(in, p, L'/')) {
        if (p.empty() || p == L".")
            continue;
        if (p == L"..") {
            if (!parts.empty())
                parts.pop_back();
        } else
            parts.push_back(p);
    }
    std::wstring out;
    for (auto const &part : parts)
        out += L"/" + part;
    return out.empty() ? L"/" : out;
}
static bool ValidLeaf(std::wstring const &name) {
    return !name.empty() && name != L"." && name != L".." && name.find(L'/') == name.npos &&
           name.find(L'\0') == name.npos;
}
std::wstring JoinRemote(std::wstring const &parent, std::wstring const &name) {
    if (!ValidLeaf(name))
        return {};
    return RemotePath(parent + L"/" + name);
}
std::wstring HumanSize(uint64_t n) {
    const wchar_t *units[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    double size = (double)n;
    int u = 0;
    while (size >= 1024 && u < 4) {
        size /= 1024;
        ++u;
    }
    std::wostringstream out;
    out << std::fixed << std::setprecision(u ? 1 : 0) << size << L" " << units[u];
    return out.str();
}
bool IsExcludedAdapter(std::wstring const &text) {
    auto s = text;
    std::transform(s.begin(), s.end(), s.begin(), towlower);
    for (auto token :
         {L"vpn",   L"virtual",  L"vethernet", L"vswitch", L"vmware",    L"hyper-v",   L"tap-",
          L"tap ",  L"tun ",     L"tunnel",    L"wintun",  L"wireguard", L"tailscale", L"zerotier",
          L"clash", L"sing-box", L"loopback",  L"docker",  L"container", L"虚拟",      L"隧道"})
        if (s.find(token) != s.npos)
            return true;
    return false;
}
bool AllowedEndpoint(std::wstring const &endpoint, std::vector<Network> const &networks) {
    auto colon = endpoint.rfind(L':');
    if (colon == endpoint.npos)
        return false;
    IN_ADDR addr{};
    if (InetPtonW(AF_INET, endpoint.substr(0, colon).c_str(), &addr) != 1)
        return false;
    auto ip = ntohl(addr.s_addr);
    return std::any_of(networks.begin(), networks.end(), [&](auto const &n) {
        auto mask = n.lanMask ? n.lanMask : n.mask;
        return (ip & mask) == (n.address & mask) && ip != n.address;
    });
}
Packages ParsePackages(std::wstring const &text) {
    Packages out;
    std::wistringstream in(text);
    std::wstring line;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        if (line.rfind(L"MLPKG1\t", 0) == 0) {
            try {
                out.user = std::stoi(line.substr(7));
                header = out.user >= 0;
            } catch (...) {
            }
            continue;
        }
        if (!header)
            continue;
        std::vector<std::wstring> parts;
        std::wistringstream row(line);
        std::wstring p;
        while (std::getline(row, p, L'\t'))
            parts.push_back(p);
        if (parts.size() < 5 || !ValidPackage(parts[0]))
            continue;
        out.items.push_back({parts[0], parts[1].empty() ? parts[0] : parts[1], parts[2],
                             parts[3] == L"1", parts[4] == L"1"});
        out.items.back().iconKey = parts[2] + L"|" + (parts.size() > 5 ? parts[5] : L"");
    }
    out.result.code = header ? 0 : 1;
    if (!header)
        out.result.text = L"无法读取应用清单。";
    return out;
}
Packages LoadPackages(Settings const &settings, std::wstring const &serial,
                      std::atomic_bool *cancel) {
    AdbTiming timing(AdbPhase::AppList);
    if (serial.empty() || serial.find(L'\0') != serial.npos)
        return {{1, L"缺少目标设备。"}};
    auto helper = fs::path(ExeDir()) / L"tools" / L"mirrorlink-packages.dex";
    std::wstring remote = L"/data/local/tmp/mirrorlink-packages-v3.dex";
    bool ready;
    uint64_t generation;
    {
        std::lock_guard lock(helperMutex);
        generation = helperGeneration;
        ready = preparedHelpers.contains(serial);
    }
    if (!ready) {
        auto features = AdbFeatures(serial, 1000, cancel);
        Result push;
        if (features.ok()) {
            std::unique_ptr<Socket> connection;
            push = TransferOne(connection, serial, helper.wstring(), remote, true, 0, 0, cancel, {},
                               TransferPurpose::AppHelper);
        } else {
            push = Run(Tool(settings, L"adb.exe"),
                       {L"-s", serial, L"push", helper.wstring(), remote}, 15000, cancel);
        }
        if (push.ok()) {
            std::lock_guard lock(helperMutex);
            if (generation == helperGeneration)
                preparedHelpers.insert(serial);
            ready = true;
        } else if (cancel && *cancel)
            return {push};
    }
    if (ready) {
        auto r = Shell(settings, serial,
                       L"CLASSPATH=" + ShellQuote(remote) +
                           L" app_process /system/bin MirrorLinkPackages",
                       45000, cancel);
        if (cancel && *cancel)
            return {r};
        auto apps = ParsePackages(r.text);
        if (r.ok() && apps.result.ok()) {
            std::stable_sort(apps.items.begin(), apps.items.end(),
                             [](auto const &a, auto const &b) { return a.label < b.label; });
            return apps;
        }
        std::lock_guard lock(helperMutex);
        preparedHelpers.erase(serial);
    }
    // Older vendor ROMs may deny the read-only helper. Use a single shell round trip fallback.
    auto r = Shell(
        settings, serial,
        L"u=$(am get-current-user); echo MLFALLBACK:$u; pm list packages --user $u; echo MLSYSTEM; "
        L"pm list packages -s --user $u; echo MLDISABLED; pm list packages -d --user $u",
        30000, cancel);
    Packages fallback;
    fallback.result = r;
    if (!r.ok())
        return fallback;
    std::map<std::wstring, Package> found;
    int phase = 0;
    bool valid = false;
    std::wistringstream in(r.text);
    std::wstring line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        if (line.rfind(L"MLFALLBACK:", 0) == 0) {
            try {
                fallback.user = std::stoi(line.substr(11));
                valid = true;
            } catch (...) {
            }
        } else if (line == L"MLSYSTEM")
            phase = 1;
        else if (line == L"MLDISABLED")
            phase = 2;
        else if (line.rfind(L"package:", 0) == 0) {
            auto id = line.substr(8);
            if (!ValidPackage(id))
                continue;
            auto &a = found[id];
            a.id = a.label = id;
            if (phase == 1)
                a.system = true;
            if (phase == 2)
                a.disabled = true;
        }
    }
    for (auto const &[id, item] : found)
        fallback.items.push_back(item);
    if (!valid) {
        fallback.result.code = 1;
        fallback.result.text = L"无法确定设备的当前用户，未执行管理操作。";
    }
    return fallback;
}
static int ParseCurrentUser(Result const &result) {
    if (!result.ok())
        return -1;
    try {
        size_t end;
        int user = std::stoi(result.text, &end);
        if (user < 0 || result.text.find_first_not_of(L" \t\r\n", end) != std::wstring::npos)
            return -1;
        return user;
    } catch (...) {
        return -1;
    }
}
int CurrentUser(Settings const &settings, std::wstring const &serial, std::atomic_bool *cancel) {
    return ParseCurrentUser(Shell(settings, serial, L"am get-current-user", 8000, cancel));
}
std::map<std::wstring, std::wstring> LoadPackageIcons(Settings const &settings,
                                                      std::wstring const &serial, int user,
                                                      std::vector<Package> const &packages,
                                                      std::atomic_bool *cancel) {
    AdbTiming timing(AdbPhase::Icons);
    std::map<std::wstring, std::wstring> out, missing;
    try {
        auto dir = fs::path(DataDir()) / L"icons" / L"devices";
        fs::create_directories(dir);
        apk::TrimCache(dir.wstring());
        for (auto const &p : packages) {
            if (missing.size() >= 24 || (cancel && *cancel))
                break;
            if (!ValidPackage(p.id))
                continue;
            auto key =
                serial + L"|" + std::to_wstring(user) + L"|" + p.id + L"|" + p.iconKey + L"|v3";
            uint64_t hash = 14695981039346656037ull;
            for (auto c : key) {
                hash ^= uint16_t(c);
                hash *= 1099511628211ull;
            }
            wchar_t name[40];
            swprintf_s(name, L"%016llx.png", hash);
            auto file = (dir / name).wstring();
            std::error_code ec;
            if (fs::is_regular_file(file, ec) && fs::file_size(file, ec) < 512 * 1024 &&
                fs::file_time_type::clock::now() - fs::last_write_time(file, ec) <
                    std::chrono::hours(24 * 7))
                out[p.id] = file;
            else
                missing[p.id] = file;
        }
        if (missing.empty() || (cancel && *cancel))
            return out;
        auto command = L"CLASSPATH='/data/local/tmp/mirrorlink-packages-v3.dex' app_process "
                       L"/system/bin MirrorLinkPackages icons " +
                       std::to_wstring(user);
        for (auto const &[id, path] : missing)
            command += L" " + ShellQuote(id);
        auto result = Shell(settings, serial, command, 30000, cancel);
        if (!result.ok() || (cancel && *cancel))
            return out;
        std::wistringstream lines(result.text);
        std::wstring line;
        bool header = false;
        while (std::getline(lines, line)) {
            if (cancel && *cancel)
                return out;
            if (!line.empty() && line.back() == L'\r')
                line.pop_back();
            if (line == L"MLICON1\t" + std::to_wstring(user)) {
                header = true;
                continue;
            }
            auto tab = line.find(L'\t');
            if (!header || tab == line.npos)
                continue;
            auto it = missing.find(line.substr(0, tab));
            if (it == missing.end())
                continue;
            auto encoded = line.substr(tab + 1);
            if (encoded == L"-" || encoded.size() > 700000)
                continue;
            DWORD size = 0;
            if (!CryptStringToBinaryW(encoded.c_str(), DWORD(encoded.size()), CRYPT_STRING_BASE64,
                                      nullptr, &size, nullptr, nullptr) ||
                size > 512 * 1024)
                continue;
            std::vector<uint8_t> data(size);
            if (!CryptStringToBinaryW(encoded.c_str(), DWORD(encoded.size()), CRYPT_STRING_BASE64,
                                      data.data(), &size, nullptr, nullptr))
                continue;
            try {
                auto image = apk::Decode(data, 96);
                auto temp = it->second + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
                if (apk::WritePng(image, temp) &&
                    MoveFileExW(temp.c_str(), it->second.c_str(), MOVEFILE_REPLACE_EXISTING))
                    out[it->first] = it->second;
                DeleteFileW(temp.c_str());
            } catch (...) {
            }
        }
    } catch (...) {
    }
    return out;
}
Result PackageAction(Settings const &settings, std::wstring const &serial, int user,
                     std::wstring const &package, std::wstring const &action,
                     std::atomic_bool *cancel) {
    Result r;
    if (!ValidPackage(package) || user < 0 ||
        (action != L"uninstall" && action != L"disable-user" && action != L"enable")) {
        r.text = L"无效的应用操作。";
        return r;
    }
    r = Shell(settings, serial,
              L"u=$(am get-current-user); if [ \"$u\" = " + ShellQuote(std::to_wstring(user)) +
                  L" ]; then pm " + action + L" --user " + std::to_wstring(user) + L" " +
                  ShellQuote(package) +
                  L"; else echo 'Current user changed. Refresh the application list.'; exit 1; fi",
              45000, cancel);
    bool accepted = action == L"uninstall"      ? r.text.find(L"Success") != r.text.npos
                    : action == L"disable-user" ? r.text.find(L"disabled-user") != r.text.npos
                                                : r.text.find(L"enabled") != r.text.npos;
    if (!accepted && r.ok())
        r.code = 1;
    return r;
}
Result InstallPackage(Settings const &settings, std::wstring const &serial, int user,
                      std::wstring const &file, std::atomic_bool *cancel,
                      TransferProgress progress) {
    auto current = Shell(settings, serial, L"am get-current-user", 8000, cancel);
    if (!current.ok())
        return current;
    if (user < 0 || ParseCurrentUser(current) != user)
        return {1, L"设备当前用户已变化或无法核对，请刷新应用列表后重试。"};
    auto remote = L"/data/local/tmp/mirrorlink-install-" + std::to_wstring(GetCurrentProcessId()) +
                  L"-" + std::to_wstring(GetTickCount64()) + L".apk";
    auto r = TransferFile(serial, file, remote, true, 0, 0, cancel, progress);
    if (r.ok()) {
        if (progress)
            progress(0, 0, L"正在安装 APK，请等待设备返回结果…");
        r = Shell(
            settings, serial,
            L"u=$(am get-current-user); if [ \"$u\" = " + ShellQuote(std::to_wstring(user)) +
                L" ]; then pm install --user " + std::to_wstring(user) + L" -r " +
                ShellQuote(remote) +
                L"; else echo 'Current user changed. Refresh the application list.'; exit 1; fi",
            900000, cancel);
        if (r.ok() && r.text.find(L"Success") == r.text.npos)
            r.code = 1;
    }
    // Only remove the private temporary APK created for this operation.
    Shell(settings, serial, L"rm -f " + ShellQuote(remote), 4000, nullptr);
    return r;
}
static Result TransferOne(std::unique_ptr<Socket> &connection, std::wstring const &serial,
                          std::wstring const &local, std::wstring const &remote, bool push,
                          uint64_t expectedSize, int64_t modified, std::atomic_bool *cancel,
                          TransferProgress const &progress, TransferPurpose purpose) {
    AdbTiming timing(AdbPhase::File);
    Result result;
    auto clean = RemotePath(remote);
    if (clean.empty() || serial.empty()) {
        result.text = L"无效的传输设备或路径。";
        return result;
    }
    try {
        if (cancel && *cancel)
            throw std::runtime_error("Cancelled");
        std::ifstream input;
        if (push) {
            expectedSize = fs::file_size(fs::path(local));
            input.open(fs::path(local), std::ios::binary);
            if (!input)
                throw std::runtime_error("Cannot open local file");
        }
        DWORD timeout = purpose == TransferPurpose::AppHelper ? 15000 : 3600000;
        if (!connection) {
            connection = std::make_unique<Socket>(timeout, cancel);
            connection->Request("host:transport:" + Utf8(serial));
            connection->Request("sync:");
        }
        auto &socket = *connection;
        socket.deadline = GetTickCount64() + timeout;
        auto request = [&](char const *id, uint32_t length) {
            char header[8];
            memcpy(header, id, 4);
            memcpy(header + 4, &length, 4);
            socket.Send(header, 8);
        };
        auto path = Utf8(clean);
        if (push)
            path += "," + std::to_string(purpose == TransferPurpose::AppHelper ? 0100644 : 0100666);
        if (path.size() > 1024)
            throw std::runtime_error("Device path is too long");
        request(push ? "SEND" : "RECV", (uint32_t)path.size());
        socket.Send(path.data(), path.size());
        uint64_t transferred = 0;
        const std::wstring phase = push ? L"正在传输文件" : L"正在下载文件";
        auto report = [&] {
            if (progress)
                progress(transferred, expectedSize, phase);
        };
        report();
        auto response = [&] {
            char header[8];
            socket.Read(header, 8);
            uint32_t length;
            memcpy(&length, header + 4, 4);
            std::string id(header, 4);
            if (id == "FAIL") {
                if (length > 65536)
                    throw std::runtime_error("Invalid ADB transfer response");
                std::string error(length, 0);
                socket.Read(error.data(), length);
                throw std::runtime_error(error);
            }
            return std::pair{id, length};
        };
        char buffer[65536];
        if (push) {
            while (input) {
                input.read(buffer, sizeof(buffer));
                auto size = (uint32_t)input.gcount();
                if (!size)
                    break;
                request("DATA", size);
                socket.Send(buffer, size);
                transferred += size;
                report();
            }
            if (input.bad() || transferred != expectedSize)
                throw std::runtime_error("Local file changed or could not be read");
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            uint32_t mtime = (uint32_t)std::time(nullptr);
            if (GetFileAttributesExW(local.c_str(), GetFileExInfoStandard, &attributes)) {
                ULARGE_INTEGER time;
                time.LowPart = attributes.ftLastWriteTime.dwLowDateTime;
                time.HighPart = attributes.ftLastWriteTime.dwHighDateTime;
                mtime = (uint32_t)(time.QuadPart / 10000000 - 11644473600ULL);
            }
            request("DONE", mtime);
            auto [id, size] = response();
            if (id != "OKAY" || size != 0)
                throw std::runtime_error("Device did not confirm file transfer");
        } else {
            std::ofstream output(fs::path(local), std::ios::binary | std::ios::trunc);
            if (!output)
                throw std::runtime_error("Cannot open destination file");
            for (;;) {
                auto [id, size] = response();
                if (id == "DONE")
                    break;
                if (id != "DATA" || size > sizeof(buffer))
                    throw std::runtime_error("Invalid ADB file data");
                socket.Read(buffer, size);
                output.write(buffer, size);
                if (!output)
                    throw std::runtime_error("Cannot write destination file");
                transferred += size;
                report();
            }
            output.flush();
            if (!output)
                throw std::runtime_error("Cannot finish destination file");
            output.close();
            if (modified > 0) {
                auto file = CreateFileW(local.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ,
                                        nullptr, OPEN_EXISTING, 0, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    ULARGE_INTEGER time;
                    time.QuadPart = (modified + 11644473600ULL) * 10000000;
                    FILETIME ft{time.LowPart, time.HighPart};
                    SetFileTime(file, nullptr, nullptr, &ft);
                    CloseHandle(file);
                }
            }
        }
        result.code = 0;
    } catch (std::exception const &e) {
        result.text = L"传输失败：" + Utf8(std::string(e.what()));
        result.cancelled = cancel && *cancel;
    }
    return result;
}
Result TransferFile(std::wstring const &serial, std::wstring const &local,
                    std::wstring const &remote, bool push, uint64_t expectedSize, int64_t modified,
                    std::atomic_bool *cancel, TransferProgress progress) {
    std::unique_ptr<Socket> connection;
    return TransferOne(connection, serial, local, remote, push, expectedSize, modified, cancel,
                       progress);
}
Result UploadFiles(std::wstring const &serial, UploadJobs const &jobs, size_t &completed,
                   std::atomic_bool *cancel, TransferProgress progress) {
    completed = 0;
    if (jobs.empty() || serial.empty())
        return {1, L"缺少推送文件或设备。"};
    uint64_t total = 0, offset = 0;
    for (auto const &[local, remote] : jobs) {
        if (cancel && *cancel)
            return {1, L"已取消", false, true};
        std::error_code ec;
        auto size = fs::file_size(local, ec);
        if (ec || RemotePath(remote).empty())
            return {1, L"无法读取推送文件或目标路径无效。"};
        total += size;
    }
    // One sync session per selection. Each SEND must be acknowledged before the next.
    std::unique_ptr<Socket> connection;
    for (auto const &[local, remote] : jobs) {
        auto label = L"正在传输文件 · " + std::to_wstring(completed + 1) + L" / " +
                     std::to_wstring(jobs.size());
        uint64_t bytes = 0;
        auto result = TransferOne(connection, serial, local, remote, true, 0, 0, cancel,
                                  [&](uint64_t done, uint64_t, std::wstring const &) {
                                      bytes = done;
                                      if (progress)
                                          progress(offset + done, total, label);
                                  });
        if (!result.ok())
            return result;
        offset += bytes;
        ++completed;
    }
    return {0, {}};
}
#pragma pack(push, 1)
struct DentV1 {
    uint32_t id, mode, size, mtime, length;
};
struct DentV2 {
    uint32_t id, error;
    uint64_t dev, ino;
    uint32_t mode, nlink, uid, gid;
    uint64_t size;
    int64_t atime, mtime, ctime;
    uint32_t length;
};
#pragma pack(pop)
static_assert(sizeof(DentV2) == 76);
Directory ListDirectory(std::wstring const &serial, std::wstring const &path,
                        std::atomic_bool *cancel) {
    AdbTiming timing(AdbPhase::Directory);
    Directory out;
    auto clean = RemotePath(path);
    if (serial.empty() || clean.empty()) {
        out.result.text = L"请输入以 / 开头的设备路径。";
        return out;
    }
    try {
        auto features = AdbFeatures(serial, 2500, cancel);
        if (cancel && *cancel)
            throw std::runtime_error("Cancelled");
        if (!features.ok() &&
            (features.timedOut ||
             features.text.find(L"ADB server unavailable") != features.text.npos ||
             features.text.find(L"timed out") != features.text.npos)) {
            out.result = features;
            out.result.text = L"无法读取目录：" + features.text;
            return out;
        }
        bool v2 = features.ok() && features.text.find(L",ls_v2,") != features.text.npos;
        Socket s(20000, cancel);
        s.Request("host:transport:" + Utf8(serial));
        s.Request("sync:");
        auto utf8 = Utf8(clean);
        if (utf8.size() > 1024)
            throw std::runtime_error("Device path is too long");
        char header[8];
        memcpy(header, v2 ? "LIS2" : "LIST", 4);
        uint32_t length = (uint32_t)utf8.size();
        memcpy(header + 4, &length, 4);
        s.Send(header, 8);
        s.Send(utf8.data(), utf8.size());
        while (true) {
            char id[4];
            s.Read(id, 4);
            if (!memcmp(id, "DONE", 4))
                break;
            if (!memcmp(id, "FAIL", 4)) {
                uint32_t n{};
                s.Read(&n, 4);
                if (n > 65536)
                    throw std::runtime_error("Invalid server response");
                std::string error(n, 0);
                s.Read(error.data(), n);
                throw std::runtime_error(error);
            }
            RemoteFile f;
            uint32_t n{};
            if (v2 && !memcmp(id, "DNT2", 4)) {
                DentV2 d{};
                s.Read((char *)&d + 4, sizeof(d) - 4);
                if (d.error)
                    throw std::runtime_error("Device refused directory access");
                f.mode = d.mode;
                f.size = d.size;
                f.modified = d.mtime;
                n = d.length;
            } else if (!v2 && !memcmp(id, "DENT", 4)) {
                DentV1 d{};
                s.Read((char *)&d + 4, sizeof(d) - 4);
                f.mode = d.mode;
                f.size = d.size;
                f.modified = d.mtime;
                f.legacySize = true;
                n = d.length;
            } else
                throw std::runtime_error("Invalid directory response");
            if (n > 65536)
                throw std::runtime_error("Invalid filename length");
            std::string name(n, 0);
            s.Read(name.data(), n);
            f.name = Utf8(name);
            if (f.name == L"." || f.name == L"..")
                continue;
            if (!ValidLeaf(f.name) || clean.size() + 1 + f.name.size() > 1024)
                throw std::runtime_error("Unsafe filename from device");
            f.directory = (f.mode & 0170000) == 0040000;
            f.link = (f.mode & 0170000) == 0120000;
            out.items.push_back(std::move(f));
            if (out.items.size() > 50000)
                throw std::runtime_error("Directory is too large. Open a smaller folder.");
        }
        std::stable_sort(out.items.begin(), out.items.end(), [](auto const &a, auto const &b) {
            return a.directory != b.directory ? a.directory : a.name < b.name;
        });
        out.result.code = 0;
    } catch (std::exception const &e) {
        if (!cancel || !*cancel)
            ForgetAdbFeatures(serial);
        out.items.clear();
        out.result.text = L"无法读取目录：" + Utf8(std::string(e.what()));
        out.result.cancelled = cancel && *cancel;
    }
    return out;
}
Result OpenTerminal(Settings const &settings, Device const &device) {
    Result r;
    auto adb = Tool(settings, L"adb.exe");
    if (adb.empty()) {
        r.text = L"找不到 adb.exe。";
        return r;
    }
    std::map<std::wstring, std::wstring> env;
    auto block = GetEnvironmentStringsW();
    for (auto p = block; *p; p += wcslen(p) + 1) {
        std::wstring entry = p;
        auto pos = entry.find(L'=', entry[0] == L'=' ? 1 : 0);
        if (pos != entry.npos) {
            auto key = entry.substr(0, pos);
            std::transform(key.begin(), key.end(), key.begin(), towupper);
            env[key] = entry.substr(pos + 1);
        }
    }
    FreeEnvironmentStringsW(block);
    env[L"ANDROID_SERIAL"] = device.id;
    env[L"PATH"] = fs::path(adb).parent_path().wstring() + L";" + env[L"PATH"];
    std::wstring child;
    for (auto const &[k, v] : env) {
        child += k + L"=" + v;
        child.push_back(0);
    }
    child.push_back(0);
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    auto exe = fs::path(system) / L"WindowsPowerShell/v1.0/powershell.exe";
    std::wstring command =
        Quote(exe.wstring()) +
        L" -NoLogo -NoExit -Command \"Write-Host ('ADB device: ' + $env:ANDROID_SERIAL); "
        L"Write-Host 'adb shell | adb logcat | adb help'\"";
    std::wstring title = L"ADB · " + device.name;
    STARTUPINFOW si{sizeof(si)};
    si.lpTitle = title.data();
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT, child.data(),
                        fs::path(adb).parent_path().c_str(), &si, &pi)) {
        r.text = L"无法打开系统终端：" + std::to_wstring(GetLastError());
        return r;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    r.code = 0;
    return r;
}
} // namespace core
