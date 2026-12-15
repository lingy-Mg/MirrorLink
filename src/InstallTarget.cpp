#include "Management.h"
#include <filesystem>
#include <fstream>

namespace core {
int PickInstallDevice(std::vector<Device> const &devices, std::vector<int> const &users,
                      std::wstring const &previous) {
    int first = -1;
    bool waiting = false;
    for (size_t i = 0; i < devices.size() && i < users.size(); ++i) {
        if (devices[i].state != L"device")
            continue;
        if (users[i] == PendingUser && (first < 0 || devices[i].id == previous))
            waiting = true;
        if (users[i] < 0)
            continue;
        if (first < 0)
            first = int(i);
        if (devices[i].id == previous)
            return int(i);
    }
    // Faster replies must not change the preferred or first eligible device.
    return waiting ? -1 : first;
}
static bool ValidTarget(std::wstring const &id) {
    return !id.empty() && id.size() <= 1024 && id.find_first_of(L"\r\n\t") == std::wstring::npos &&
           id.find(L'\0') == std::wstring::npos;
}
std::wstring LoadApkTarget(std::wstring const &path) {
    try {
        auto file = path.empty() ? DataDir() + L"\\apk-target.dat" : path;
        if (std::filesystem::file_size(file) > 4096)
            return {};
        std::ifstream input(std::filesystem::path(file), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), {});
        auto id = Utf8(bytes);
        return ValidTarget(id) ? id : L"";
    } catch (...) {
        return {};
    }
}
bool SaveApkTarget(std::wstring const &id, std::wstring const &path) {
    if (!ValidTarget(id))
        return false;
    auto file = path.empty() ? DataDir() + L"\\apk-target.dat" : path;
    auto temp = file + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                std::to_wstring(GetCurrentThreadId()) + L".tmp";
    try {
        std::ofstream output(std::filesystem::path(temp), std::ios::binary | std::ios::trunc);
        auto bytes = Utf8(id);
        output.write(bytes.data(), bytes.size());
        output.flush();
        if (!output) {
            output.close();
            DeleteFileW(temp.c_str());
            return false;
        }
        output.close();
        if (MoveFileExW(temp.c_str(), file.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
    } catch (...) {
    }
    DeleteFileW(temp.c_str());
    return false;
}
} // namespace core
