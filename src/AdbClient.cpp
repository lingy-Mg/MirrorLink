#include "AdbSocket.h"
#include "AdbDiagnostics.h"
#include "Management.h"
#include <array>
#include <mutex>

namespace core {
namespace {
struct Features {
    ULONGLONG expires;
    std::wstring tokens;
};
std::mutex featureMutex;
std::map<std::wstring, Features> featureCache;
uint64_t featureGeneration = 0;

Result Failure(std::exception const &error, ULONGLONG deadline, std::atomic_bool *cancel) {
    Result result;
    result.cancelled = cancel && *cancel;
    result.timedOut = !result.cancelled && GetTickCount64() >= deadline;
    result.text = result.cancelled  ? L"已取消"
                  : result.timedOut ? L"ADB 操作超时"
                                    : Utf8(std::string(error.what()));
    return result;
}

DWORD Remaining(ULONGLONG deadline, std::atomic_bool *cancel) {
    auto now = GetTickCount64();
    if (cancel && *cancel)
        throw std::runtime_error("Cancelled");
    if (now >= deadline)
        throw std::runtime_error("ADB operation timed out");
    return static_cast<DWORD>(deadline - now);
}

Result Query(std::string const &service, DWORD timeout, std::atomic_bool *cancel, bool &sent) {
    auto deadline = GetTickCount64() + timeout;
    try {
        Socket socket(Remaining(deadline, cancel), cancel);
        sent = true;
        socket.Request(service);
        return {0, Utf8(socket.Frame())};
    } catch (std::exception const &error) {
        return Failure(error, deadline, cancel);
    }
}

Result ReadShell(Socket &socket) {
    // Shell v2 uses a stream id, a 32-bit little-endian length and a byte payload.
    // Keep split UTF-8 sequences intact and preserve the CLI's combined output limit.
    constexpr size_t MaxOutput = 4 * 1024 * 1024;
    std::string output;
    for (;;) {
        unsigned char id;
        uint32_t length;
        socket.Read(&id, 1);
        socket.Read(&length, sizeof(length));
        if (id == 3 && length == 1) {
            unsigned char status;
            socket.Read(&status, 1);
            return {status, Utf8(output)};
        }
        if ((id != 1 && id != 2) || !length)
            throw std::runtime_error("Invalid ADB shell reply");
        if (length > MaxOutput - output.size())
            return {1, L"输出超过大小限制，请缩小查询范围。"};
        auto offset = output.size();
        output.resize(offset + length);
        socket.Read(output.data() + offset, length);
    }
}
} // namespace

Result HostQuery(std::string const &service, DWORD timeout, std::atomic_bool *cancel) {
    bool sent = false;
    return Query(service, timeout, cancel, sent);
}

// Cache protocol capabilities only. Identity, current user and online status
// always come from the device. Never hold the cache lock while querying ADB.
Result AdbFeatures(std::wstring const &serial, DWORD timeout, std::atomic_bool *cancel) {
    if (cancel && *cancel)
        return {1, L"已取消", false, true};
    uint64_t generation;
    {
        std::lock_guard lock(featureMutex);
        auto it = featureCache.find(serial);
        if (it != featureCache.end() && it->second.expires > GetTickCount64())
            return {0, it->second.tokens};
        generation = featureGeneration;
    }
    auto result = HostQuery("host-serial:" + Utf8(serial) + ":features", timeout, cancel);
    if (result.ok() && !result.text.empty()) {
        result.text = L"," + result.text + L",";
        std::lock_guard lock(featureMutex);
        if (generation == featureGeneration) {
            if (featureCache.size() >= 32 && !featureCache.contains(serial))
                featureCache.erase(featureCache.begin());
            featureCache[serial] = {GetTickCount64() + 15000, result.text};
        }
    }
    return result;
}

void ForgetAdbFeatures(std::wstring const &serial) {
    std::lock_guard lock(featureMutex);
    ++featureGeneration;
    featureCache.erase(serial);
}

Result AdbHost(Settings const &settings, HostOperation operation, std::wstring const &target,
               DWORD timeout, std::atomic_bool *cancel) {
    AdbTiming timing(AdbPhase::Host);
    std::string service;
    std::vector<std::wstring> args;
    switch (operation) {
    case HostOperation::Devices:
        service = "host:devices-l";
        args = {L"devices", L"-l"};
        break;
    case HostOperation::Mdns:
        service = "host:mdns:services";
        args = {L"mdns", L"services"};
        break;
    case HostOperation::Connect:
    case HostOperation::Disconnect: {
        if (target.empty() || target.find(L'\0') != target.npos)
            return {1, L"缺少目标设备。"};
        bool connect = operation == HostOperation::Connect;
        service = (connect ? "host:connect:" : "host:disconnect:") + Utf8(target);
        args = {connect ? L"connect" : L"disconnect", target};
        break;
    }
    }
    bool sent = false;
    auto result = Query(service, timeout, cancel, sent);
    if (result.ok() || result.cancelled || result.timedOut)
        return result;
    if (sent && (operation == HostOperation::Connect || operation == HostOperation::Disconnect))
        return result;
    // The bundled CLI starts an absent server and handles custom server endpoints.
    return Run(Tool(settings, L"adb.exe"), args, timeout, cancel);
}

Result DeviceSnapshot(Settings const &settings, std::atomic_bool *cancel, DWORD timeout) {
    return AdbHost(settings, HostOperation::Devices, {}, timeout, cancel);
}

Result Shell(Settings const &settings, std::wstring const &serial, std::wstring const &command,
             DWORD timeout, std::atomic_bool *cancel) {
    AdbTiming timing(AdbPhase::Shell);
    if (serial.empty() || serial.find(L'\0') != serial.npos || command.empty() ||
        command.find(L'\0') != command.npos)
        return {1, L"无效的设备或命令。"};
    auto deadline = GetTickCount64() + timeout;
    bool submitted = false;
    try {
        auto target = Utf8(serial);
        auto features =
            AdbFeatures(serial, std::min<DWORD>(1000, Remaining(deadline, cancel)), cancel);
        if (features.ok() && features.text.find(L",shell_v2,") != std::wstring::npos) {
            Socket socket(Remaining(deadline, cancel), cancel);
            socket.Request("host:transport:" + target);
            // From this point even a lost OKAY may mean the operation ran on the device.
            submitted = true;
            socket.Request("shell,v2,raw:" + Utf8(command));
            constexpr std::array<char, 5> closeStdin{4, 0, 0, 0, 0};
            socket.Send(closeStdin.data(), closeStdin.size());
            return ReadShell(socket);
        }
    } catch (std::exception const &error) {
        if (!cancel || !*cancel)
            ForgetAdbFeatures(serial);
        if (submitted)
            return Failure(error, deadline, cancel);
    }
    try {
        auto remaining = Remaining(deadline, cancel);
        return Run(Tool(settings, L"adb.exe"), {L"-s", serial, L"shell", L"-T", command}, remaining,
                   cancel);
    } catch (std::exception const &error) {
        return Failure(error, deadline, cancel);
    }
}
} // namespace core
