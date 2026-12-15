#include "pch.h"
#include "MainWindow.xaml.h"
#include "ManagerItem.h"
#include "ManagerItem.g.cpp"
#include "AdbDiagnostics.h"
#include <Shobjidl.h>

namespace winrt::MirrorLink::implementation {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Storage;
using namespace winrt::Windows::Storage::Pickers;
static std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), towlower);
    return s;
}
static std::wstring SafeName(std::wstring s) {
    for (auto &c : s)
        if (c < 32 || std::wstring(L"<>:\"/\\|?*").find(c) != std::wstring::npos)
            c = L'_';
    while (!s.empty() && (s.back() == L'.' || s.back() == L' '))
        s.pop_back();
    if (s.empty())
        s = L"download";
    return s;
}
static std::wstring TimeLabel(int64_t seconds) {
    if (seconds <= 0)
        return L"修改时间未知";
    FILETIME ft;
    ULARGE_INTEGER value;
    value.QuadPart = (seconds + 11644473600LL) * 10000000;
    ft.dwLowDateTime = value.LowPart;
    ft.dwHighDateTime = value.HighPart;
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        return L"";
    wchar_t text[40];
    swprintf_s(text, L"%04d-%02d-%02d %02d:%02d", local.wYear, local.wMonth, local.wDay,
               local.wHour, local.wMinute);
    return text;
}
void MainWindow::SetupManager() {
    iconTimer = DispatcherQueue().CreateTimer();
    iconTimer.Interval(std::chrono::milliseconds(55));
    iconTimer.IsRepeating(false);
    iconTimer.Tick([this](auto &&, auto &&) { LoadIcons(); });
    AppList().ContainerContentChanging([this](auto &&, auto const &args) {
        if (!args.InRecycleQueue())
            QueueIcons();
    });
    progressTimer = DispatcherQueue().CreateTimer();
    progressTimer.Interval(std::chrono::milliseconds(100));
    progressTimer.Tick([this](auto &&, auto &&) {
        uint64_t done, total;
        std::wstring phase;
        {
            std::lock_guard lock(progressState->mutex);
            if (!progressState->dirty)
                return;
            done = progressState->done;
            total = progressState->total;
            phase = progressState->phase;
            progressState->dirty = false;
        }
        JobProgress().IsIndeterminate(total == 0);
        if (total) {
            auto percent = std::min(99.0, 100.0 * (double)done / total);
            JobProgress().Value(percent);
            phase += L" · " + core::HumanSize(done) + L" / " + core::HumanSize(total) + L" · " +
                     std::to_wstring((int)percent) + L"%";
        }
        JobProgressText().Text(phase);
    });
    BackButton().Click([this](auto &&, auto &&) {
        CancelRead();
        if (managerBusy)
            return;
        managerVisible = false;
        filterTimer.Stop();
        StopIcons();
        ManagerPane().Visibility(Visibility::Collapsed);
        DevicePane().Visibility(Visibility::Visible);
        DeviceFooter().Visibility(Visibility::Visible);
    });
    ManagerTabs().SelectionChanged([this](auto &&, auto &&) {
        CancelRead();
        StopIcons();
        filterTimer.Stop();
        bool files = ManagerTabs().SelectedIndex() == 1;
        AppsPane().Visibility(files ? Visibility::Collapsed : Visibility::Visible);
        FilesPane().Visibility(files ? Visibility::Visible : Visibility::Collapsed);
        if (managerVisible && !managerBusy) {
            ManagerCount().Text(L"");
            if (files)
                LoadFiles(currentPath);
            else
                LoadApps();
        }
    });
    AppsRefresh().Click([this](auto &&, auto &&) { LoadApps(true); });
    filterTimer = DispatcherQueue().CreateTimer();
    filterTimer.Interval(std::chrono::milliseconds(50));
    filterTimer.IsRepeating(false);
    filterTimer.Tick([this](auto &&, auto &&) { FilterApps(); });
    AppSearch().TextChanged([this](auto &&, auto &&) {
        filterTimer.Stop();
        filterTimer.Start();
    });
    AppFilter().SelectionChanged([this](auto &&, auto &&) { FilterApps(); });
    AppList().SelectionChanged([this](auto &&, auto &&) {
        if (!bindingRows) {
            UpdateManagerButtons();
            QueueIcons();
        }
    });
    FileList().SelectionChanged([this](auto &&, auto &&) {
        if (!bindingRows)
            UpdateManagerButtons();
    });
    InstallButton().Click([this](auto &&, auto &&) { InstallApk(); });
    UninstallButton().Click([this](auto &&, auto &&) { ChangeApp(L"uninstall"); });
    ToggleAppButton().Click([this](auto &&, auto &&) {
        auto i = AppList().SelectedIndex();
        if (i >= 0 && (size_t)i < visiblePackages.size())
            ChangeApp(apps->data.items[visiblePackages[i]].disabled ? L"enable" : L"disable-user");
    });
    FilesRefresh().Click([this](auto &&, auto &&) {
        LoadFiles(editingFilePath ? std::wstring(FilePath().Text()) : currentPath, true);
    });
    EditFilePath().Click([this](auto &&, auto &&) {
        editingFilePath = true;
        FilePathBar().Visibility(Visibility::Collapsed);
        FilePath().Text(currentPath);
        FilePath().Visibility(Visibility::Visible);
        FilePath().Focus(FocusState::Programmatic);
        FilePath().SelectAll();
    });
    FilePath().KeyDown([this](auto &&, Input::KeyRoutedEventArgs const &e) {
        if (e.Key() == winrt::Windows::System::VirtualKey::Enter) {
            e.Handled(true);
            LoadFiles(std::wstring(FilePath().Text()), true);
        } else if (e.Key() == Windows::System::VirtualKey::Escape) {
            e.Handled(true);
            UpdatePathBar(true);
        }
    });
    UpButton().Click(
        [this](auto &&, auto &&) { LoadFiles(core::RemotePath(currentPath + L"/..")); });
    FileList().DoubleTapped([this](auto &&, auto &&) { OpenSelectedDirectory(); });
    FileList().KeyDown([this](auto &&, Input::KeyRoutedEventArgs const &e) {
        if (e.Key() == Windows::System::VirtualKey::Enter) {
            e.Handled(true);
            OpenSelectedDirectory();
        }
    });
    PushButton().Click([this](auto &&, auto &&) { Transfer(true); });
    DownloadButton().Click([this](auto &&, auto &&) { Transfer(false); });
    FileInfoButton().Click([this](auto &&, auto &&) {
        auto i = FileList().SelectedIndex();
        if (i >= 0 && (size_t)i < directory->items.size()) {
            auto const &f = directory->items[i];
            ShowDetails(L"文件信息", core::JoinRemote(currentPath, f.name) + L"\n\n" +
                                         (f.directory ? L"文件夹"
                                          : f.link    ? L"符号链接"
                                                      : L"文件") +
                                         L"\n大小：" + core::HumanSize(f.size) +
                                         (f.legacySize ? L"（旧协议值，大文件可能不准确）" : L"") +
                                         L"\n修改时间：" + TimeLabel(f.modified));
        }
    });
    TerminalButton().Click([this](auto &&, auto &&) { Terminal(managed); });
    CancelJob().Click([this](auto &&, auto &&) {
        if (managerReading) {
            CancelRead();
            return;
        }
        *jobCancel = true;
        CancelJob().IsEnabled(false);
        ManagerStatus().Text(L"正在取消，请稍候…");
    });
    ManagerStatus().IsTextSelectionEnabled(true);
    Root().SizeChanged([this](auto &&, auto &&) {
        if (managerVisible)
            ResizeWorkspace();
    });
}
void MainWindow::OpenSelectedDirectory() {
    auto i = FileList().SelectedIndex();
    if (!managerBusy && i >= 0 && (size_t)i < directory->items.size()) {
        auto const &file = directory->items[i];
        if (file.directory || file.link)
            LoadFiles(core::JoinRemote(currentPath, file.name));
    }
}
void MainWindow::UpdatePathBar(bool restoreFocus) {
    editingFilePath = false;
    FilePath().Text(currentPath);
    FilePath().Visibility(Visibility::Collapsed);
    FilePathBar().Visibility(Visibility::Visible);
    ToolTipService::SetToolTip(PathSegments(), box_value(currentPath));
    PathSegments().Children().Clear();
    auto style = Application::Current()
                     .Resources()
                     .Lookup(box_value(L"QuietButtonStyle"))
                     .as<Microsoft::UI::Xaml::Style>();
    auto addSegment = [&](std::wstring label, std::wstring path, double width) {
        if (PathSegments().Children().Size()) {
            FontIcon divider;
            divider.Glyph(L"\uE76C");
            divider.FontSize(9);
            divider.Opacity(0.62);
            divider.VerticalAlignment(VerticalAlignment::Center);
            PathSegments().Children().Append(divider);
        }
        Button button;
        button.Style(style);
        button.Padding(Thickness{5, 0, 5, 0});
        button.MaxWidth(width);
        button.MinWidth(0);
        TextBlock text;
        text.Text(label);
        text.TextTrimming(TextTrimming::CharacterEllipsis);
        button.Content(text);
        Automation::AutomationProperties::SetName(button, L"打开 " + path);
        ToolTipService::SetToolTip(button, box_value(path));
        button.Click([this, path = std::move(path)](auto &&, auto &&) { LoadFiles(path); });
        PathSegments().Children().Append(button);
    };
    addSegment(L"/", L"/", 30);
    if (currentPath != L"/") {
        auto end = currentPath.find_last_of(L'/');
        if (end > 0) {
            auto previous = currentPath.find_last_of(L'/', end - 1);
            if (previous > 0) {
                TextBlock ellipsis;
                ellipsis.Text(L"…");
                ellipsis.VerticalAlignment(VerticalAlignment::Center);
                ellipsis.Opacity(0.62);
                PathSegments().Children().Append(ellipsis);
            }
            addSegment(currentPath.substr(previous + 1, end - previous - 1),
                       currentPath.substr(0, end), 96);
        }
        addSegment(currentPath.substr(end + 1), currentPath, 126);
    }
    if (restoreFocus)
        EditFilePath().Focus(FocusState::Programmatic);
}
static wchar_t const *FileGlyph(core::RemoteFile const &file) {
    return file.directory ? L"\uE8B7" : file.link ? L"\uE71B" : L"\uE8A5";
}
static std::wstring FileType(core::RemoteFile const &file) {
    return file.directory ? L"文件夹" : file.link ? L"符号链接" : core::HumanSize(file.size);
}
// ListView requests rows by index. A source owns its snapshot even while a
// previous container is being recycled after a refresh or filter change.
using namespace winrt::Windows::Foundation::Collections;
template <typename Derived>
struct ReadOnlyRows : implements<Derived, IVector<IInspectable>, IVectorView<IInspectable>,
                                 IIterable<IInspectable>, non_agile>,
                      vector_view_base<Derived, IInspectable> {
    IVectorView<IInspectable> GetView() const noexcept {
        return static_cast<Derived const &>(*this);
    }
    void SetAt(uint32_t, IInspectable const &) { throw hresult_not_implemented(); }
    void InsertAt(uint32_t, IInspectable const &) { throw hresult_not_implemented(); }
    void RemoveAt(uint32_t) { throw hresult_not_implemented(); }
    void Append(IInspectable const &) { throw hresult_not_implemented(); }
    void RemoveAtEnd() { throw hresult_not_implemented(); }
    void Clear() { throw hresult_not_implemented(); }
    void ReplaceAll(array_view<IInspectable const>) { throw hresult_not_implemented(); }
};
struct AppRows : ReadOnlyRows<AppRows> {
    AppRows(std::shared_ptr<MainWindow::AppSnapshot> snapshot, std::vector<size_t> const &indices)
        : data(std::move(snapshot)), order(indices) {}
    auto const &get_container() const noexcept { return order; }
    IInspectable unwrap_value(size_t i) const { return data->Row(i); }
    bool IndexOf(IInspectable const &value, uint32_t &index) const {
        // Do not materialize every app just to locate a selected object.
        index = 0;
        for (auto i : order) {
            if (value && data->rows[i] == value)
                return true;
            ++index;
        }
        return false;
    }

