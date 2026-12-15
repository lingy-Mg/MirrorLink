#include "Association.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace integration {
static std::wstring const classes = L"Software\\Classes\\";
static std::wstring const prog = L"MirrorLink.Apk";
static void Set(std::wstring const &path, wchar_t const *name, std::wstring const &value) {
    HKEY key{};
    auto result = RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE,
                                  nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS)
        throw std::runtime_error("Registry create failed");
    result = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<BYTE const *>(value.c_str()),
                            DWORD((value.size() + 1) * 2));
    RegCloseKey(key);
    if (result != ERROR_SUCCESS)
        throw std::runtime_error("Registry write failed");
}
static std::wstring Get(std::wstring const &path, wchar_t const *name = nullptr) {
    wchar_t value[32768];
    DWORD n = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &n) !=
        ERROR_SUCCESS)
        return {};
    return value;
}
std::wstring ApkArgument(std::vector<std::wstring> const &args) {
    size_t i = 0;
    if (!args.empty() && args[0] == L"--install-apk")
        i = 1;
    if (args.size() != i + 1 || args[i].empty() || args[i][0] == L'-')
        return {};
    auto ext = std::filesystem::path(args[i]).extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), towlower);
    if (ext != L".apk")
        return {};
    return std::filesystem::absolute(args[i]).wstring();
}
bool RegisterApk(std::wstring const &directory, std::wstring &error) {
    try {
        auto exe = (std::filesystem::path(directory) / L"MirrorLink.exe").wstring();
        auto dll = (std::filesystem::path(directory) / L"MirrorLink.ApkIcons.dll").wstring();
        if (!std::filesystem::is_regular_file(exe) || !std::filesystem::is_regular_file(dll))
            throw std::runtime_error("Files missing");
        Set(classes + prog, nullptr, L"Android 安装包");
        Set(classes + prog, L"FriendlyTypeName", L"Android 安装包");
        Set(classes + prog + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0");
        Set(classes + prog + L"\\shell\\open", nullptr, L"使用镜连安装");
        Set(classes + prog + L"\\shell\\open\\command", nullptr,
            L"\"" + exe + L"\" --install-apk \"%1\"");
        Set(classes + L"CLSID\\" + IconClass, nullptr, L"MirrorLink APK icons");
        Set(classes + L"CLSID\\" + IconClass + L"\\InprocServer32", nullptr, dll);
        Set(classes + L"CLSID\\" + IconClass + L"\\InprocServer32", L"ThreadingModel",
            L"Apartment");
        Set(classes + prog + L"\\shellex\\IconHandler", nullptr, IconClass);
        Set(classes + prog + L"\\shellex\\{e357fccd-a995-4576-b01f-234630154e96}", nullptr,
            IconClass);
        Set(classes + L".apk\\OpenWithProgids", prog.c_str(), L"");
        // The user requested this association. Windows may retain an existing UserChoice;
        // selecting MirrorLink in Windows Default Apps remains the supported final step.
        if (Get(classes + L".apk") != prog) {
            Set(L"Software\\MirrorLink\\ApkAssociation", L"PreviousProgId", Get(classes + L".apk"));
        }
        Set(classes + L".apk", nullptr, prog);
        Set(L"Software\\MirrorLink\\Capabilities", L"ApplicationName", L"镜连");
        Set(L"Software\\MirrorLink\\Capabilities", L"ApplicationDescription",
            L"查看 APK 图标并安装到已连接的 ADB 设备");
        Set(L"Software\\MirrorLink\\Capabilities\\FileAssociations", L".apk", prog);
        Set(L"Software\\RegisteredApplications", L"MirrorLink",
            L"Software\\MirrorLink\\Capabilities");
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return true;
    } catch (...) {
        error = L"无法注册 APK 关联，请确认发布目录完整且当前用户可以写入注册表。";
        return false;
    }
}
bool UnregisterApk(std::wstring const &directory, std::wstring &error) {
    auto expected = (std::filesystem::path(directory) / L"MirrorLink.exe").wstring();
    auto command = Get(classes + prog + L"\\shell\\open\\command");
    if (command != L"\"" + expected + L"\" --install-apk \"%1\"") {
        error = L"关联指向其他目录，未移除。请从当前绑定的镜连目录操作。";
        return false;
    }
    if (Get(classes + L".apk") == prog) {
        auto previous = Get(L"Software\\MirrorLink\\ApkAssociation", L"PreviousProgId");
        if (!previous.empty())
            Set(classes + L".apk", nullptr, previous);
        else
            RegDeleteKeyValueW(HKEY_CURRENT_USER, (classes + L".apk").c_str(), nullptr);
    }
    RegDeleteKeyValueW(HKEY_CURRENT_USER, (classes + L".apk\\OpenWithProgids").c_str(),
                       prog.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (classes + prog).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (classes + L"CLSID\\" + IconClass).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MirrorLink\\Capabilities");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MirrorLink\\ApkAssociation");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"MirrorLink");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}
bool OpenDefaults() {
    return reinterpret_cast<INT_PTR>(ShellExecuteW(
               nullptr, L"open", L"ms-settings:defaultapps?registeredAppUser=MirrorLink", nullptr,
               nullptr, SW_SHOWNORMAL)) > 32;
}
} // namespace integration
