#pragma once
#include "MainWindow.g.h"
namespace winrt::MirrorLink::implementation {
class MirrorToolbar;
struct MainWindow : MainWindowT<MainWindow> {
    MainWindow();
    void Attach(Microsoft::UI::Xaml::Window const &, core::Settings, core::MainWindowSize);
    Microsoft::UI::Xaml::Window host{nullptr};
    fire_and_forget SaveSizeAndClose(core::MainWindowSize size);
    fire_and_forget Refresh(bool discover = false);
    void UpdateDevices(std::vector<core::Device> next);
    void ResolveIdentities();
    void PauseBackground();
    fire_and_forget ResolveIdentity(core::Device device);
    fire_and_forget Discover();
    fire_and_forget ReconnectRecent();
    fire_and_forget ConnectDevice(std::wstring endpoint);
    fire_and_forget ConnectionDialog(bool pair = false, std::wstring endpoint = L"");
    fire_and_forget ShowAnnouncement();
    void SetupSettings();
    void ResetSettingsDraft();
    void ShowSettings();
    void HideSettings();
    fire_and_forget LeaveSettings();
    fire_and_forget ApplySettings(bool leave = false);
    fire_and_forget Rename(core::Device device);
    fire_and_forget AutoScan();
    fire_and_forget Mirror(core::Device device);
    fire_and_forget Disconnect(core::Device device);
    fire_and_forget Wireless(core::Device device);
    fire_and_forget ShowDetails(std::wstring title, std::wstring message);
    fire_and_forget ShowLog(std::wstring path);
    void Render();
    void Message(std::wstring const &,
                 Microsoft::UI::Xaml::Controls::InfoBarSeverity severity =
                     Microsoft::UI::Xaml::Controls::InfoBarSeverity::Informational);
    void SetBusy(bool, std::wstring const &);
    void UpdateSearchIndicator();
    void Remember(std::wstring const &);
    fire_and_forget Persist(bool saveSettings = true);
    std::wstring DeviceName(core::Device const &);
    Microsoft::UI::Xaml::UIElement Card(core::Device const &);
    void FillDeviceMenu(Microsoft::UI::Xaml::Controls::MenuFlyout const &, core::Device const &);
    void ApplyTheme();
    void SetupManager();
    void OpenManager(core::Device const &);
    void UpdatePathBar(bool restoreFocus = false);
    void OpenSelectedDirectory();
    void ResizeWorkspace();
    void ManagerBusy(bool, std::wstring const &, bool reading = false);
    void CancelRead();
    core::TransferProgress StartJobProgress(std::wstring const &);
    void FilterApps(bool replace = false);
    void QueueIcons();
    void StopIcons();
    void UpdateManagerButtons();
    struct AppRequest;
    fire_and_forget LoadApps(bool force = false, std::shared_ptr<AppRequest> pending = {});
    fire_and_forget LoadIcons();
    fire_and_forget AssociateApk(bool remove = false);
    std::shared_ptr<std::atomic_bool> iconCancel = std::make_shared<std::atomic_bool>(false);
    Microsoft::UI::Dispatching::DispatcherQueueTimer iconTimer{nullptr};
    bool iconsRunning = false;
    fire_and_forget LoadFiles(std::wstring path, bool force = false);
    fire_and_forget ChangeApp(std::wstring action);
    fire_and_forget InstallApk();
    fire_and_forget Transfer(bool push);
    fire_and_forget Terminal(core::Device);
    Windows::Foundation::IAsyncOperation<bool> Confirm(std::wstring title, std::wstring message);
    core::Device managed;
    struct AppSnapshot {
        core::Packages data;
        std::vector<std::wstring> search;
        std::vector<MirrorLink::ManagerItem> rows;
        std::set<size_t> triedIcons;
        MirrorLink::ManagerItem const &Row(size_t index);
    };
    std::shared_ptr<AppSnapshot> apps = std::make_shared<AppSnapshot>();
    using DirectorySnapshot = std::shared_ptr<core::Directory const>;
    DirectorySnapshot directory = std::make_shared<core::Directory>();
    uint64_t directoryLoaded = 0;
    std::vector<size_t> visiblePackages;
    std::wstring currentPath = L"/sdcard";
    bool editingFilePath = false;
    bool wideAppDetails = false;
    bool managerBusy = false, managerReading = false, managerVisible = false, managerOnline = false;
    bool bindingRows = false;
    std::shared_ptr<std::atomic_bool> jobCancel = std::make_shared<std::atomic_bool>(false);
    std::map<std::wstring, std::pair<uint64_t, std::shared_ptr<AppSnapshot>>> appCache;
    std::map<std::pair<std::wstring, std::wstring>, std::pair<uint64_t, DirectorySnapshot>>
        directoryCache;
    Microsoft::UI::Dispatching::DispatcherQueueTimer filterTimer{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer progressTimer{nullptr};
    struct ProgressState {
        std::mutex mutex;
        uint64_t done = 0, total = 0;
        std::wstring phase;
        bool dirty = false;
    };
    std::shared_ptr<ProgressState> progressState = std::make_shared<ProgressState>();
    uint64_t lastScan = 0;
    uint32_t scanRound = 0;
    core::Settings settings;
    std::vector<core::Device> devices, discovered, scanned;
    std::map<std::wstring, std::shared_ptr<core::Session>> sessions;
    std::map<std::wstring, std::shared_ptr<MirrorToolbar>> toolbars;
    struct Row {
        Microsoft::UI::Xaml::FrameworkElement element{nullptr};
        std::shared_ptr<core::Device> data;
        std::wstring presentation;
    };
    std::map<std::wstring, Row> rows;
    core::DeviceHistory history;
    std::set<std::wstring> checkingIdentity;
    std::shared_ptr<std::atomic_bool> backgroundStop = std::make_shared<std::atomic_bool>(false);
    bool historyLoaded = false;
    Microsoft::UI::Dispatching::DispatcherQueueTimer timer{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer heartbeat{nullptr};
    uint64_t heartbeatLast = 0, heartbeatSamples = 0, heartbeatMax = 0, heartbeatOver50 = 0;
    std::shared_ptr<std::atomic_bool> cancel = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_bool> wirelessCancel = std::make_shared<std::atomic_bool>(false);
    bool closed = false, refreshing = false, working = false, scanning = false, dialogOpen = false,
         firstRefresh = true;
    bool persisting = false, persistAgain = false, persistSettings = false;
    bool discovering = false;
    bool reconnecting = false;
    std::vector<std::wstring> pendingReconnect;
    bool savingWindowSize = false;
    bool settingsSaving = false, settingsAssociating = false;
    event_token windowSizeClosing;
    int ticks = 0;
    std::wstring signature, lastError;
    HWND hwnd{};
};
} // namespace winrt::MirrorLink::implementation
namespace winrt::MirrorLink::factory_implementation {
struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
} // namespace winrt::MirrorLink::factory_implementation