  private:
    std::shared_ptr<MainWindow::AppSnapshot> data;
    std::vector<size_t> order;
};
struct DirectoryRows : ReadOnlyRows<DirectoryRows> {
    explicit DirectoryRows(MainWindow::DirectorySnapshot snapshot) : data(std::move(snapshot)) {}
    auto const &get_container() const noexcept { return data->items; }
    IInspectable unwrap_value(core::RemoteFile const &file) const {
        auto index = uint32_t(&file - data->items.data());
        if (auto found = rows.find(index); found != rows.end()) {
            if (auto row = found->second.get())
                return row;
        }
        auto detail = FileType(file);
        if (file.legacySize && !file.directory && !file.link)
            detail += L" *";
        auto row = make<ManagerItem>(file.name, detail, FileGlyph(file), TimeLabel(file.modified));
        get_self<ManagerItem>(row)->fileIndex = index;
        // The view and selection keep their rows alive. Scrolling through a large
        // directory must not leave a strong reference to every item ever visited.
        if (++created % 128 == 0)
            std::erase_if(rows, [](auto const &entry) { return !entry.second.get(); });
        rows[index] = make_weak(row);
        return row;
    }
    bool IndexOf(IInspectable const &value, uint32_t &index) const {
        if (auto item = value.try_as<MirrorLink::ManagerItem>()) {
            auto i = get_self<ManagerItem>(item)->fileIndex;
            auto found = rows.find(i);
            if (found != rows.end() && found->second.get() == item) {
                index = i;
                return true;
            }
        }
        index = Size();
        return false;
    }
  private:
    MainWindow::DirectorySnapshot data;
    mutable std::map<uint32_t, weak_ref<MirrorLink::ManagerItem>> rows;
    mutable size_t created = 0;
};
struct MainWindow::AppRequest {
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<AppSnapshot> next = std::make_shared<AppSnapshot>();
    IAsyncOperation<bool> unchanged{nullptr};

