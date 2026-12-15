#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>
namespace core {
enum class Transport { Unknown, Usb, Ip, WirelessDebug, Emulator };
struct Device {
    std::wstring id, name, state, endpoint;
    Transport transport = Transport::Unknown;
    bool pairing = false;
    std::wstring model, category, modelNote;
    std::wstring serial, alias;
    bool remembered = false;
    bool identityChecked = false;
    std::wstring transportId;
};
struct RememberedDevice {
    Device info;
    std::vector<std::wstring> links;
};
struct DeviceHistory {
    std::vector<RememberedDevice> items;
    void Apply(Device &) const;
    bool Contains(Device const &) const;
    bool Remember(Device const &);
    void Rename(Device const &, std::wstring const &);
};
DeviceHistory LoadDeviceHistory(std::wstring const &file = L"");
bool SaveDeviceHistory(DeviceHistory const &, std::wstring const &file = L"");
struct Result {
    DWORD code = 1;
    std::wstring text;
    bool timedOut = false;
    bool cancelled = false;
    bool ok() const { return code == 0 && !timedOut && !cancelled; }
};
struct Settings {
    std::wstring toolDir;
    int theme = 0, quality = 1;
    bool autoSearch = true, autoReconnect = false;
    std::vector<std::wstring> recent;
};
struct MainWindowSize {
    int width = 760, height = 590;
    bool operator==(MainWindowSize const &) const = default;
};
struct Network {
    std::wstring name, cidr;
    uint32_t address = 0, mask = 0;
    unsigned preference = 0;
    uint32_t interfaceIndex = 0, lanMask = 0, scanBase = 0;
};
struct WirelessResult {
    Result result;
    std::wstring endpoint;
    std::vector<Device> devices;
    bool enabled = false;
};
using AdbCommand = std::function<Result(std::vector<std::wstring> const &, DWORD)>;
std::vector<std::wstring> WifiEndpoints(std::wstring const &addresses,
                                        std::wstring const &wifiInterface,
                                        std::vector<Network> const &networks);
WirelessResult EnableWireless(Settings const &, Device const &, std::vector<Network> const &,
                              std::atomic_bool &, AdbCommand command = {});
struct Session {
    HANDLE process{};
    DWORD pid{};
    std::wstring log, adb;
    ~Session();
    bool running() const;
};
std::wstring ExeDir();
std::wstring DataDir();
std::wstring Utf8(std::string const &);
std::string Utf8(std::wstring const &);
std::wstring Quote(std::wstring const &);
std::wstring NormalizeEndpoint(std::wstring);
wchar_t const *TransportLabel(Transport);
std::vector<Device> ParseDevices(std::wstring const &);
std::vector<Device> ParseMdns(std::wstring const &);
std::wstring Tool(Settings const &, std::wstring const &);
Result Run(std::wstring const &, std::vector<std::wstring> const &, DWORD timeout = 8000,
           std::atomic_bool *cancel = nullptr, std::function<void(std::wstring)> progress = {});
void Identify(Device &);
bool IsExcludedAdapter(std::wstring const &);
bool AllowedEndpoint(std::wstring const &, std::vector<Network> const &);
Result DeviceSnapshot(Settings const &, std::atomic_bool *cancel = nullptr, DWORD timeout = 2500);
Settings LoadSettings();
void SaveSettings(Settings const &);
MainWindowSize LoadMainWindowSize();
void SaveMainWindowSize(MainWindowSize const &);
std::wstring Alias(std::wstring const &id);
void SaveAlias(std::wstring const &, std::wstring const &);
std::vector<Network> Networks();
bool IsAdb(std::wstring const &ip, unsigned port = 5555, uint32_t source = 0,
           uint32_t interfaceIndex = 0);
void Scan(Network const &, std::atomic_bool &, std::function<void(Device)> const &,
          std::function<void(int, int)> const &, std::vector<Device> const &existing = {});
std::shared_ptr<Session> Launch(Settings const &, std::wstring const &id, std::wstring const &name,
                                std::wstring &error);
void Focus(DWORD pid);
std::wstring ReadLog(std::wstring const &);
} // namespace core
