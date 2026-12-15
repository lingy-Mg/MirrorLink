#pragma once
#include "ApkWindow.g.h"
#include "Apk.h"
namespace winrt::MirrorLink::implementation {
struct ApkWindow : ApkWindowT<ApkWindow> {
    ApkWindow();
    explicit ApkWindow(std::wstring const &file);
    fire_and_forget Prepare();
    fire_and_forget RefreshDevices(bool initial = false);
    fire_and_forget ReadUsers();
    void UpdateTarget(size_t index);
    fire_and_forget Install();
    fire_and_forget SetDefault();
    void Selection();
    fire_and_forget RememberTarget(std::wstring);
    void ShowError(std::wstring const &);
    std::wstring file;
    apk::Info info;
    core::Settings settings;
    std::vector<core::Device> devices;
    std::vector<int> users;
    std::vector<Microsoft::UI::Xaml::Controls::TextBlock> userLabels;
    std::vector<size_t> pendingUsers;
    std::wstring preferred;
    std::shared_ptr<std::atomic_bool> lookupCancel = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_bool> token = std::make_shared<std::atomic_bool>(false);
    bool closed = false, busy = false, refreshing = false, autoSelecting = false,
         closeRequested = false;
    bool savingTarget = false, saveTargetAgain = false;
    std::wstring targetToSave;
    uint64_t fileSize = 0;
    std::filesystem::file_time_type fileTime{};
    HWND hwnd{};
    struct ProgressState {
        std::mutex mutex;
        uint64_t done = 0, total = 0;
        std::wstring phase;
        bool dirty = false;
    };
    std::shared_ptr<ProgressState> progress = std::make_shared<ProgressState>();
    Microsoft::UI::Dispatching::DispatcherQueueTimer progressTimer{nullptr};
};
} // namespace winrt::MirrorLink::implementation
namespace winrt::MirrorLink::factory_implementation {
struct ApkWindow : ApkWindowT<ApkWindow, implementation::ApkWindow> {};
} // namespace winrt::MirrorLink::factory_implementation
