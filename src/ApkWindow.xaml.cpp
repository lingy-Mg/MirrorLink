#include "pch.h"
#include "ApkWindow.xaml.h"
#include "ApkWindow.g.cpp"
#include "Association.h"
#include "WindowTheme.h"
#include <winrt/Windows.Storage.Streams.h>
#include <microsoft.ui.xaml.window.h>
#include <shellapi.h>

namespace winrt::MirrorLink::implementation {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
static std::wstring Name(core::Device const &d) { return d.alias.empty() ? d.name : d.alias; }
ApkWindow::ApkWindow() : ApkWindow(L"") {}
ApkWindow::ApkWindow(std::wstring const &path) : file(path) {
    InitializeComponent();
    Title(L"安装 APK · 镜连");
    Window window = *this;
    window.as<IWindowNative>()->get_WindowHandle(&hwnd);
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(DragArea());
    double scale = GetDpiForWindow(hwnd) / 96.0;
    auto w = int(570 * scale), h = int(610 * scale);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowPos(hwnd, nullptr, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2,
                 mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2, w, h, SWP_NOZORDER);
    auto presenter =
        AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>();
    if (presenter) {
        presenter.PreferredMinimumWidth(int(500 * scale));
        presenter.PreferredMinimumHeight(int(540 * scale));
    }
    ui::SetWindowIcon(hwnd);
    FileLabel().Text(std::filesystem::path(file).filename().wstring());
    ToolTipService::SetToolTip(FileLabel(), box_value(file));
    RefreshButton().Click([this](auto &&, auto &&) { RefreshDevices(); });
    DeviceList().SelectionChanged([this](auto &&, SelectionChangedEventArgs const &args) {
        auto resources = Application::Current().Resources();
        auto updateMark = [&](auto const &items, wchar_t const *styleKey) {
            if (items.Size() == 0)
                return;
            auto style = resources.Lookup(box_value(hstring{styleKey})).as<Style>();
            for (auto const &value : items) {
                auto item = value.try_as<ListViewItem>();
                if (item)
                    if (auto mark = item.Tag().try_as<Border>())
                        mark.Style(style);
            }
        };
        updateMark(args.RemovedItems(), L"ApkChoiceMarkStyle");
        updateMark(args.AddedItems(), L"ApkSelectedMarkStyle");
        Selection();
        auto i = DeviceList().SelectedIndex();
        if (!refreshing && !autoSelecting && !busy && i >= 0 && size_t(i) < devices.size() &&
            users[i] >= 0)
            RememberTarget(devices[i].id);
    });
    Root().ActualThemeChanged([this](auto &&, auto &&) {
        if (!closed)
            ui::SyncTitleBar(hwnd, AppWindow(), Root().ActualTheme());
    });
    ui::SyncTitleBar(hwnd, AppWindow(), Root().ActualTheme());
    InstallButton().Click([this](auto &&, auto &&) { Install(); });
    DefaultButton().Click([this](auto &&, auto &&) { SetDefault(); });
    ConnectButton().Click([](auto &&, auto &&) {
        ShellExecuteW(nullptr, L"open", (core::ExeDir() + L"\\MirrorLink.exe").c_str(), nullptr,
                      nullptr, SW_SHOWNORMAL);
    });
    CancelButton().Click([this](auto &&, auto &&) {
        if (!busy) {
            Close();
            return;
        }
        *token = true;
        CancelButton().IsEnabled(false);
        StatusLabel().Text(L"正在停止等待，安装可能已在设备端开始…");
    });
    Closed([this](auto &&, auto &&) {
        closed = true;
        *token = true;
        *lookupCancel = true;
        if (progressTimer)
            progressTimer.Stop();
    });
    AppWindow().Closing(
        [this](auto &&, Microsoft::UI::Windowing::AppWindowClosingEventArgs const &e) {
            if (!busy)
                return;
            e.Cancel(true);
            closeRequested = true;
            *token = true;
            CancelButton().IsEnabled(false);
            StatusLabel().Text(L"正在停止等待并清理临时 APK…");
        });
    progressTimer = DispatcherQueue().CreateTimer();
    progressTimer.Interval(std::chrono::milliseconds(100));
    progressTimer.Tick([this](auto &&, auto &&) {
        uint64_t done, total;
        std::wstring phase;
        {
            std::lock_guard lock(progress->mutex);
            if (!progress->dirty)
                return;
            done = progress->done;
            total = progress->total;
            phase = progress->phase;
            progress->dirty = false;
        }
        Progress().IsIndeterminate(total == 0);
        if (total) {
            auto percent = std::min(99.0, 100.0 * done / total);
            Progress().Value(percent);
            phase += L" · " + core::HumanSize(done) + L" / " + core::HumanSize(total) + L" · " +
                     std::to_wstring(int(percent)) + L"%";
        }
        StatusLabel().Text(phase);
    });
    Prepare();
    RefreshDevices(true);
}
void ApkWindow::ShowError(std::wstring const &text) {
    Notice().Message(text);
    Notice().Severity(InfoBarSeverity::Warning);
    Notice().IsOpen(true);
}
fire_and_forget ApkWindow::Prepare() {
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto path = file;
    apk::Info result;
    uint64_t size = 0;
    std::filesystem::file_time_type modified{};
    co_await resume_background();
    try {
        size = std::filesystem::file_size(path);
        modified = std::filesystem::last_write_time(path);
        result = apk::Read(path);
    } catch (...) {
        result.error = L"无法打开 APK 文件。";
        result.valid = false;
    }
    co_await ui;
    if (closed)
        co_return;
    info = std::move(result);
    fileSize = size;
    fileTime = modified;
    ApkTitle().Text(info.label.empty() ? std::filesystem::path(file).filename().wstring()
                                       : info.label);
    ApkDetail().Text(info.package + (info.version.empty() ? L"" : L" · " + info.version) + L" · " +
                     core::HumanSize(size));
    if (info.icon)
        try {
            Imaging::WriteableBitmap bitmap(int(info.icon.width), int(info.icon.height));
            auto pixels = bitmap.PixelBuffer();
            if (pixels.Capacity() >= info.icon.pixels.size()) {
                memcpy(pixels.data(), info.icon.pixels.data(), info.icon.pixels.size());
                bitmap.Invalidate();
                ApkIcon().Source(bitmap);
            }
        } catch (...) {
        }
    info.icon = {};
    if (ApkIcon().Source())
        ApkFallback().Visibility(Visibility::Collapsed);
    if (!info.error.empty())
        ShowError(info.error);
    StatusLabel().Text(info.valid ? L"确认下方目标设备后安装。"
                                  : L"无法读取安装包，请检查文件后重新打开。");
    Selection();
}
fire_and_forget ApkWindow::RefreshDevices(bool initial) {
    if (closed || busy || refreshing)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto config = settings;
    *lookupCancel = true;
    auto stop = lookupCancel = std::make_shared<std::atomic_bool>(false);
    refreshing = true;
    RefreshButton().IsEnabled(false);
    InstallButton().IsEnabled(false);
    DeviceHeading().Text(L"正在读取已连接的设备…");
    DeviceList().IsEnabled(false);
    std::vector<core::Device> next;
    auto selected = DeviceList().SelectedIndex();
    std::wstring previous =
        selected >= 0 && size_t(selected) < devices.size() ? devices[selected].id : L"";
    core::Result snapshot;
    if (initial) {
        co_await resume_background();
        config = core::LoadSettings();
        co_await ui;
        if (closed)
            co_return;
        settings = config;
        Root().RequestedTheme(settings.theme == 1   ? ElementTheme::Light
                              : settings.theme == 2 ? ElementTheme::Dark
                                                    : ElementTheme::Default);
    }
    co_await resume_background();
    try {
        if (previous.empty())
            previous = core::LoadApkTarget();
        snapshot = core::DeviceSnapshot(config, stop.get());
        if (snapshot.ok()) {
            auto history = core::LoadDeviceHistory();
            for (auto d : core::ParseDevices(snapshot.text)) {
                if (*stop)
                    break;
                if (d.state != L"device")
                    continue;
                history.Apply(d);
                next.push_back(std::move(d));
            }
        }
    } catch (...) {
        snapshot.text = L"读取设备失败，请检查 ADB 工具。";
        snapshot.code = 1;
    }
    co_await ui;
    if (closed)
        co_return;
    DeviceList().Items().Clear();
    devices = std::move(next);
    preferred = std::move(previous);
    users.assign(devices.size(), core::PendingUser);
    userLabels.clear();
    pendingUsers.clear();
    for (size_t i = devices.size(); i > 0; --i)
        pendingUsers.push_back(i - 1);
    auto resources = Application::Current().Resources();
    auto labelStyle = resources.Lookup(box_value(L"TransportLabelStyle")).as<Style>();
    auto identifierStyle = resources.Lookup(box_value(L"TransportIdentifierStyle")).as<Style>();
    auto markStyle = resources.Lookup(box_value(L"ApkChoiceMarkStyle")).as<Style>();
    auto rowStyle = resources.Lookup(box_value(L"ApkRowStyle")).as<Style>();
    for (size_t i = 0; i < devices.size(); ++i) {
        auto const &d = devices[i];
        auto transport = core::TransportLabel(d.transport);
        ListViewItem item;
        item.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        item.Padding(Thickness{});
        Grid row;
        row.ColumnSpacing(12);
        ColumnDefinition markColumn;
        markColumn.Width(GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(markColumn);
        row.ColumnDefinitions().Append(ColumnDefinition());
        ColumnDefinition connectionColumn;
        connectionColumn.Width(GridLength{0.72, GridUnitType::Star});
        row.ColumnDefinitions().Append(connectionColumn);
        Border mark;
        mark.Style(markStyle);
        row.Children().Append(mark);
        item.Tag(mark);
        StackPanel panel;
        panel.Spacing(3);
        panel.VerticalAlignment(VerticalAlignment::Center);
        TextBlock title;
        title.Text(Name(d));
        title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        panel.Children().Append(title);
        TextBlock detail;
        userLabels.push_back(detail);
        detail.Style(identifierStyle);
        detail.FontFamily(FontFamily(L"Segoe UI"));
        panel.Children().Append(detail);
        Grid::SetColumn(panel, 1);
        row.Children().Append(panel);
        StackPanel connection;
        connection.Spacing(3);
        connection.VerticalAlignment(VerticalAlignment::Center);
        StackPanel labelLine;
        labelLine.Orientation(Orientation::Horizontal);
        labelLine.Spacing(6);
        FontIcon transportIcon;
        transportIcon.FontSize(13);
        transportIcon.Glyph(ui::TransportGlyph(d.transport));
        labelLine.Children().Append(transportIcon);
        TextBlock label;
        label.Style(labelStyle);
        label.Text(transport);
        labelLine.Children().Append(label);
        connection.Children().Append(labelLine);
        TextBlock identifier;
        identifier.Style(identifierStyle);
        identifier.Text(d.id);
        ToolTipService::SetToolTip(identifier, box_value(d.id));
        connection.Children().Append(identifier);
        Grid::SetColumn(connection, 2);
        row.Children().Append(connection);
        Border dividedRow;
        dividedRow.Style(rowStyle);
        if (i + 1 < devices.size())
            dividedRow.BorderThickness(Thickness{0, 0, 0, 1});
        dividedRow.Child(row);
        item.Content(dividedRow);
        DeviceList().Items().Append(item);
        UpdateTarget(i);
    }
    DeviceList().IsEnabled(true);
    RefreshButton().IsEnabled(true);
    EmptyPanel().Visibility(devices.empty() ? Visibility::Visible : Visibility::Collapsed);
    TargetPanel().Visibility(devices.empty() ? Visibility::Collapsed : Visibility::Visible);
    DeviceHeading().Text(devices.empty()       ? L"没有可安装的设备"
                         : devices.size() == 1 ? L"安装到此设备"
                                               : L"选择一台设备");
    if (!snapshot.ok())
        ShowError(snapshot.text);
    refreshing = false;
    Selection();
    auto desired = std::find_if(devices.begin(), devices.end(),
                                [&](auto const &d) { return d.id == preferred; });
    if (desired != devices.end()) {
        auto index = size_t(desired - devices.begin());
        std::swap(pendingUsers.back(), pendingUsers[devices.size() - 1 - index]);
    }
    for (int worker = 0; worker < 3 && !pendingUsers.empty(); ++worker)
        ReadUsers();
}
void ApkWindow::UpdateTarget(size_t index) {
    auto const &device = devices[index];
    auto user = users[index];
    auto label = user >= 0                   ? L"用户 " + std::to_wstring(user)
                 : user == core::PendingUser ? L"正在读取用户…"
                                             : L"当前用户读取失败";
    auto detail = userLabels[index];
    detail.Text(L"型号：" + (device.model.empty() ? device.name : device.model) + L" · " + label);
    ToolTipService::SetToolTip(detail, box_value(detail.Text()));
    auto item = DeviceList().Items().GetAt(uint32_t(index)).as<ListViewItem>();
    item.IsEnabled(user >= 0);
    Automation::AutomationProperties::SetName(item, Name(device) + L" · " +
                                                        core::TransportLabel(device.transport) +
                                                        L" · " + device.id + L" · " + label);
}
fire_and_forget ApkWindow::ReadUsers() {
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto config = settings;
    auto stop = lookupCancel;
    while (!pendingUsers.empty()) {
        auto index = pendingUsers.back();
        pendingUsers.pop_back();
        auto serial = devices[index].id;
        int user = -1;
        co_await resume_background();
        try {
            user = core::CurrentUser(config, serial, stop.get());
        } catch (...) {
        }
        co_await ui;
        if (closed || *stop)
            co_return;
        users[index] = user;
        UpdateTarget(index);
        if (busy || DeviceList().SelectedIndex() >= 0)
            continue;
        // Never let a later response replace a user's explicit selection.
        auto pick = core::PickInstallDevice(devices, users, preferred);
        if (pick < 0)
            continue;
        autoSelecting = true;
        DeviceList().SelectedIndex(pick);
        autoSelecting = false;
        if (auto selectedItem = DeviceList().SelectedItem())
            DeviceList().ScrollIntoView(selectedItem);
        Selection();
    }
}
fire_and_forget ApkWindow::RememberTarget(std::wstring id) {
    targetToSave = std::move(id);
    saveTargetAgain = true;
    if (savingTarget)
        co_return;
    savingTarget = true;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    do {
        saveTargetAgain = false;
        auto snapshot = targetToSave;
        co_await resume_background();
        core::SaveApkTarget(snapshot);
        co_await ui;
    } while (saveTargetAgain);
    savingTarget = false;
}
void ApkWindow::Selection() {
    auto i = DeviceList().SelectedIndex();
    bool selected = i >= 0 && size_t(i) < devices.size() && users[i] >= 0;
    InstallButton().IsEnabled(info.valid && selected && !busy && !refreshing);
    if (selected) {
        auto const &device = devices[i];
        auto target = L"目标　" + Name(device) + L" · " + core::TransportLabel(device.transport) +
                      L" · " + device.id + L" · 用户 " + std::to_wstring(users[i]);
        TargetLabel().Text(target);
        ToolTipService::SetToolTip(TargetLabel(), box_value(target));
    } else {
        TargetLabel().Text(L"请选择安装设备");
        ToolTipService::SetToolTip(TargetLabel(), nullptr);
    }
}
fire_and_forget ApkWindow::Install() {
    auto i = DeviceList().SelectedIndex();
    if (busy || refreshing || !info.valid || i < 0 || size_t(i) >= devices.size() || users[i] < 0)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto device = devices[i];
    int user = users[i];
    auto config = settings;
    auto path = file;
    RememberTarget(device.id);
    auto size = fileSize;
    auto modified = fileTime;
    auto stop = token;
    *stop = false;
    busy = true;
    DeviceList().IsEnabled(false);
    RefreshButton().IsEnabled(false);
    InstallButton().IsEnabled(false);
    DefaultButton().IsEnabled(false);
    CancelButton().Content(box_value(L"取消安装"));
    Progress().Visibility(Visibility::Visible);
    Progress().IsIndeterminate(true);
    Progress().Value(0);
    StatusLabel().Text(L"正在确认目标设备并准备安装…");
    Notice().IsOpen(false);
    progressTimer.Start();
    auto state = progress;
    core::TransferProgress report = [state](uint64_t done, uint64_t total,
                                            std::wstring const &phase) {
        std::lock_guard lock(state->mutex);
        state->done = done;
        state->total = total;
        state->phase = phase;
        state->dirty = true;
    };
    core::Result result;
    co_await resume_background();
    HANDLE fileLock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    try {
        if (fileLock == INVALID_HANDLE_VALUE || std::filesystem::file_size(path) != size ||
            std::filesystem::last_write_time(path) != modified)
            result.text = L"APK 已变化或正在被写入，请重新打开后确认。";
        else {
            auto snapshot = core::DeviceSnapshot(config, stop.get());
            auto all = core::ParseDevices(snapshot.text);
            bool online = snapshot.ok() && std::any_of(all.begin(), all.end(), [&](auto const &d) {
                              return d.id == device.id && d.state == L"device";
                          });
            if (!online)
                result.text = L"所选设备已断开或未授权，请刷新设备后重试。";
            else if (!*stop)
                result = core::InstallPackage(config, device.id, user, path, stop.get(), report);
        }
    } catch (...) {
        result.text = L"安装失败，请检查文件、ADB 和设备连接。";
    }
    if (fileLock != INVALID_HANDLE_VALUE)
        CloseHandle(fileLock);
    co_await ui;
    if (closed)
        co_return;
    busy = false;
    if (closeRequested) {
        Close();
        co_return;
    }
    progressTimer.Stop();
    Progress().IsIndeterminate(false);
    bool success = result.ok() && result.text.find(L"Success") != result.text.npos;
    if (success) {
        Close();
        co_return;
    }
    bool cancelled = *stop || result.cancelled;
    auto reason = result.text;
    if (reason.find_first_not_of(L" \t\r\n") == reason.npos)
        reason = result.timedOut
                     ? L"等待设备安装结果超时，请检查设备连接并在设备上确认安装状态。"
                     : L"设备未返回安装成功结果。ADB 退出码：" + std::to_wstring(result.code);
    Progress().Visibility(Visibility::Collapsed);
    StatusLabel().Text(cancelled ? L"已停止等待，设备可能已完成安装，请在设备上确认后再重试。"
                                 : L"安装失败：" + reason.substr(0, 900));
    CancelButton().Content(box_value(L"关闭"));
    CancelButton().IsEnabled(true);
    DefaultButton().IsEnabled(true);
    RefreshButton().IsEnabled(true);
    DeviceList().IsEnabled(true);
    *stop = false;
    Selection();
    if (cancelled)
        co_return;

    ContentDialog dialog;
    dialog.XamlRoot(Root().XamlRoot());
    dialog.RequestedTheme(Root().ActualTheme());
    dialog.Title(box_value(L"安装失败"));
    dialog.CloseButtonText(L"知道了");
    dialog.DefaultButton(ContentDialogButton::Close);
    StackPanel content;
    content.Spacing(10);
    TextBlock target;
    target.Text(Name(device) + L" · 用户 " + std::to_wstring(user) + L"\n" + device.id + L"\n" +
                std::filesystem::path(path).filename().wstring());
    target.TextWrapping(TextWrapping::Wrap);
    content.Children().Append(target);
    TextBlock detail;
    detail.Text(reason.size() > 32768 ? reason.substr(0, 32768) + L"\n（后续输出已省略）" : reason);
    detail.TextWrapping(TextWrapping::Wrap);
    detail.IsTextSelectionEnabled(true);
    ScrollViewer scroll;
    scroll.MaxHeight(300);
    scroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
    scroll.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
    scroll.Content(detail);
    content.Children().Append(scroll);
    dialog.Content(content);
    try {
        co_await dialog.ShowAsync();
    } catch (...) {
        if (!closed)
            ShowError(reason);
    }
}
fire_and_forget ApkWindow::SetDefault() {
    auto lifetime = get_strong();
    auto ui = apartment_context();
    DefaultButton().IsEnabled(false);
    co_await resume_background();
    std::wstring error;
    bool ok = integration::RegisterApk(core::ExeDir(), error);
    if (ok)
        integration::OpenDefaults();
    co_await ui;
    if (closed)
        co_return;
    DefaultButton().IsEnabled(true);
    ShowError(ok ? L"已注册 APK 图标和打开方式。请在 Windows 默认应用中选择镜连。" : error);
}
} // namespace winrt::MirrorLink::implementation