    AppRequest(core::Settings const &config, std::wstring const &serial,
               std::shared_ptr<AppSnapshot> previous = nullptr)
        : unchanged(Read(config, serial, stop, next, std::move(previous))) {}

    // Capture only data here. The read may outlive the manager, tab or window.
    static IAsyncOperation<bool> Read(core::Settings config, std::wstring serial,
                                      std::shared_ptr<std::atomic_bool> token,
                                      std::shared_ptr<AppSnapshot> snapshot,
                                      std::shared_ptr<AppSnapshot> previous) {
        co_await resume_background();
        auto &data = snapshot->data;
        data = core::LoadPackages(config, serial, token.get());
        if (*token || !data.result.ok())
            co_return false;
        if (previous && previous->data.result.ok() && previous->data.user == data.user &&
            previous->data.items == data.items)
            co_return true;
        snapshot->search.reserve(data.items.size());
        snapshot->rows.resize(data.items.size(), nullptr);
        for (auto const &app : data.items) {
            if (*token)
                break;
            snapshot->search.push_back(Lower(app.label + L" " + app.id));
        }
        co_return false;
    }
};
void MainWindow::OpenManager(core::Device const &device) {
    if (managerBusy) {
        Message(L"当前任务尚未结束，请先取消或等待完成。");
        return;
    }
    core::AdbTiming open(core::AdbPhase::ManagerOpen);
    std::shared_ptr<AppRequest> pending;
    if (!ManagerPane()) {
        // The first tab is the app list. Start the request before inflating its XAML.
        PauseBackground();
        pending = std::make_shared<AppRequest>(settings, device.id);
        core::AdbTiming xaml(core::AdbPhase::ManagerXaml);
        FindName(L"ManagerPane");
        SetupManager();
    }
    managed = device;
    StopIcons();
    managerVisible = true;
    managerOnline = true;
    apps = std::make_shared<AppSnapshot>();
    directory = std::make_shared<core::Directory>();
    directoryLoaded = 0;
    visiblePackages.clear();
    bindingRows = true;
    AppList().ItemsSource(nullptr);
    FileList().ItemsSource(nullptr);
    bindingRows = false;
    ManagerCount().Text(L"");
    currentPath = L"/sdcard";
    UpdatePathBar();
    ManagerTitle().Text(DeviceName(device));
    ManagerSubtitle().Text(std::wstring{core::TransportLabel(device.transport)} + L" · " +
                           device.id);
    DevicePane().Visibility(Visibility::Collapsed);
    ManagerPane().Visibility(Visibility::Visible);
    DeviceFooter().Visibility(Visibility::Collapsed);
    if (ManagerTabs().SelectedIndex() == 1) {
        if (pending)
            *pending->stop = true;
        LoadFiles(currentPath);
    } else {
        LoadApps(false, std::move(pending));
    }
}
void MainWindow::CancelRead() {
    if (!managerReading)
        return;
    // Detach the cancelled operation. Its completion may arrive after another
    // tab or device has started a new request.
    *jobCancel = true;
    jobCancel = std::make_shared<std::atomic_bool>(false);
    if (editingFilePath)
        UpdatePathBar();
    ManagerBusy(false, L"已取消读取");
}
void MainWindow::ManagerBusy(bool busy, std::wstring const &text, bool reading) {
    managerBusy = busy;
    managerReading = busy && reading;
    UpdateSearchIndicator();
    if (!busy) {
        progressTimer.Stop();
        JobProgress().IsIndeterminate(false);
        JobProgressPanel().Visibility(Visibility::Collapsed);
    }
    if (busy) {
        PauseBackground();
        StopIcons();
    }
    ManagerStatus().Text(text.substr(0, 600));
    ToolTipService::SetToolTip(ManagerStatus(), box_value(text));
    CancelJob().Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
    CancelJob().IsEnabled(busy);
    BackButton().IsEnabled(!busy || managerReading);
    ManagerTabs().IsEnabled(!busy || managerReading);
    UpdateManagerButtons();
    if (!busy)
        QueueIcons();
}
core::TransferProgress MainWindow::StartJobProgress(std::wstring const &phase) {
    auto state = progressState;
    {
        std::lock_guard lock(state->mutex);
        state->done = state->total = 0;
        state->phase = phase;
        state->dirty = false;
    }
    JobProgress().Value(0);
    JobProgress().IsIndeterminate(true);
    JobProgressText().Text(phase);
    JobProgressPanel().Visibility(Visibility::Visible);
    progressTimer.Start();
    return [state](uint64_t done, uint64_t total, std::wstring const &message) {
        std::lock_guard lock(state->mutex);
        state->done = done;
        state->total = total;
        state->phase = message;
        state->dirty = true;
    };
}
void MainWindow::UpdateManagerButtons() {
    bool available = managerOnline && !managerBusy;
    InstallButton().IsEnabled(available && apps->data.result.ok());
    PushButton().IsEnabled(available && directory->result.ok());
    TerminalButton().IsEnabled(available);
    AppsRefresh().IsEnabled(available);
    FilesRefresh().IsEnabled(available);
    AppFilter().IsEnabled(!managerBusy || managerReading);
    AppSearch().IsEnabled(!managerBusy || managerReading);
    UpButton().IsEnabled(available && currentPath != L"/");
    EditFilePath().IsEnabled(available);
    FilePath().IsEnabled(available);
    for (auto child : PathSegments().Children())
        if (auto segment = child.try_as<Button>())
            segment.IsEnabled(available);
    std::wstring target = std::wstring{core::TransportLabel(managed.transport)} + L" · " + managed.id;
    if (apps->data.result.ok())
        target += L" · 用户 " + std::to_wstring(apps->data.user);
    ManagerSubtitle().Text(target);
    ToolTipService::SetToolTip(ManagerSubtitle(), box_value(target));

    auto app = AppList().SelectedIndex();
    bool selected = app >= 0 && (size_t)app < visiblePackages.size() &&
                    visiblePackages[app] < apps->data.items.size();
    AppDetails().Visibility(selected && (!managerBusy || managerReading) ? Visibility::Visible
                                                                         : Visibility::Collapsed);
    ToggleAppButton().IsEnabled(selected && available);
    UninstallButton().IsEnabled(selected && available);
    if (selected) {
        auto const &package = apps->data.items[visiblePackages[app]];
        SelectedAppName().Text(package.label);
        SelectedAppPackage().Text(package.id);
        ToolTipService::SetToolTip(SelectedAppName(), box_value(package.label));
        ToolTipService::SetToolTip(SelectedAppPackage(), box_value(package.id));
        SelectedAppType().Text(package.system ? L"系统应用" : L"用户应用");
        SelectedAppUser().Text(std::to_wstring(apps->data.user));
        SelectedAppState().Text(package.disabled ? L"已禁用" : L"已启用");
        ToggleAppButton().Content(box_value(package.disabled ? L"启用" : L"禁用"));
        auto const &row = apps->Row(visiblePackages[app]);
        SelectedAppIcon().Source(row.Icon());
        SelectedAppGlyph().Visibility(row.FallbackVisibility());
    }
    auto file = FileList().SelectedIndex();
    bool hasFile = file >= 0 && (size_t)file < directory->items.size();
    FileSelectionBar().Visibility(
        hasFile && (!managerBusy || managerReading) ? Visibility::Visible : Visibility::Collapsed);
    DownloadButton().IsEnabled(hasFile && available);
    FileInfoButton().IsEnabled(hasFile && available);
    if (hasFile) {
        auto const &selectedFile = directory->items[file];
        SelectedFileGlyph().Glyph(FileGlyph(selectedFile));
        SelectedFileName().Text(selectedFile.name);
        SelectedFileType().Text(FileType(selectedFile));
        ToolTipService::SetToolTip(SelectedFileName(),
                                   box_value(core::JoinRemote(currentPath, selectedFile.name)));
    }
    bool hasApps = !visiblePackages.empty(), files = !directory->items.empty();
    AppList().Visibility(hasApps ? Visibility::Visible : Visibility::Collapsed);
    FileList().Visibility(files ? Visibility::Visible : Visibility::Collapsed);
    FileColumnHeaders().Visibility(files ? Visibility::Visible : Visibility::Collapsed);
    AppEmpty().Text(managerBusy              ? L"正在读取应用…"
                    : !managerOnline         ? L"设备已断开"
                    : apps->data.result.ok() ? L"没有符合条件的应用"
                                             : L"无法读取应用清单");
    FileEmpty().Text(managerBusy              ? L"正在读取目录…"
                     : !managerOnline         ? L"设备已断开"
                     : directory->result.ok() ? L"此目录为空"
                                              : L"无法读取目录");
    AppEmpty().Visibility(hasApps ? Visibility::Collapsed : Visibility::Visible);
    FileEmpty().Visibility(files ? Visibility::Collapsed : Visibility::Visible);
    ResizeWorkspace();
}
void MainWindow::ResizeWorkspace() {
    bool wide = Root().ActualWidth() >= 740;
    if (wideAppDetails != wide) {
        wideAppDetails = wide;
        Grid::SetRow(AppDetails(), wide ? 0 : 1);
        Grid::SetColumn(AppDetails(), wide ? 1 : 0);
        AppDetails().Margin(wide ? Thickness{12, 0, 0, 0} : Thickness{0, 10, 0, 0});
        AppDetailsLayout().Orientation(wide ? Orientation::Vertical : Orientation::Horizontal);
        AppDetailMeta().Visibility(wide ? Visibility::Visible : Visibility::Collapsed);
        if (wide)
            AppDetails().Width(252);
        else
            AppDetails().ClearValue(FrameworkElement::WidthProperty());
    }
    auto appHeight = 56.0 * visiblePackages.size() + 2;
    if (AppDetails().Visibility() == Visibility::Visible) {
        if (wide)
            appHeight = std::max(228.0, appHeight);
        else
            appHeight += 74;
    }
    auto fileHeight = 44.0 * directory->items.size() + 37;
    if (FileSelectionBar().Visibility() == Visibility::Visible)
        fileHeight += 68;
    AppBody().MaxHeight(std::max(48.0, appHeight));
    FileBody().MaxHeight(std::max(48.0, fileHeight));
}
static MirrorLink::ManagerItem AppRow(core::Package const &app) {
    auto detail =
        app.id + L" · " + (app.system ? L"系统" : L"用户") + (app.disabled ? L" · 已禁用" : L"");
    if (!app.version.empty())
        detail += L" · " + app.version;
    return make<ManagerItem>(app.label, detail, L"\uE71D");
}
MirrorLink::ManagerItem const &MainWindow::AppSnapshot::Row(size_t index) {
    if (!rows[index])
        rows[index] = AppRow(data.items[index]);
    return rows[index];
}
void MainWindow::FilterApps(bool replace) {
    if (!managerVisible || ManagerTabs().SelectedIndex() != 0)
        return;
    filterTimer.Stop();
    auto query = Lower(std::wstring(AppSearch().Text()));
    int filter = AppFilter().SelectedIndex();
    std::vector<size_t> matches;
    matches.reserve(apps->data.items.size());
    for (size_t i = 0; i < apps->data.items.size(); ++i) {
        auto const &a = apps->data.items[i];
        if ((filter == 0 && a.system) || (filter == 1 && !a.system) || (filter == 3 && !a.disabled))
            continue;
        if (query.empty() || apps->search[i].find(query) != std::wstring::npos)
            matches.push_back(i);
    }
    if (replace || matches != visiblePackages) {
        StopIcons();
        int selected = AppList().SelectedIndex();
        int next = -1;
        if (selected >= 0 && size_t(selected) < visiblePackages.size()) {
            auto index = visiblePackages[selected];
            auto it = std::lower_bound(matches.begin(), matches.end(), index);
            if (it != matches.end() && *it == index)
                next = int(it - matches.begin());
        }
        visiblePackages = std::move(matches);
        bindingRows = true;
        AppList().ItemsSource(make<AppRows>(apps, visiblePackages));
        AppList().SelectedIndex(next);
        bindingRows = false;
    }
    if (apps->data.result.ok())
        ManagerCount().Text(std::to_wstring(visiblePackages.size()) + L" 个应用");
    if (!replace) {
        UpdateManagerButtons();
        QueueIcons();
    }
}
void MainWindow::StopIcons() {
    iconTimer.Stop();
    *iconCancel = true;
    iconsRunning = false;
}
void MainWindow::QueueIcons() {
    if (!closed && managerVisible && managerOnline && !managerBusy && !iconsRunning &&
        ManagerTabs().SelectedIndex() == 0 && !visiblePackages.empty() && !iconTimer.IsRunning())
        iconTimer.Start();
}
fire_and_forget MainWindow::LoadIcons() {
    if (closed || !managerVisible || !managerOnline || managerBusy || iconsRunning ||
        ManagerTabs().SelectedIndex() != 0 || visiblePackages.empty())
        co_return;
    auto panel = AppList().ItemsPanelRoot().try_as<ItemsStackPanel>();
    if (!panel || panel.FirstVisibleIndex() < 0)
        co_return;
    // Prioritize the viewport. Never start a series of shell commands for the
    // entire installed-app list when the user only looks at the first page.
    auto first = panel.FirstVisibleIndex();
    auto last = std::min(panel.LastVisibleIndex(), int(visiblePackages.size()) - 1);
    std::vector<core::Package> batch;
    std::vector<size_t> indices;
    auto add = [&](int pos) {
        if (pos < 0 || pos >= int(visiblePackages.size()) || batch.size() >= 24)
            return;
        auto i = visiblePackages[pos];
        if (apps->data.items[i].iconKey.empty() || apps->triedIcons.contains(i) ||
            (apps->rows[i] && apps->rows[i].Icon()) ||
            std::find(indices.begin(), indices.end(), i) != indices.end())
            return;
        indices.push_back(i);
        batch.push_back(apps->data.items[i]);
    };
    add(AppList().SelectedIndex());
    for (int i = first; i <= last + 4 && batch.size() < 24; ++i)
        add(i);
    for (int i = first - 1; i >= first - 3; --i)
        add(i);
    if (batch.empty())
        co_return;
    iconsRunning = true;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto token = iconCancel = std::make_shared<std::atomic_bool>(false);
    auto serial = managed.id;
    auto config = settings;
    int user = apps->data.user;
    co_await resume_background();
    auto icons = core::LoadPackageIcons(config, serial, user, batch, token.get());
    co_await ui;
    if (closed || *token)
        co_return;
    iconsRunning = false;
    for (auto i : indices) {
        apps->triedIcons.insert(i);
        auto icon = icons.find(apps->data.items[i].id);
        if (icon == icons.end())
            continue;
        try {
            auto uri = icon->second;
            std::replace(uri.begin(), uri.end(), L'\\', L'/');
            Media::Imaging::BitmapImage image{Uri(L"file:///" + uri)};
            get_self<ManagerItem>(apps->Row(i))->SetIcon(image);
            int selected = AppList().SelectedIndex();
            if (selected >= 0 && size_t(selected) < visiblePackages.size() &&
                visiblePackages[selected] == i) {
                SelectedAppIcon().Source(image);
                SelectedAppGlyph().Visibility(Visibility::Collapsed);
            }
        } catch (...) {
        }
    }
    QueueIcons();
}
fire_and_forget MainWindow::LoadApps(bool force, std::shared_ptr<AppRequest> pending) {
    if (managerBusy || closed || !managerVisible || !managerOnline)
        co_return;
    auto lifetime = get_strong();
    auto serial = managed.id;
    auto cached = appCache.find(serial);
    bool hit = !pending && !force && cached != appCache.end() &&
               GetTickCount64() - cached->second.first < 60000;
    std::shared_ptr<AppSnapshot> next;
    if (hit) {
        next = cached->second.second;
    } else {
        auto previous = apps;
        if (!pending)
            pending = std::make_shared<AppRequest>(settings, serial, previous);
        jobCancel = pending->stop;
        ManagerBusy(true, L"正在读取应用名称和状态…", true);
        bool unchanged = false;
        try {
            unchanged = co_await pending->unchanged;
        } catch (hresult_error const &) {
            if (!closed && pending->stop == jobCancel)
                ManagerBusy(false, L"读取应用失败，请刷新重试。");
            co_return;
        }
        if (closed || pending->stop != jobCancel)
            co_return;
        next = std::move(pending->next);
        if (!next->data.result.ok()) {
            ManagerBusy(false, next->data.result.text);
            co_return;
        }
        if (unchanged) {
            next = previous;
            next->triedIcons.clear();
        }
        auto now = GetTickCount64();
        std::erase_if(appCache, [&](auto const &item) { return now - item.second.first >= 60000; });
        if (appCache.size() >= 4 && !appCache.contains(serial))
            appCache.erase(std::min_element(
                appCache.begin(), appCache.end(),
                [](auto const &a, auto const &b) { return a.second.first < b.second.first; }));
        appCache[serial] = {now, next};
    }
    bool replace = apps != next;
    if (replace) {
        bindingRows = true;
        AppList().SelectedIndex(-1);
        bindingRows = false;
        apps = std::move(next);
    }
    FilterApps(replace);
    ManagerBusy(false,
                hit ? L"用户 " + std::to_wstring(apps->data.user) + L" · 已使用缓存，可点刷新更新"
                    : L"");
}
fire_and_forget MainWindow::LoadFiles(std::wstring path, bool force) {
    if (managerBusy || closed || !managerVisible || !managerOnline)
        co_return;
    path = core::RemotePath(path);
    if (path.empty()) {
        ManagerStatus().Text(L"请输入以 / 开头的设备路径。");
        co_return;
    }
    auto lifetime = get_strong();
    auto serial = managed.id;
    auto key = std::pair{serial, path};
    auto now = GetTickCount64();
    auto cached = directoryCache.find(key);
    DirectorySnapshot next;
    uint64_t loaded = 0;
    if (!force && path == currentPath && directory->result.ok() && directoryLoaded &&
        now - directoryLoaded < 5000) {
        next = directory;
        loaded = directoryLoaded;
    } else if (!force && cached != directoryCache.end() && now - cached->second.first < 5000) {
        next = cached->second.second;
        loaded = cached->second.first;
    } else {
        auto previous = path == currentPath ? directory : nullptr;
        auto token = jobCancel = std::make_shared<std::atomic_bool>(false);
        auto ui = apartment_context();
        ManagerBusy(true, L"正在读取目录…", true);
        co_await resume_background();
        next = std::make_shared<core::Directory>(core::ListDirectory(serial, path, token.get()));
        if (previous && previous->result.ok() && next->result.ok() &&
            previous->items == next->items)
            next = previous;
        co_await ui;
        if (closed || token != jobCancel)
            co_return;
        if (!next->result.ok()) {
            ManagerBusy(false, next->result.text);
            if (editingFilePath)
                FilePath().Focus(FocusState::Programmatic);
            co_return;
        }
        loaded = GetTickCount64();
        directoryCache.erase(key);
        std::erase_if(directoryCache,
                      [&](auto const &item) { return loaded - item.second.first >= 5000; });
        // Share the old eight-by-2000 budget across directories, so a quick
        // return to a large parent folder need not request it from the phone again.
        constexpr size_t maxItems = 16000;
        size_t count = next->items.size();
        if (count <= maxItems) {
            for (auto const &[pathKey, snapshot] : directoryCache)
                count += snapshot.second->items.size();
            while (directoryCache.size() >= 8 || count > maxItems) {
                auto oldest = std::min_element(
                    directoryCache.begin(), directoryCache.end(),
                    [](auto const &a, auto const &b) { return a.second.first < b.second.first; });
                count -= oldest->second.second->items.size();
                directoryCache.erase(oldest);
            }
            directoryCache[key] = {loaded, next};
        }
    }
    const auto restoreFocus = editingFilePath;
    bool pathChanged = currentPath != path;
    directoryLoaded = loaded;
    if (directory != next) {
        directory = std::move(next);
        currentPath = std::move(path);
        bindingRows = true;
        FileList().SelectedIndex(-1);
        FileList().ItemsSource(make<DirectoryRows>(directory));
        bindingRows = false;
    }
    if (restoreFocus || pathChanged)
        UpdatePathBar();
    ManagerCount().Text(std::to_wstring(directory->items.size()) + L" 个项目");
    ManagerBusy(false, L"");
    if (restoreFocus)
        EditFilePath().Focus(FocusState::Programmatic);
}
IAsyncOperation<bool> MainWindow::Confirm(std::wstring title, std::wstring message) {
    if (dialogOpen)
        co_return false;
    auto lifetime = get_strong();
    dialogOpen = true;
    ContentDialog d;
    d.XamlRoot(Root().XamlRoot());
    d.RequestedTheme(Root().ActualTheme());
    d.Title(box_value(title));
    TextBlock t;
    t.Text(message);
    t.TextWrapping(TextWrapping::Wrap);
    d.Content(t);
    d.PrimaryButtonText(L"继续");
    d.CloseButtonText(L"取消");
    d.DefaultButton(ContentDialogButton::Close);
    auto answer = co_await d.ShowAsync();
    dialogOpen = false;
    co_return answer == ContentDialogResult::Primary;
}
fire_and_forget MainWindow::ChangeApp(std::wstring action) {
    auto index = AppList().SelectedIndex();
    if (managerBusy || !managerOnline || index < 0 || (size_t)index >= visiblePackages.size())
        co_return;
    auto lifetime = get_strong();
    auto target = visiblePackages[index];
    auto app = apps->data.items[target];
    auto serial = managed.id;
    int user = apps->data.user;
    std::wstring verb = action == L"uninstall" ? L"卸载" : action == L"enable" ? L"启用" : L"禁用";
    auto message = DeviceName(managed) + L" · 用户 " + std::to_wstring(user) + L"\n" + app.label +
                   L"\n" + app.id + L"\n\n";
    if (action == L"uninstall")
        message += app.system ? L"从此用户移除系统应用，可能影响设备功能；不会删除系统分区的 APK。"
                              : L"卸载此应用，并删除此用户的应用数据。";
    else
        message += action == L"enable" ? L"恢复此应用在该用户下的启用状态。"
                   : app.system ? L"禁用此系统应用可能影响设备功能。可在“已禁用”筛选中恢复。"
                                : L"禁用后应用无法运行，数据保留，可以再次启用。";
    if (!co_await Confirm(verb + L"应用", message))
        co_return;
    auto config = settings;
    auto ui = apartment_context();
    auto token = jobCancel;
    *token = false;
    ManagerBusy(true, L"正在" + verb + L" " + app.label + L"…");
    co_await resume_background();
    auto result = core::PackageAction(config, serial, user, app.id, action, token.get());
    co_await ui;
    if (closed)
        co_return;
    appCache.erase(serial);
    ManagerBusy(false, result.ok() ? verb + L"成功"
                       : *token    ? L"已停止等待，请刷新确认应用状态。"
                                   : result.text);
    if (result.ok()) {
        // An older read may still compare its previous snapshot on a worker.
        if (apps.use_count() > 1)
            apps = std::make_shared<AppSnapshot>(*apps);
        if (action == L"uninstall") {
            AppList().SelectedIndex(-1);
            apps->data.items.erase(apps->data.items.begin() + target);
            apps->rows.erase(apps->rows.begin() + target);
            apps->search.erase(apps->search.begin() + target);
            apps->triedIcons.clear();
        } else {
            auto &updated = apps->data.items[target];
            updated.disabled = action == L"disable-user";
            auto icon = apps->Row(target).Icon();
            apps->rows[target] = AppRow(updated);
            if (icon)
                get_self<ManagerItem>(apps->rows[target])->SetIcon(icon);
        }
        FilterApps(true);
        UpdateManagerButtons();
        QueueIcons();
    }
}
fire_and_forget MainWindow::InstallApk() {
    if (managerBusy || !managerOnline || dialogOpen || !apps->data.result.ok())
        co_return;
    auto lifetime = get_strong();
    dialogOpen = true;
    StorageFile file{nullptr};
    std::wstring error;
    try {
        FileOpenPicker picker;
        picker.as<IInitializeWithWindow>()->Initialize(hwnd);
        picker.FileTypeFilter().Append(L".apk");
        file = co_await picker.PickSingleFileAsync();
    } catch (hresult_error const &e) {
        error = e.message();
    }
    dialogOpen = false;
    if (!error.empty()) {
        ManagerStatus().Text(error);
        co_return;
    }
    if (!file)
        co_return;
    if (!co_await Confirm(
            L"安装 APK",
            DeviceName(managed) + L"\n" + std::wstring(file.Name()) +
                L"\n\n安装到当前用户。若包名相同，会更新现有应用并保留数据。手机可能要求确认。"))
        co_return;
    auto config = settings;
    auto serial = managed.id;
    int user = apps->data.user;
    auto local = std::wstring(file.Path());
    auto token = jobCancel;
    *token = false;
    auto ui = apartment_context();
    ManagerBusy(true, L"正在传输并安装 APK…");
    auto progress = StartJobProgress(L"正在准备 APK…");
    co_await resume_background();
    auto result = core::InstallPackage(config, serial, user, local, token.get(), progress);
    co_await ui;
    if (closed)
        co_return;
    appCache.erase(serial);
    bool success = result.ok() && result.text.find(L"Success") != result.text.npos;
    ManagerBusy(false, success  ? L"安装成功"
                       : *token ? L"已停止等待，安装可能已完成，请刷新确认。"
                                : L"安装失败：" + result.text);
    if (success)
        LoadApps(true);
}
fire_and_forget MainWindow::Transfer(bool push) {
    if (managerBusy || !managerOnline || dialogOpen)
        co_return;
    auto lifetime = get_strong();
    auto serial = managed.id;
    auto path = currentPath;
    auto config = settings;
    auto token = jobCancel;
    *token = false;
    core::UploadJobs jobs;
    std::wstring error, folderTarget;
    uint64_t expectedSize = 0;
    int64_t modified = 0;
    dialogOpen = true;
    try {
        if (push) {
            FileOpenPicker picker;
            picker.as<IInitializeWithWindow>()->Initialize(hwnd);
            picker.FileTypeFilter().Append(L"*");
            auto files = co_await picker.PickMultipleFilesAsync();
            for (auto const &file : files) {
                auto remote = core::JoinRemote(path, std::wstring(file.Name()));
                if (remote.empty())
                    continue;
                jobs.push_back({std::wstring(file.Path()), remote});
            }
        } else {
            auto index = FileList().SelectedIndex();
            if (index >= 0 && (size_t)index < directory->items.size()) {
                auto f = directory->items[index];
                expectedSize = f.size;
                modified = f.modified;
                auto remote = core::JoinRemote(path, f.name);
                if (f.directory) {
                    FolderPicker picker;
                    picker.as<IInitializeWithWindow>()->Initialize(hwnd);
                    picker.FileTypeFilter().Append(L"*");
                    auto folder = co_await picker.PickSingleFolderAsync();
                    if (folder) {
                        if (SafeName(f.name) != f.name) {
                            error = L"此目录名包含 Windows 不支持的字符，请进入目录后下载文件。";
                        } else {
                            folderTarget =
                                (std::filesystem::path(std::wstring(folder.Path())) / f.name)
                                    .wstring();
                            jobs.push_back({remote, std::wstring(folder.Path())});
                        }
                    }
                } else {
                    FileSavePicker picker;
                    picker.as<IInitializeWithWindow>()->Initialize(hwnd);
                    picker.SuggestedFileName(SafeName(f.name));
                    std::wstring ext =
                        std::filesystem::path(SafeName(f.name)).extension().wstring();
                    if (ext.empty() || ext.size() > 20)
                        ext = L".bin";
                    picker.FileTypeChoices().Insert(
                        L"文件", single_threaded_vector<hstring>({hstring(ext)}));
                    auto file = co_await picker.PickSaveFileAsync();
                    if (file)
                        jobs.push_back({remote, std::wstring(file.Path())});
                }
            }
        }
    } catch (hresult_error const &e) {
        error = e.message();
    }
    dialogOpen = false;
    if (!error.empty()) {
        ManagerStatus().Text(error);
        co_return;
    }
    if (jobs.empty())
        co_return;
    if (push && !co_await Confirm(L"推送文件", DeviceName(managed) + L"\n" + path + L"\n\n将推送 " +
                                                   std::to_wstring(jobs.size()) +
                                                   L" 个文件；若目标已有同名文件，会覆盖其内容。"))
        co_return;
    if (!push && !folderTarget.empty()) {
        auto ui = apartment_context();
        bool exists = false;
        co_await resume_background();
        std::error_code ec;
        exists = std::filesystem::exists(folderTarget, ec);
        co_await ui;
        if (exists &&
            !co_await Confirm(L"合并下载目录",
                              L"目标目录已存在，下载会合并目录并覆盖其中的同名文件。是否继续？"))
            co_return;
    }
    auto ui = apartment_context();
    ManagerBusy(true, push ? L"正在推送文件…" : L"正在下载文件…");
    auto progress = StartJobProgress(push ? L"正在准备推送…" : L"正在准备下载…");
    co_await resume_background();
    core::Result result;
    size_t completed = 0;
    if (push) {
        result = core::UploadFiles(serial, jobs, completed, token.get(), progress);
    } else {
        auto const &job = jobs.front();
        if (!folderTarget.empty()) {
            progress(0, 0, L"正在下载目录，请等待 ADB 返回结果…");
            result = core::Run(core::Tool(config, L"adb.exe"),
                               {L"-s", serial, L"pull", L"-a", job.first, job.second}, 3600000,
                               token.get());
        } else {
            result = core::TransferFile(serial, job.second, job.first, false, expectedSize,
                                        modified, token.get(), progress);
        }
        if (result.ok())
            ++completed;
    }
    co_await ui;
    if (closed)
        co_return;
    if (push) {
        directoryCache.erase({serial, path});
        directoryLoaded = 0;
    }
    ManagerBusy(false, *token        ? L"已取消，目标可能保留未完成的文件。"
                       : result.ok() ? L"已完成 " + std::to_wstring(completed) + L" 个项目"
                                     : L"传输失败：" + result.text);
    if (push && result.ok() && !*token)
        LoadFiles(path, true);
}
fire_and_forget MainWindow::Terminal(core::Device device) {
    auto lifetime = get_strong();
    auto config = settings;
    auto ui = apartment_context();
    co_await resume_background();
    auto result = core::OpenTerminal(config, device);
    co_await ui;
    if (!closed && !result.ok()) {
        if (managerVisible)
            ManagerStatus().Text(result.text);
        else
            Message(result.text, InfoBarSeverity::Error);
    }
}
} // namespace winrt::MirrorLink::implementation
