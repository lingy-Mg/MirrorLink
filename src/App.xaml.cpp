#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "ApkWindow.xaml.h"
#include "Association.h"
#include <shellapi.h>
namespace winrt::MirrorLink::implementation {
namespace {
struct Preferences {
    core::Settings settings;
    core::MainWindowSize size;
};
Windows::Foundation::IAsyncAction ReadPreferences(std::shared_ptr<Preferences> preferences) {
    co_await resume_background();
    preferences->settings = core::LoadSettings();
    preferences->size = core::LoadMainWindowSize();
}
} // namespace
App::App() { InitializeComponent(); }
void App::OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const &) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (argv) {
        for (int i = 1; i < argc; ++i)
            args.emplace_back(argv[i]);
        LocalFree(argv);
    }
    auto file = integration::ApkArgument(args);
    // File activations deliberately bypass the device window's single-instance mutex.
    if (!file.empty()) {
        window = winrt::make<ApkWindow>(file);
        window.Activate();
        return;
    }
    instance = CreateMutexW(nullptr, FALSE, L"Local\\MirrorLink.WinUI3.1");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (auto h = FindWindowW(nullptr, L"镜连 · scrcpy")) {
            ShowWindow(h, SW_RESTORE);
            SetForegroundWindow(h);
        }
        Exit();
        return;
    }
    OpenMainWindow();
}
fire_and_forget App::OpenMainWindow() {
    auto lifetime = get_strong();
    auto preferences = std::make_shared<Preferences>();
    auto loading = ReadPreferences(preferences);
    // A FrameworkElement owns the XAML namescope used by x:Load / FindName.
    window = Microsoft::UI::Xaml::Window();
    auto content = winrt::make_self<MainWindow>();
    window.Content(*content);
    co_await loading;
    content->Attach(window, std::move(preferences->settings), preferences->size);
    window.Activate();
}
} // namespace winrt::MirrorLink::implementation
