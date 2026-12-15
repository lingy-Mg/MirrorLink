#pragma once
#include "Core.h"
#include <map>
namespace core {
struct Package {
    std::wstring id, label, version;
    bool system = false, disabled = false;
    std::wstring iconKey;
    bool operator==(Package const &) const = default;
};
struct Packages {
    Result result;
    int user = 0;
    std::vector<Package> items;
};
struct RemoteFile {
    std::wstring name;
    uint64_t size = 0;
    int64_t modified = 0;
    uint32_t mode = 0;
    bool directory = false, link = false, legacySize = false;
    bool operator==(RemoteFile const &) const = default;
};
struct Directory {
    Result result;
    std::vector<RemoteFile> items;
};
using TransferProgress = std::function<void(uint64_t, uint64_t, std::wstring const &)>;
Result TransferFile(std::wstring const &serial, std::wstring const &local,
                    std::wstring const &remote, bool push, uint64_t expectedSize, int64_t modified,
                    std::atomic_bool *, TransferProgress = {});
using UploadJobs = std::vector<std::pair<std::wstring, std::wstring>>;
Result UploadFiles(std::wstring const &serial, UploadJobs const &, size_t &completed,
                   std::atomic_bool *, TransferProgress = {});
std::wstring ShellQuote(std::wstring const &);
bool ValidPackage(std::wstring const &);
std::wstring RemotePath(std::wstring const &);
std::wstring JoinRemote(std::wstring const &, std::wstring const &);
std::wstring HumanSize(uint64_t);
Result HostQuery(std::string const &, DWORD timeout = 2500, std::atomic_bool *cancel = nullptr);
Result AdbFeatures(std::wstring const &serial, DWORD timeout, std::atomic_bool *cancel);
void ForgetAdbFeatures(std::wstring const &serial);
void ForgetDevice(std::wstring const &serial);
enum class HostOperation { Devices, Mdns, Connect, Disconnect };
Result AdbHost(Settings const &, HostOperation, std::wstring const &target, DWORD timeout,
               std::atomic_bool *cancel = nullptr);
Result Shell(Settings const &, std::wstring const &serial, std::wstring const &command,
             DWORD timeout, std::atomic_bool *cancel = nullptr);
Packages ParsePackages(std::wstring const &);
Packages LoadPackages(Settings const &, std::wstring const &, std::atomic_bool *);
int CurrentUser(Settings const &, std::wstring const &, std::atomic_bool *);
inline constexpr int PendingUser = -2;
int PickInstallDevice(std::vector<Device> const &, std::vector<int> const &,
                      std::wstring const &previous);
std::wstring LoadApkTarget(std::wstring const &path = L"");
bool SaveApkTarget(std::wstring const &id, std::wstring const &path = L"");
std::map<std::wstring, std::wstring> LoadPackageIcons(Settings const &, std::wstring const &,
                                                      int user, std::vector<Package> const &,
                                                      std::atomic_bool *);
Result PackageAction(Settings const &, std::wstring const &, int user, std::wstring const &package,
                     std::wstring const &action, std::atomic_bool *);
Result InstallPackage(Settings const &, std::wstring const &, int user, std::wstring const &file,
                      std::atomic_bool *, TransferProgress = {});
Directory ListDirectory(std::wstring const &, std::wstring const &, std::atomic_bool *);
Result OpenTerminal(Settings const &, Device const &);
} // namespace core
