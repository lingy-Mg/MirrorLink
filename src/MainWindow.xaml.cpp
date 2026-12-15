#include "pch.h"
#include "MainWindow.xaml.h"
#include "MainWindow.g.cpp"
#include "Association.h"
#include "AdbDiagnostics.h"
#include "MirrorToolbar.h"
#include "Version.h"
#include "WindowTheme.h"
#include <microsoft.ui.xaml.window.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <optional>
#include <span>
namespace winrt::MirrorLink::implementation {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Windows::Foundation;
static TextBlock Text(std::wstring const &value, int size = 13) {
    TextBlock t;
    t.Text(value);
    t.FontSize(size);
    t.TextWrapping(TextWrapping::Wrap);
    return t;
}
static ContentDialog Dialog(FrameworkElement const &root, std::wstring const &title) {
    ContentDialog d;
    d.XamlRoot(root.XamlRoot());
    d.RequestedTheme(root.ActualTheme() == ElementTheme::Dark ? ElementTheme::Dark
                                                              : ElementTheme::Light);
    d.Title(box_value(title));
    d.CloseButtonText(L"取消");
    return d;
}
static std::optional<core::MainWindowSize> RestoredWindowSize(HWND hwnd) {
    WINDOWPLACEMENT placement{sizeof(placement)};
    auto dpi = GetDpiForWindow(hwnd);
    if (!dpi || !GetWindowPlacement(hwnd, &placement))
        return std::nullopt;
    auto const &rect = placement.rcNormalPosition;
    auto width = MulDiv(rect.right - rect.left, USER_DEFAULT_SCREEN_DPI, dpi);
    auto height = MulDiv(rect.bottom - rect.top, USER_DEFAULT_SCREEN_DPI, dpi);
    if (width <= 0 || height <= 0)
        return std::nullopt;
    return core::MainWindowSize{width, height};
}
MainWindow::MainWindow() { InitializeComponent(); }
void MainWindow::Attach(Window const &window, core::Settings config, core::MainWindowSize size) {
    settings = std::move(config);
    host = window;
    host.Title(L"镜连 · scrcpy");
    window.as<IWindowNative>()->get_WindowHandle(&hwnd);
    host.ExtendsContentIntoTitleBar(true);
    host.SetTitleBar(DragArea());
    MONITORINFO monitor{sizeof(monitor)};
    auto dpi = GetDpiForWindow(hwnd);
    if (dpi && GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
        auto const &area = monitor.rcWork;
        int availableWidth = area.right - area.left, availableHeight = area.bottom - area.top;
        auto pixels = [dpi](int preferred, int available) {
            auto limit = MulDiv(available, USER_DEFAULT_SCREEN_DPI, dpi);
            return std::min(available,
                            MulDiv(std::min(preferred, limit), dpi, USER_DEFAULT_SCREEN_DPI));
        };
        auto width = pixels(std::max(640, size.width), availableWidth);
        auto height = pixels(std::max(500, size.height), availableHeight);
        SetWindowPos(hwnd, nullptr, area.left + (availableWidth - width) / 2,
                     area.top + (availableHeight - height) / 2, width, height,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        auto presenter =
            host.AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>();
        if (presenter) {
            presenter.PreferredMinimumWidth(pixels(640, availableWidth));
            presenter.PreferredMinimumHeight(pixels(500, availableHeight));
        }
    }
    auto initialSize = RestoredWindowSize(hwnd);
    windowSizeClosing = host.AppWindow().Closing([this, initialSize](auto &&, auto const &args) {
        if (savingWindowSize) {
            args.Cancel(true);
            return;
        }
        auto size = RestoredWindowSize(hwnd);
        if (size && size != initialSize) {
            args.Cancel(true);
            SaveSizeAndClose(*size);
        }
    });
    ui::SetWindowIcon(hwnd);
    ApplyTheme();
    Root().ActualThemeChanged([this](auto &&, auto &&) {
        if (!closed)
            ui::SyncTitleBar(hwnd, host.AppWindow(), Root().ActualTheme());
    });
    AddButton().Click([this](auto &&, auto &&) { ConnectionDialog(); });
    AnnouncementButton().Click([this](auto &&, auto &&) { ShowAnnouncement(); });
    SettingsButton().Click([this](auto &&, auto &&) { ShowSettings(); });
    UpdateSearchIndicator();
    host.Closed([this](auto &&, auto &&) {
        closed = true;
        *backgroundStop = true;
        for (auto const &[id, toolbar] : toolbars)
            toolbar->Close();
        toolbars.clear();
        *cancel = true;
        *jobCancel = true;
        *wirelessCancel = true;
        *iconCancel = true;
        if (iconTimer)
            iconTimer.Stop();
        if (filterTimer)
            filterTimer.Stop();
        if (progressTimer)
            progressTimer.Stop();
        if (timer)
            timer.Stop();
        if (heartbeat)
            heartbeat.Stop();
        host = nullptr;
    });
    timer = DispatcherQueue().CreateTimer();
    timer.Interval(std::chrono::seconds(3));
    timer.Tick([this](auto &&, auto &&) {
        Refresh(settings.autoSearch && ++ticks % 5 == 0);
        if (settings.autoSearch && GetTickCount64() - lastScan >= 60000)
            AutoScan();
    });
    timer.Start();
    // Opt-in diagnostic timer measures dispatch responsiveness, not GPU frame
    // rate.
    if (std::wstring(GetCommandLineW()).find(L"--diagnostics") != std::wstring::npos) {
        core::AdbTiming::enabled = true;
        heartbeat = DispatcherQueue().CreateTimer();
        heartbeat.Interval(std::chrono::milliseconds(16));
        heartbeatLast = GetTickCount64();
        heartbeat.Tick([this](auto &&, auto &&) {
            auto now = GetTickCount64();
            auto gap = now - heartbeatLast;
            heartbeatLast = now;
            ++heartbeatSamples;
            heartbeatMax = std::max(heartbeatMax, gap);
            if (gap > 50)
                ++heartbeatOver50;
            if (heartbeatSamples % 60 == 0) {
                auto samples = heartbeatSamples, max = heartbeatMax, over = heartbeatOver50;
                std::thread([samples, max, over] {
                    std::ofstream f(std::filesystem::path(core::DataDir()) / L"ui-diagnostics.txt");
                    f << "UI dispatcher timer: 16 ms requested\nsamples=" << samples
                      << "\nmax_interval_ms=" << max << "\nintervals_over_50ms=" << over
                      << "\nNot a GPU frame-rate measurement.\n";
                    core::AdbTiming::Write(f);
                }).detach();
            }
        });
        heartbeat.Start();
        host.Closed([this](auto &&, auto &&) {
            auto samples = heartbeatSamples, max = heartbeatMax, over = heartbeatOver50;
            std::thread([samples, max, over] {
                std::ofstream f(std::filesystem::path(core::DataDir()) / L"ui-diagnostics.txt");
                f << "UI dispatcher timer: 16 ms requested\nsamples=" << samples
                  << "\nmax_interval_ms=" << max << "\nintervals_over_50ms=" << over
                  << "\nNot a GPU frame-rate measurement.\n";
                core::AdbTiming::Write(f);
            }).detach();
        });
    }
    Refresh(settings.autoSearch);
}
fire_and_forget MainWindow::SaveSizeAndClose(core::MainWindowSize size) {
    savingWindowSize = true;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    co_await resume_background();
    try {
        core::SaveMainWindowSize(size);
    } catch (...) {
    }
    co_await ui;
    if (!closed) {
        host.AppWindow().Closing(windowSizeClosing);
        host.Close();
    }
}
void MainWindow::ApplyTheme() {
    Root().RequestedTheme(settings.theme == 1   ? ElementTheme::Light
                          : settings.theme == 2 ? ElementTheme::Dark
                                                : ElementTheme::Default);
    ui::SyncTitleBar(hwnd, host.AppWindow(), Root().ActualTheme());
    for (auto const &[id, toolbar] : toolbars)
        toolbar->SetTheme(Root().RequestedTheme());
}
void MainWindow::Message(std::wstring const &text, InfoBarSeverity severity) {
    if (closed)
        return;
    if (!Notice())
        FindName(L"Notice");
    Notice().ActionButton(nullptr);
    Notice().Message(text.size() > 700 ? text.substr(0, 700) + L"…" : text);
    Notice().Severity(severity);
    Notice().IsOpen(true);
}
void MainWindow::PauseBackground() {
    *cancel = true;
    *backgroundStop = true;
    backgroundStop = std::make_shared<std::atomic_bool>(false);
}
void MainWindow::SetBusy(bool value, std::wstring const &text) {
    working = value;
    if (value)
        PauseBackground();
    if (!BusyRing())
        FindName(L"BusyRing");
    BusyRing().IsActive(value);
    BusyRing().Visibility(value ? Visibility::Visible : Visibility::Collapsed);
    Status().Text(text);
    AddButton().IsEnabled(!value);
    UpdateSearchIndicator();
}
void MainWindow::UpdateSearchIndicator() {
    bool active = settings.autoSearch && !working && !managerBusy && !closed;
    SearchLabel().Text(!settings.autoSearch ? L"局域网搜索已关闭"
                       : !active            ? L"局域网搜索已暂停"
                                            : L"正在搜索局域网");
}
void MainWindow::Remember(std::wstring const &endpoint) {
    auto ep = core::NormalizeEndpoint(endpoint);
    if (ep.empty())
        return;
    std::erase(settings.recent, ep);
    settings.recent.insert(settings.recent.begin(), ep);
    if (settings.recent.size() > 8)
        settings.recent.resize(8);
    Persist();
}
std::wstring MainWindow::DeviceName(core::Device const &d) {
    if (d.state == L"device" && !d.identityChecked)
        return d.name;
    auto known = d;
    history.Apply(known);
    return known.alias.empty() ? known.name : known.alias;
}
fire_and_forget MainWindow::Persist(bool saveSettings) {
    persistAgain = true;
    persistSettings |= saveSettings;
    if (persisting)
        co_return;
    persisting = true;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    do {
        persistAgain = false;
        auto writeSettings = persistSettings;
        persistSettings = false;
        auto snapshot = settings;
        auto known = history;
        co_await resume_background();
        if (writeSettings)
            core::SaveSettings(snapshot);
        auto saved = core::SaveDeviceHistory(known);
        co_await ui;
        if (!saved && !closed)
            Message(L"设备信息保存失败，请检查本地数据目录权限。", InfoBarSeverity::Warning);
    } while (persistAgain);
    persisting = false;
}
void MainWindow::UpdateDevices(std::vector<core::Device> next) {
    for (auto const &old : devices) {
        if (old.state != L"device")
            continue;
        auto current = std::find_if(next.begin(), next.end(), [&](auto const &d) {
            return d.state == L"device" && d.id == old.id && d.transportId == old.transportId &&
                   (d.model.empty() || d.model == old.model);
        });
        if (current == next.end()) {
            core::ForgetDevice(old.id);
            appCache.erase(old.id);
            std::erase_if(directoryCache,
                          [&](auto const &entry) { return entry.first.first == old.id; });
        } else if (!current->identityChecked && old.identityChecked) {
            current->serial = old.serial;
            current->identityChecked = true;
        }
    }
    devices = std::move(next);
    if (managerVisible) {
        auto current = std::find_if(devices.begin(), devices.end(), [&](auto const &d) {
            return d.id == managed.id && d.state == L"device";
        });
        bool connected = current != devices.end() && current->transportId == managed.transportId;
        if (managerOnline != connected) {
            managerOnline = connected;
            if (!connected) {
                CancelRead();
                StopIcons();
                directoryLoaded = 0;
            }
            ManagerStatus().Text(connected ? L"设备已重新连接，可刷新清单。"
                                 : current != devices.end()
                                     ? L"连接已更换，请返回设备页重新打开管理。"
                                     : L"设备已断开。");
            UpdateManagerButtons();
        }
    }
}
fire_and_forget MainWindow::Refresh(bool discover) {
    if (closed || refreshing || working || managerBusy)
        co_return;
    refreshing = true;
    auto lifetime = get_strong();
    auto config = settings;
    auto ui = apartment_context();
    auto initial = firstRefresh;
    auto stop = backgroundStop;
    auto reconnect = initial && config.autoReconnect && !config.recent.empty();
    firstRefresh = false;
    core::Result result;
    std::vector<core::Device> next;
    core::DeviceHistory known;
    bool loadHistory = !historyLoaded;
    co_await resume_background();
    try {
        if (loadHistory) {
            known = core::LoadDeviceHistory();
            for (auto const &ep : config.recent) {
                core::Device recent{ep, L"最近连接的设备", L"recent", ep, core::Transport::Ip};
                if (!known.Contains(recent)) {
                    recent.alias = core::Alias(ep);
                    if (!recent.alias.empty())
                        known.Remember(recent);
                }
            }
        }
        result = core::DeviceSnapshot(config, stop.get());
        if (result.ok())
            next = core::ParseDevices(result.text);
    } catch (...) {
        result.text = L"设备读取失败，请检查工具目录。";
        result.code = 1;
    }
    co_await ui;
    if (closed)
        co_return;
    refreshing = false;
    if (config.toolDir != settings.toolDir) {
        Refresh(discover);
        co_return;
    }
    if (!historyLoaded) {
        history = std::move(known);
        historyLoaded = true;
    }
    if (*stop) {
        if (initial)
            firstRefresh = true;
        if (!working && !managerBusy)
            Refresh(discover);
        co_return;
    }
    if (result.ok()) {
        UpdateDevices(std::move(next));
        auto online = [&](std::wstring const &id) {
            return std::any_of(devices.begin(), devices.end(), [&](auto const &device) {
                return device.id == id && device.state == L"device";
            });
        };
        for (auto const &[id, toolbar] : toolbars)
            toolbar->SetOnline(online(id));
        if (!lastError.empty()) {
            Notice().IsOpen(false);
            lastError.clear();
        }
        if (!working && !managerBusy)
            Status().Text(L"ADB 连接状态自动更新");
    } else {
        if (lastError != result.text) {
            Message(result.text, InfoBarSeverity::Error);
            lastError = result.text;
        }
        Status().Text(L"ADB 暂不可用");
    }
    for (auto it = sessions.begin(); it != sessions.end();) {
        if (!it->second->running()) {
            DWORD code{};
            GetExitCodeProcess(it->second->process, &code);
            if (code) {
                Message(L"投屏已结束，点击查看详情可检查原因。", InfoBarSeverity::Warning);
                auto log = it->second->log;
                Button details;
                details.Content(box_value(L"查看详情"));
                details.Click([this, log](auto &&, auto &&) { ShowLog(log); });
                Notice().ActionButton(details);
            }
            if (auto toolbar = toolbars.find(it->first); toolbar != toolbars.end()) {
                toolbar->second->Close();
                toolbars.erase(toolbar);
            }
            it = sessions.erase(it);
        } else
            ++it;
    }
    Render();
    ResolveIdentities();
    if (discover)
        Discover();
    if (reconnect && settings.autoReconnect)
        pendingReconnect = config.recent;
    if (!pendingReconnect.empty())
        ReconnectRecent();
    if (initial && settings.autoSearch)
        AutoScan();
}
void MainWindow::ResolveIdentities() {
    if (working || managerBusy || closed)
        return;
    for (auto const &d : devices) {
        if (checkingIdentity.size() >= 2 || closed)
            break;
        if (d.state == L"device" && !d.identityChecked && checkingIdentity.insert(d.id).second)
            ResolveIdentity(d);
    }
}
fire_and_forget MainWindow::ResolveIdentity(core::Device device) {
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto config = settings;
    auto stop = backgroundStop;
    co_await resume_background();
    try {
        auto serial = core::Shell(config, device.id, L"getprop ro.serialno", 1800, stop.get());
        auto start = serial.text.find_first_not_of(L" \t\r\n");
        if (serial.ok() && start != std::wstring::npos)
            device.serial =
                serial.text.substr(start, serial.text.find_last_not_of(L" \t\r\n") - start + 1);
        if (!*stop)
            device.alias = core::Alias(device.id);
    } catch (...) {
    }
    co_await ui;
    checkingIdentity.erase(device.id);
    if (closed || *stop)
        co_return;
    auto current = std::find_if(devices.begin(), devices.end(), [&](auto const &d) {
        return d.id == device.id && d.state == L"device" && d.model == device.model &&
               d.transportId == device.transportId && !d.identityChecked;
    });
    if (config.toolDir == settings.toolDir && current != devices.end()) {
        current->serial = std::move(device.serial);
        current->identityChecked = true;
        if (!history.Contains(*current))
            current->alias = std::move(device.alias);
        if (history.Remember(*current))
            Persist(false);
        history.Apply(*current);
        if (auto row = rows.find(current->id); row != rows.end())
            *row->second.data = *current;
        if (managerVisible && managed.id == current->id &&
            managed.transportId == current->transportId) {
            managed = *current;
            ManagerTitle().Text(DeviceName(managed));
        }
        Render();
    }
    ResolveIdentities();
}
fire_and_forget MainWindow::Discover() {
    if (discovering || closed || !settings.autoSearch || managerBusy || working)
        co_return;
    discovering = true;
    auto stop = backgroundStop;
    auto lifetime = get_strong();
    auto config = settings;
    auto ui = apartment_context();
    co_await resume_background();
    auto result = core::AdbHost(config, core::HostOperation::Mdns, {}, 4000, stop.get());
    auto found = core::ParseMdns(result.text);
    auto networks = !*stop && !found.empty() ? core::Networks() : std::vector<core::Network>{};
    std::erase_if(found,
                  [&](auto const &d) { return !core::AllowedEndpoint(d.endpoint, networks); });
    co_await ui;
    discovering = false;
    if (closed || *stop || !settings.autoSearch || config.toolDir != settings.toolDir)
        co_return;
    if (result.ok()) {
        discovered = std::move(found);
        Render();
    }
}
fire_and_forget MainWindow::ReconnectRecent() {
    if (reconnecting || working || managerBusy || closed || !settings.autoReconnect)
        co_return;
    reconnecting = true;
    auto lifetime = get_strong();
    auto config = settings;
    auto stop = backgroundStop;
    auto ui = apartment_context();
    while (!closed && !*stop && !pendingReconnect.empty()) {
        auto ep = pendingReconnect.front();
        pendingReconnect.erase(pendingReconnect.begin());
        if (std::any_of(devices.begin(), devices.end(),
                        [&](auto const &d) { return d.id == ep && d.state == L"device"; }))
            continue;
        co_await resume_background();
        core::AdbHost(config, core::HostOperation::Connect, ep, 1800, stop.get());
        co_await ui;
    }
    reconnecting = false;
    if (!closed && !*stop)
        Refresh();
}
UIElement MainWindow::Card(core::Device const &d) {
    auto key = d.id;
    auto &row = rows[key];
    bool created = !row.element;
    if (created) {
        row.element = Root()
                          .Resources()
                          .Lookup(box_value(L"DeviceCardTemplate"))
                          .as<DataTemplate>()
                          .LoadContent()
                          .as<FrameworkElement>();
        row.element.Tag(box_value(key));
        row.data = std::make_shared<core::Device>(d);
    }
    *row.data = d;
    auto card = row.element;
    auto transport = core::TransportLabel(d.transport);
    auto name = DeviceName(d);
    auto presentation =
        d.state + d.endpoint + transport + name + (sessions.count(d.id) ? L"running" : L"");
    if (!created && presentation == row.presentation)
        return card;
    row.presentation = presentation;
    auto resources = Application::Current().Resources();
    auto style = [&](wchar_t const *key) {
        return resources.Lookup(box_value(hstring{key})).as<Microsoft::UI::Xaml::Style>();
    };
    card.FindName(L"Name").as<TextBlock>().Text(name);
    card.FindName(L"TransportIcon").as<FontIcon>().Glyph(ui::TransportGlyph(d.transport));
    card.FindName(L"TransportLabel").as<TextBlock>().Text(transport);
    auto identifier = card.FindName(L"ConnectionIdentifier").as<TextBlock>();
    auto const &address = d.endpoint.empty() ? d.id : d.endpoint;
    identifier.Text(address);
    ToolTipService::SetToolTip(identifier, box_value(address));
    bool showMonitor = d.transport == core::Transport::Emulator ||
                       d.category.find(L"电视") != d.category.npos ||
                       d.model.find(L"TV") != d.model.npos;
    bool online = d.state == L"device", running = sessions.count(d.id) && sessions[d.id]->running();
    bool found = d.state == L"discovered" || d.pairing;
    bool recent = d.state == L"recent";
    bool attention = d.state == L"offline" || d.state == L"unauthorized";
    auto icon = card.FindName(L"Icon").as<FontIcon>();
    icon.Glyph(showMonitor ? L"\uE7F4" : L"\uE8EA");
    icon.Style(style(online ? L"ConnectedGlyphStyle" : L"DeviceGlyphStyle"));
    std::wstring state = running                      ? L"正在投屏"
                         : online                     ? L"可投屏"
                         : d.state == L"unauthorized" ? L"等待手机授权"
                         : d.state == L"offline"      ? L"设备离线"
                         : d.pairing                  ? L"需要配对"
                         : recent                     ? L"状态待确认"
                                                      : L"尚未连接";
    auto stateLabel = card.FindName(L"State").as<TextBlock>();
    stateLabel.Text(state);
    stateLabel.Style(style(found       ? L"DiscoveredStateStyle"
                           : attention ? L"AttentionStateStyle"
                                       : L"DeviceStateStyle"));
    auto dot = card.FindName(L"Dot").as<Shapes::Ellipse>();
    dot.Style(style(online      ? L"ConnectedDotStyle"
                    : found     ? L"DiscoveredDotStyle"
                    : attention ? L"AttentionDotStyle"
                                : L"DeviceDotStyle"));
    ToolTipService::SetToolTip(card.FindName(L"Name").as<DependencyObject>(),
                               box_value(d.model.empty() ? d.name : d.model + L"\n" + d.modelNote));
    auto manage = card.FindName(L"Manage").as<Button>();
    manage.Visibility(online ? Visibility::Visible : Visibility::Collapsed);
    Automation::AutomationProperties::SetName(manage, name + L" · 管理");
    if (created)
        manage.Click([this, data = row.data](auto &&, auto &&) {
            if (!working && data->state == L"device")
                OpenManager(*data);
        });
    auto action = card.FindName(L"Action").as<Button>();
    action.Content(box_value(running                      ? L"查看窗口"
                             : online                     ? L"投屏"
                             : d.state == L"unauthorized" ? L"授权提示"
                             : d.pairing                  ? L"配对"
                                                          : L"连接"));
    if (online && !running)
        action.Style(style(L"CastButtonStyle"));
    else
        action.ClearValue(FrameworkElement::StyleProperty());
    Automation::AutomationProperties::SetName(action, name + L" · " + transport + L" · " +
                                                          address + L" · " +
                                                          unbox_value<hstring>(action.Content()));
    if (created)
        action.Click([this, data = row.data](auto &&, auto &&) {
            auto d = *data;
            if (working) {
                Message(L"正在处理连接，请稍候。 ");
                return;
            }
            if (d.state == L"device")
                Mirror(d);
            else if (d.state == L"unauthorized")
                ShowDetails(L"等待手机授权",
                            L"请解锁手机，在手机上允许 USB 调试，然后等待列表更新。");
            else if (d.pairing)
                ConnectionDialog(true, d.endpoint);
            else if (!d.endpoint.empty())
                ConnectDevice(d.endpoint);
            else
                Refresh(true);
        });
    auto more = card.FindName(L"More").as<Button>();
    if (created) {
        MenuFlyout menu;
        menu.Opening([this, data = row.data](auto const &sender, auto &&) {
            FillDeviceMenu(sender.template as<MenuFlyout>(), *data);
        });
        more.Flyout(menu);
    }
    Automation::AutomationProperties::SetName(more, name + L" · 更多操作");
    return card;
}
void MainWindow::FillDeviceMenu(MenuFlyout const &menu, core::Device const &d) {
    menu.Items().Clear();
    auto transport = core::TransportLabel(d.transport);
    bool online = d.state == L"device", running = sessions.count(d.id) && sessions[d.id]->running();
    bool recent = d.state == L"recent";
    auto item = [&](std::wstring text, auto handler) {
        MenuFlyoutItem i;
        i.Text(text);
        i.Click(handler);
        menu.Items().Append(i);
    };
    if (online)
        item(L"打开 ADB 终端", [this, d](auto &&, auto &&) { Terminal(d); });
    if (online && running) {
        if (auto toolbar = toolbars.find(d.id); toolbar != toolbars.end()) {
            using Action = MirrorToolbar::Action;
            MenuFlyoutSubItem controls;
            controls.Text(L"投屏控制");
            std::weak_ptr<MirrorToolbar> weak = toolbar->second;
            for (auto [action, label] : {std::pair{Action::Back, L"返回"},
                                        std::pair{Action::Home, L"主页"},
                                        std::pair{Action::Recent, L"最近任务"},
                                        std::pair{Action::VolumeUp, L"增大音量"},
                                        std::pair{Action::VolumeDown, L"减小音量"},
                                        std::pair{Action::Pin, L"切换置顶"}}) {
                MenuFlyoutItem control;
                control.Text(label);
                control.Click([weak, action](auto &&, auto &&) {
                    if (auto current = weak.lock())
                        current->Invoke(action);
                });
                controls.Items().Append(control);
            }
            menu.Items().Append(controls);
        }
    }
    if (online && d.transport == core::Transport::Usb)
        item(L"转为无线", [this, d](auto &&, auto &&) { Wireless(d); });
    item(L"修改备注", [this, d](auto &&, auto &&) { Rename(d); });
    if (!d.endpoint.empty() && (online || d.state == L"offline"))
        item(L"断开网络连接", [this, d](auto &&, auto &&) { Disconnect(d); });
    if (!d.endpoint.empty() && !d.pairing && !online)
        item(L"使用配对码…", [this](auto &&, auto &&) { ConnectionDialog(true); });
    if (recent)
        item(L"移除最近记录", [this, d](auto &&, auto &&) {
            std::erase(settings.recent, d.endpoint);
            Persist();
            signature.clear();
            Render();
        });
    item(L"设备信息", [this, d, transport](auto &&, auto &&) {
        ShowDetails(
            L"设备信息",
            L"设备：" + DeviceName(d) + L"\n连接：" + transport + L"\n标识：" + d.id + L"\n地址：" +
                d.endpoint + L"\n状态：" + d.state + L"\n原始型号：" + d.model + L"\n\n" +
                d.modelNote +
                (d.remembered ? L"\n\n名称与型号来自上次连接记录，当前身份尚未验证。" : L""));
    });
}
void MainWindow::Render() {
    for (auto *list : {&devices, &discovered, &scanned})
        for (auto &device : *list)
            if (device.state != L"device" || device.identityChecked)
                history.Apply(device);
    std::vector<core::Device> nearby;
    auto exists = [&](core::Device const &n) {
        auto match = [&](core::Device const &d) {
            return d.id == n.id || (!d.endpoint.empty() && d.endpoint == n.endpoint) ||
                   d.id.rfind(n.id + L".", 0) == 0;
        };
        return std::any_of(devices.begin(), devices.end(), match) ||
               std::any_of(nearby.begin(), nearby.end(), match);
    };
    for (auto const &n : discovered)
        if (!exists(n))
            nearby.push_back(n);
    for (auto const &n : scanned)
        if (!exists(n))
            nearby.push_back(n);
    auto discoveredCount = nearby.size();
    for (auto const &ep : settings.recent) {
        core::Device d{ep, L"最近连接的设备", L"recent", ep, core::Transport::Ip};
        history.Apply(d);
        if (!exists(d))
            nearby.push_back(d);
    }
    std::wstring next = L"|";
    for (auto const &d : devices) {
        next += d.id + d.state + d.transportId + d.model + d.endpoint +
                core::TransportLabel(d.transport) + DeviceName(d) +
                (sessions.count(d.id) ? L"running" : L"");
    }
    for (auto const &d : nearby)
        next += d.id + d.state + d.endpoint + core::TransportLabel(d.transport) + DeviceName(d);
    std::span<core::Device const> entries{nearby};
    auto found = entries.first(discoveredCount);
    auto recent = entries.subspan(discoveredCount);
    if (next == signature)
        return;
    signature = next;
    std::vector<core::Device> connected, attention;
    for (auto const &d : devices)
        (d.state == L"device" ? connected : attention).push_back(d);
    struct Group {
        StackPanel section, list;
        TextBlock count;
        std::span<core::Device const> devices;
    };
    Group groups[]{
        {ConnectedSection(), ConnectedList(), ConnectedCount(), connected},
        {AttentionSection(), AttentionList(), AttentionCount(), attention},
        {DiscoveredSection(), DiscoveredList(), DiscoveredCount(), found},
        {RecentSection(), RecentList(), RecentCount(), recent},
    };
    // Keep existing XAML objects alive: polling never clears or recreates the
    // list.
    auto prune = [](StackPanel panel, std::span<core::Device const> desired) {
        auto children = panel.Children();
        for (int i = (int)children.Size() - 1; i >= 0; --i) {
            auto id = unbox_value<hstring>(children.GetAt(i).as<FrameworkElement>().Tag());
            if (std::none_of(desired.begin(), desired.end(),
                             [&](auto const &d) { return d.id == id; }))
                children.RemoveAt(i);
        }
    };
    for (auto const &group : groups)
        prune(group.list, group.devices);
    auto reconcile = [&](StackPanel panel, std::span<core::Device const> desired) {
        auto children = panel.Children();
        for (uint32_t i = 0; i < desired.size(); ++i) {
            auto element = Card(desired[i]);
            auto border = element.as<Border>();
            double bottom = i + 1 < desired.size() ? 1 : 0;
            if (border.BorderThickness().Bottom != bottom)
                border.BorderThickness(Thickness{0, 0, 0, bottom});
            if (i < children.Size() && children.GetAt(i) == element)
                continue;
            uint32_t old{};
            if (children.IndexOf(element, old))
                children.RemoveAt(old);
            children.InsertAt(i, element);
        }
    };
    for (auto const &group : groups) {
        reconcile(group.list, group.devices);
        group.section.Visibility(group.devices.empty() ? Visibility::Collapsed : Visibility::Visible);
        group.count.Text(std::to_wstring(group.devices.size()));
    }
    std::erase_if(rows, [&](auto const &pair) {
        auto matches = [&](auto const &d) { return d.id == pair.first; };
        return std::none_of(devices.begin(), devices.end(), matches) &&
               std::none_of(nearby.begin(), nearby.end(), matches);
    });
    bool empty = devices.empty() && nearby.empty();
    if (empty && !EmptyState()) {
        FindName(L"EmptyState");
        EmptyConnect().Click([this](auto &&, auto &&) { ConnectionDialog(); });
    }
    if (EmptyState())
        EmptyState().Visibility(empty ? Visibility::Visible : Visibility::Collapsed);
}
fire_and_forget MainWindow::ConnectDevice(std::wstring endpoint) {
    if (working)
        co_return;
    endpoint = core::NormalizeEndpoint(endpoint);
    if (endpoint.empty()) {
        Message(L"请输入有效的 IP 或主机名及端口，例如 192.168.1.20:5555。",
                InfoBarSeverity::Warning);
        co_return;
    }
    auto lifetime = get_strong();
    auto config = settings;
    auto ui = apartment_context();
    SetBusy(true, L"正在连接 " + endpoint);
    if (Notice())
        Notice().IsOpen(false);
    co_await resume_background();
    auto result = core::AdbHost(config, core::HostOperation::Connect, endpoint, 10000);
    auto list = core::DeviceSnapshot(config);
    auto next = core::ParseDevices(list.text);
    co_await ui;
    if (closed)
        co_return;
    SetBusy(false, L"连接操作已完成");
    auto match = std::find_if(next.begin(), next.end(), [&](auto const &d) {
        return d.id == endpoint && d.state == L"device";
    });
    if (match != next.end()) {
        Remember(endpoint);
        Message(L"连接成功，现在可以投屏。", InfoBarSeverity::Success);
    } else
        Message(L"尚未连接成功。请检查设备的 ADB 调试设置和连接端口。\n" + result.text,
                InfoBarSeverity::Warning);
    UpdateDevices(std::move(next));
    signature.clear();
    Render();
    ResolveIdentities();
}
fire_and_forget MainWindow::ConnectionDialog(bool pair, std::wstring endpoint) {
    if (dialogOpen || working)
        co_return;
    dialogOpen = true;
    auto lifetime = get_strong();
    auto d = Dialog(Root(), L"连接无线设备");
    d.PrimaryButtonText(pair ? L"配对并连接" : L"连接");
    d.DefaultButton(ContentDialogButton::Primary);
    StackPanel panel;
    panel.Spacing(14);
    RadioButtons mode;
    mode.MaxColumns(2);
    auto tabStyle = Application::Current()
                        .Resources()
                        .Lookup(box_value(L"TabButtonStyle"))
                        .as<Microsoft::UI::Xaml::Style>();
    for (auto text : {L"直接连接", L"配对码"}) {
        RadioButton tab;
        tab.Content(box_value(hstring{text}));
        tab.Style(tabStyle);
        mode.Items().Append(tab);
    }
    mode.SelectedIndex(pair ? 1 : 0);
    Automation::AutomationProperties::SetName(mode, L"连接方式");
    panel.Children().Append(mode);
    auto hint = Text(pair ? L"手机 → 开发者选项 → 无线调试 → 使用配对码配对设备。"
                          : L"输入设备的连接地址。传统 ADB 默认端口为 5555。",
                     12);
    panel.Children().Append(hint);
    TextBox address;
    address.Header(box_value(pair ? L"配对地址（IP:配对端口）" : L"连接地址（IP:端口）"));
    address.PlaceholderText(L"192.168.1.20:5555");
    address.Text(endpoint);
    panel.Children().Append(address);
    PasswordBox code;
    code.Header(box_value(L"6 位配对码"));
    code.MaxLength(6);
    code.PasswordRevealMode(PasswordRevealMode::Hidden);
    code.PlaceholderText(L"输入手机上显示的 6 位数字");
    code.Visibility(pair ? Visibility::Visible : Visibility::Collapsed);
    panel.Children().Append(code);
    TextBox connectAddress;
    connectAddress.Header(box_value(L"连接地址（可选，配对端口与连接端口不同）"));
    connectAddress.PlaceholderText(L"在“无线调试”主页面查看");
    connectAddress.Visibility(pair ? Visibility::Visible : Visibility::Collapsed);
    panel.Children().Append(connectAddress);
    auto warning = Text(L"", 12);
    warning.Style(Application::Current()
                      .Resources()
                      .Lookup(box_value(L"AttentionStateStyle"))
                      .as<Microsoft::UI::Xaml::Style>());
    panel.Children().Append(warning);
    auto modeToken = mode.SelectionChanged([=](auto &&, auto &&) {
        bool p = mode.SelectedIndex() == 1;
        code.Visibility(p ? Visibility::Visible : Visibility::Collapsed);
        connectAddress.Visibility(p ? Visibility::Visible : Visibility::Collapsed);
        address.Header(box_value(p ? L"配对地址（IP:配对端口）" : L"连接地址（IP:端口）"));
        d.PrimaryButtonText(p ? L"配对并连接" : L"连接");
        hint.Text(p ? L"手机 → 开发者选项 → 无线调试 → 使用配对码配对设备。"
                    : L"输入设备的连接地址。传统 ADB 默认端口为 5555。");
        warning.Text(L"");
    });
    d.Content(panel);
    d.PrimaryButtonClick([=](auto &&, ContentDialogButtonClickEventArgs const &e) {
        std::wstring entered(address.Text());
        auto ep = core::NormalizeEndpoint(entered);
        bool valid = !ep.empty();
        bool pairing = mode.SelectedIndex() == 1;
        if (pairing) {
            std::wstring pin(code.Password());
            valid = valid && entered.find(L':') != entered.npos && pin.size() == 6 &&
                    std::all_of(pin.begin(), pin.end(),
                                [](auto c) { return c >= L'0' && c <= L'9'; }) &&
                    (connectAddress.Text().empty() ||
                     !core::NormalizeEndpoint(std::wstring(connectAddress.Text())).empty());
            std::fill(pin.begin(), pin.end(), L'\0');
        }
        if (!valid) {
            e.Cancel(true);
            warning.Text(pairing ? L"请检查配对地址、端口和 6 位数字配对码。"
                                 : L"请输入有效的 IP 或主机名及端口。");
        }
    });
    auto choice = co_await d.ShowAsync();
    mode.SelectionChanged(modeToken);
    dialogOpen = false;
    if (choice != ContentDialogResult::Primary || closed) {
        code.Password(L"");
        co_return;
    }
    if (mode.SelectedIndex() != 1) {
        code.Password(L"");
        ConnectDevice(std::wstring(address.Text()));
        co_return;
    }
    auto ep = core::NormalizeEndpoint(std::wstring(address.Text()));
    auto connection = core::NormalizeEndpoint(std::wstring(connectAddress.Text()));
    std::wstring pin(code.Password());
    code.Password(L"");
    auto config = settings;
    auto ui = apartment_context();
    SetBusy(true, L"正在配对设备…");
    co_await resume_background();
    auto adb = core::Tool(config, L"adb.exe");
    auto result = core::Run(adb, {L"pair", ep, pin}, 15000);
    std::fill(pin.begin(), pin.end(), L'\0');
    if (result.ok() && connection.empty()) {
        auto m = core::ParseMdns(core::AdbHost(config, core::HostOperation::Mdns, {}, 8000).text);
        auto host = ep.substr(0, ep.rfind(L':'));
        for (auto const &n : m)
            if (!n.pairing && n.endpoint.substr(0, n.endpoint.rfind(L':')) == host) {
                connection = n.endpoint;
                break;
            }
    }
    co_await ui;
    if (closed)
        co_return;
    SetBusy(false, L"配对操作已完成");
    if (result.ok() && result.text.find(L"Successfully paired") != result.text.npos) {
        if (!connection.empty())
            ConnectDevice(connection);
        else {
            Message(L"配对成功。等待自动发现，或输入无线调试主页面的连接地址。",
                    InfoBarSeverity::Success);
            Refresh(true);
        }
    } else
        Message(L"配对失败，请重新获取配对码，并使用配对端口。\n" + result.text,
                InfoBarSeverity::Error);
}
fire_and_forget MainWindow::Rename(core::Device device) {
    if (dialogOpen)
        co_return;
    dialogOpen = true;
    auto lifetime = get_strong();
    auto d = Dialog(Root(), L"设备备注");
    d.PrimaryButtonText(L"保存");
    TextBox name;
    name.PlaceholderText(device.name);
    auto known = device;
    history.Apply(known);
    name.Text(known.alias);
    name.MaxLength(40);
    d.Content(name);
    auto r = co_await d.ShowAsync();
    dialogOpen = false;
    if (r == ContentDialogResult::Primary) {
        std::wstring value(name.Text());
        history.Rename(device, value);
        signature.clear();
        Render();
        Persist();
    }
}
fire_and_forget MainWindow::ShowAnnouncement() {
    if (closed || dialogOpen)
        co_return;
    auto lifetime = get_strong();
    dialogOpen = true;
    try {
        auto dialog = Dialog(Root(), L"镜连公告");
        dialog.CloseButtonText(L"关闭");
        auto content = Root()
                           .Resources()
                           .Lookup(box_value(L"AnnouncementTemplate"))
                           .as<DataTemplate>()
                           .LoadContent()
                           .as<FrameworkElement>();
        auto number = content.FindName(L"GroupNumber").as<TextBlock>().Text();
        auto status = content.FindName(L"CopyStatus").as<TextBlock>();
        auto copy = content.FindName(L"CopyGroupNumber").as<Button>();
        auto token = copy.Click([number, status](auto &&, auto &&) {
            using namespace Windows::ApplicationModel::DataTransfer;
            try {
                DataPackage data;
                data.SetText(number);
                Clipboard::SetContent(data);
                status.Text(L"群号已复制");
            } catch (hresult_error const &) {
                status.Text(L"复制失败，请选中群号手动复制");
            }
            status.Visibility(Visibility::Visible);
        });
        dialog.Content(content);
        co_await dialog.ShowAsync();
        copy.Click(token);
    } catch (hresult_error const &) {
        Message(L"暂时无法显示公告，请稍后重试。", InfoBarSeverity::Warning);
    }
    dialogOpen = false;
}
fire_and_forget MainWindow::ShowDetails(std::wstring title, std::wstring message) {
    if (dialogOpen)
        co_return;
    dialogOpen = true;
    auto lifetime = get_strong();
    auto d = Dialog(Root(), title);
    d.CloseButtonText(L"关闭");
    TextBox t;
    t.Text(message);
    t.IsReadOnly(true);
    t.AcceptsReturn(true);
    t.TextWrapping(TextWrapping::Wrap);
    t.MaxHeight(330);
    t.MinWidth(360);
    d.Content(t);
    co_await d.ShowAsync();
    dialogOpen = false;
}
fire_and_forget MainWindow::ShowLog(std::wstring path) {
    auto lifetime = get_strong();
    auto ui = apartment_context();
    co_await resume_background();
    auto log = core::ReadLog(path);
    co_await ui;
    if (!closed)
        ShowDetails(L"投屏日志", log);
}
void MainWindow::SetupSettings() {
    FindName(L"SettingsPane");
    SettingsVersion().Text(L"镜连 " MIRRORLINK_VERSION_W);
    SettingsBack().Click([this](auto &&, auto &&) { LeaveSettings(); });
    SettingsCancel().Click([this](auto &&, auto &&) {
        ResetSettingsDraft();
        HideSettings();
    });
    SettingsSave().Click([this](auto &&, auto &&) { ApplySettings(); });
    SetApkAssociation().Click([this](auto &&, auto &&) { AssociateApk(); });
    ClearApkAssociation().Click([this](auto &&, auto &&) { AssociateApk(true); });
}
void MainWindow::ResetSettingsDraft() {
    ThemeChoices().SelectedIndex(settings.theme);
    QualityChoice().SelectedIndex(settings.quality);
    SearchSetting().IsOn(settings.autoSearch);
    ReconnectSetting().IsOn(settings.autoReconnect);
    ToolFolderSetting().Text(settings.toolDir);
    SettingsStatus().Text(L"");
}
void MainWindow::ShowSettings() {
    if (dialogOpen || managerVisible)
        return;
    if (!SettingsPane())
        SetupSettings();
    ResetSettingsDraft();
    ToolsSetting().IsExpanded(false);
    DevicePane().Visibility(Visibility::Collapsed);
    DeviceFooter().Visibility(Visibility::Collapsed);
    SettingsPane().Visibility(Visibility::Visible);
    SettingsScroll().ChangeView(nullptr, 0.0, nullptr, true);
    SettingsBack().Focus(FocusState::Programmatic);
}
void MainWindow::HideSettings() {
    SettingsPane().Visibility(Visibility::Collapsed);
    DevicePane().Visibility(Visibility::Visible);
    DeviceFooter().Visibility(Visibility::Visible);
    SettingsButton().Focus(FocusState::Programmatic);
}
fire_and_forget MainWindow::LeaveSettings() {
    if (settingsSaving || dialogOpen)
        co_return;
    if (ThemeChoices().SelectedIndex() == settings.theme &&
        QualityChoice().SelectedIndex() == settings.quality &&
        SearchSetting().IsOn() == settings.autoSearch &&
        ReconnectSetting().IsOn() == settings.autoReconnect &&
        ToolFolderSetting().Text() == settings.toolDir) {
        HideSettings();
        co_return;
    }
    auto lifetime = get_strong();
    auto d = Dialog(Root(), L"保存设置更改？");
    d.PrimaryButtonText(L"保存");
    d.SecondaryButtonText(L"放弃");
    d.DefaultButton(ContentDialogButton::Close);
    dialogOpen = true;
    auto result = co_await d.ShowAsync();
    dialogOpen = false;
    if (closed)
        co_return;
    if (result == ContentDialogResult::Primary)
        ApplySettings(true);
    else if (result == ContentDialogResult::Secondary)
        HideSettings();
}
fire_and_forget MainWindow::ApplySettings(bool leave) {
    if (settingsSaving || settingsAssociating || dialogOpen)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto draft = settings;
    draft.theme = ThemeChoices().SelectedIndex();
    draft.quality = QualityChoice().SelectedIndex();
    draft.autoSearch = SearchSetting().IsOn();
    draft.autoReconnect = ReconnectSetting().IsOn();
    draft.toolDir = ToolFolderSetting().Text();
    if (draft.toolDir != settings.toolDir && !draft.toolDir.empty()) {
        settingsSaving = true;
        SettingsScroll().IsEnabled(false);
        for (auto const &control : {SettingsBack(), SettingsCancel(), SettingsSave()})
            control.IsEnabled(false);
        SettingsStatus().Text(L"正在检查工具目录…");
        co_await resume_background();
        bool valid = false;
        try {
            auto path = std::filesystem::path(draft.toolDir);
            std::error_code error;
            valid = std::filesystem::is_regular_file(path / L"adb.exe", error) &&
                    std::filesystem::is_regular_file(path / L"scrcpy.exe", error) &&
                    std::filesystem::is_regular_file(path / L"scrcpy-server", error);
        } catch (...) {
        }
        co_await ui;
        if (closed)
            co_return;
        settingsSaving = false;
        SettingsScroll().IsEnabled(true);
        for (auto const &control : {SettingsBack(), SettingsCancel(), SettingsSave()})
            control.IsEnabled(true);
        if (!valid) {
            ToolsSetting().IsExpanded(true);
            SettingsStatus().Text(L"所选目录缺少工具文件，请检查路径。");
            ToolFolderSetting().StartBringIntoView();
            ToolFolderSetting().Focus(FocusState::Programmatic);
            co_return;
        }
    }
    const bool changedDiscovery = settings.autoSearch != draft.autoSearch;
    const bool changedTools = settings.toolDir != draft.toolDir;
    settings.theme = draft.theme;
    settings.quality = draft.quality;
    settings.autoSearch = draft.autoSearch;
    settings.autoReconnect = draft.autoReconnect;
    if (!settings.autoReconnect || changedTools)
        pendingReconnect.clear();
    settings.toolDir = std::move(draft.toolDir);
    Persist();
    ApplyTheme();
    if (changedDiscovery || changedTools) {
        PauseBackground();
        if (changedTools) {
            for (auto const &device : devices)
                core::ForgetDevice(device.id);
            appCache.clear();
            directoryCache.clear();
        }
        if (!settings.autoSearch) {
            *cancel = true;
            discovered.clear();
            scanned.clear();
        } else {
            lastScan = 0;
            AutoScan();
        }
        UpdateSearchIndicator();
        signature.clear();
        Render();
        Refresh(settings.autoSearch);
    }
    SettingsStatus().Text(L"已保存设置");
    if (leave)
        HideSettings();
    else
        SettingsSave().Focus(FocusState::Programmatic);
}
fire_and_forget MainWindow::AssociateApk(bool remove) {
    if (settingsSaving || settingsAssociating || dialogOpen)
        co_return;
    auto lifetime = get_strong();
    if (!co_await Confirm(remove ? L"移除 APK 关联" : L"设为 APK 默认程序",
                          remove ? L"立即移除当前目录注册的 APK 关联。"
                                 : L"立即注册当前目录的 APK 打开方式和图标。请在 Windows 默认应用中选择镜连。"))
        co_return;
    if (closed)
        co_return;
    settingsAssociating = true;
    SetApkAssociation().IsEnabled(false);
    ApkAssociationMore().IsEnabled(false);
    auto ui = apartment_context();
    co_await resume_background();
    std::wstring error;
    bool ok = false;
    try {
        ok = remove ? integration::UnregisterApk(core::ExeDir(), error)
                    : integration::RegisterApk(core::ExeDir(), error);
        if (ok && !remove && !integration::OpenDefaults())
            error = L"已注册关联。请在 Windows 默认应用中搜索 .apk 并选择镜连。";
    } catch (...) {
        error = L"无法更新 APK 关联。";
    }
    co_await ui;
    if (closed)
        co_return;
    settingsAssociating = false;
    SetApkAssociation().IsEnabled(!settingsSaving);
    ApkAssociationMore().IsEnabled(!settingsSaving);
    auto status = !error.empty() ? error
                  : !ok          ? L"无法更新 APK 关联。"
                  : remove       ? L"已移除当前目录的 APK 关联。"
                                 : L"已注册 APK 关联，请在 Windows 默认应用中选择镜连。";
    if (SettingsPane().Visibility() == Visibility::Visible)
        SettingsStatus().Text(status);
    else
        Message(status, ok ? InfoBarSeverity::Informational : InfoBarSeverity::Error);
}
fire_and_forget MainWindow::AutoScan() {
    if (closed || scanning || working || managerBusy || !settings.autoSearch)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto token = cancel;
    scanning = true;
    *token = false;
    lastScan = GetTickCount64();
    auto round = scanRound++;
    auto existing = devices;
    std::vector<core::Device> found;
    std::mutex mutex;
    co_await resume_background();
    auto networks = core::Networks();
    auto visited = networks;
    for (auto const &n : networks)
        if (n.lanMask < n.mask) {
            auto blocks = (~n.lanMask >> 8) + 1;
            auto local = (n.address & n.mask) - (n.address & n.lanMask);
            auto block = round % (blocks - 1);
            if (block >= local / 256)
                ++block;
            auto other = n;
            other.scanBase = (n.address & n.lanMask) + block * 256;
            visited.push_back(other);
        }
    for (auto const &network : visited) {
        if (*token)
            break;
        core::Scan(
            network, *token,
            [&](auto device) {
                std::lock_guard guard(mutex);
                found.push_back(std::move(device));
            },
            [](int, int) {}, existing);
    }
    co_await ui;
    scanning = false;
    if (closed || *token || !settings.autoSearch)
        co_return;
    std::erase_if(scanned, [&](auto const &d) {
        if (!core::AllowedEndpoint(d.endpoint, networks))
            return true;
        for (auto n : visited) {
            n.lanMask = n.mask;
            n.address = n.scanBase ? n.scanBase : (n.address & n.mask);
            if (core::AllowedEndpoint(d.endpoint, {n}))
                return true;
        }
        return false;
    });
    scanned.insert(scanned.end(), found.begin(), found.end());
    Render();
}
fire_and_forget MainWindow::Mirror(core::Device device) {
    auto it = sessions.find(device.id);
    if (it != sessions.end() && it->second->running()) {
        core::Focus(it->second->pid);
        co_return;
    }
    if (working)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto config = settings;
    auto name = DeviceName(device);
    SetBusy(true, L"正在启动投屏…");
    std::wstring error;
    co_await resume_background();
    auto session = core::Launch(config, device.id, name, error);
    co_await ui;
    if (closed)
        co_return;
    SetBusy(false, session && session->running() ? L"投屏已启动" : L"投屏启动失败");
    if (!session) {
        Message(error, InfoBarSeverity::Error);
        co_return;
    }
    if (!session->running()) {
        Message(L"投屏启动失败，请查看日志。", InfoBarSeverity::Error);
        ShowLog(session->log);
        co_return;
    }
    sessions[device.id] = session;
    if (auto previous = toolbars.find(device.id); previous != toolbars.end()) {
        previous->second->Close();
        toolbars.erase(previous);
    }
    if (Notice())
        Notice().IsOpen(false);
    try {
        toolbars.emplace(device.id, MirrorToolbar::Create(session, device.id, name,
                                                          Root().RequestedTheme()));
    } catch (hresult_error const &) {
        Message(L"投屏已启动，工具栏无法打开。", InfoBarSeverity::Warning);
    }
    signature.clear();
    Render();
}
fire_and_forget MainWindow::Disconnect(core::Device device) {
    if (working)
        co_return;
    auto lifetime = get_strong();
    auto ui = apartment_context();
    auto config = settings;
    SetBusy(true, L"正在断开网络连接…");
    std::erase(pendingReconnect, device.id);
    co_await resume_background();
    auto r = core::AdbHost(config, core::HostOperation::Disconnect, device.id, 8000);
    co_await ui;
    if (closed)
        co_return;
    SetBusy(false, L"断开操作已完成");
    if (!r.ok())
        Message(r.text, InfoBarSeverity::Warning);
    Refresh();
}
fire_and_forget MainWindow::Wireless(core::Device device) {
    if (working || managerBusy || dialogOpen || device.transport != core::Transport::Usb ||
        device.state != L"device")
        co_return;
    auto lifetime = get_strong();
    dialogOpen = true;
    auto d = Dialog(Root(), L"USB 转为无线 ADB");
    d.PrimaryButtonText(L"启用并连接");
    d.Content(
        Text(L"目标：" + DeviceName(device) + L"\nUSB 标识：" + device.id +
             L"\n\n将开启这台设备的 ADB 5555 端口，并自动连接 Wi-Fi，无需配对码或密码。"
             L"保留设备端 ADB 授权。请连接同一个可信局域网，保持 USB 连接，成功后即可拔线。"
             L"\n\n设备上的调试服务会短暂重启，当前投屏可能中断；设备重启后可能需要再次开启。"));
    auto choice = co_await d.ShowAsync();
    dialogOpen = false;
    if (choice != ContentDialogResult::Primary || closed || working || managerBusy)
        co_return;
    auto ui = apartment_context();
    auto config = settings;
    auto token = wirelessCancel;
    *token = false;
    SetBusy(true, L"正在开启 ADB 5555 并连接 Wi-Fi，请保持 USB 连接…");
    if (Notice())
        Notice().IsOpen(false);
    core::WirelessResult result;
    co_await resume_background();
    try {
        result = core::EnableWireless(config, device, core::Networks(), *token);
    } catch (...) {
        result.result.text = L"无线连接未完成，请保留 USB 连接后重试。";
    }
    co_await ui;
    if (closed)
        co_return;
    SetBusy(false, result.result.ok() ? L"无线 ADB 已连接 · 可以拔掉 USB" : L"无线连接未完成");
    if (result.result.ok()) {
        for (auto const &connected : result.devices)
            if (connected.state == L"device")
                history.Remember(connected);
        Remember(result.endpoint);
        UpdateDevices(std::move(result.devices));
        signature.clear();
        Render();
        ResolveIdentities();
        Message(DeviceName(device) + L" 已通过 Wi-Fi 连接（" + result.endpoint +
                    L"），可以拔掉 USB。在无线设备卡片上点击投屏即可。",
                InfoBarSeverity::Success);
    } else {
        Message(result.result.text, InfoBarSeverity::Warning);
        Refresh();
    }
}
} // namespace winrt::MirrorLink::implementation
