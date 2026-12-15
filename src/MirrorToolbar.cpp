#include "pch.h"
#include "MirrorToolbar.h"
#include <array>
#include <commctrl.h>
#include <dwmapi.h>
#include <microsoft.ui.xaml.window.h>

namespace winrt::MirrorLink::implementation {
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Windowing;
using Automation::AutomationProperties;

namespace {
thread_local std::map<HWINEVENTHOOK, MirrorToolbar *> listeners;
constexpr int ButtonSize = 37, RailPadding = 5, ItemSpacing = 4, RailGap = 9;
constexpr int DividerMargin = 3, DividerLength = 26;
constexpr int RailDepth = ButtonSize + 2 * (RailPadding + 1);
constexpr int FullLength =
    RailDepth + 6 * ButtonSize + 3 * (1 + DividerMargin * 2) + 9 * ItemSpacing;
constexpr std::array Icons{L"ToolbarBackIcon",     L"ToolbarHomeIcon",       L"ToolbarRecentIcon",
                           L"ToolbarVolumeUpIcon", L"ToolbarVolumeDownIcon", L"ToolbarPinIcon"};
constexpr std::array Labels{L"返回", L"主页", L"最近任务", L"增大音量", L"减小音量", L"置顶"};

void Label(DependencyObject const &control, std::wstring const &name) {
    AutomationProperties::SetName(control, name);
    ToolTipService::SetToolTip(control, box_value(name));
}

bool IsTopmost(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }
} // namespace

MirrorToolbar::MirrorToolbar(std::shared_ptr<core::Session> session, std::wstring serial,
                             std::wstring name)
    : session(std::move(session)), serial(std::move(serial)), name(std::move(name)) {}

std::shared_ptr<MirrorToolbar> MirrorToolbar::Create(std::shared_ptr<core::Session> const &session,
                                                     std::wstring serial, std::wstring name,
                                                     ElementTheme theme) {
    auto toolbar = std::shared_ptr<MirrorToolbar>(
        new MirrorToolbar(session, std::move(serial), std::move(name)));
    toolbar->Initialize(theme);
    return toolbar;
}
MirrorToolbar::~MirrorToolbar() { Close(); }

void MirrorToolbar::Initialize(ElementTheme theme) {
    dispatcher = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    window = Window();
    window.Title(L"镜连投屏工具栏 · " + name);
    check_hresult(window.as<IWindowNative>()->get_WindowHandle(&hwnd));
    appWindow = window.AppWindow();
    auto presenter = appWindow.Presenter().as<OverlappedPresenter>();
    presenter.IsResizable(false);
    presenter.IsMinimizable(false);
    presenter.IsMaximizable(false);
    presenter.SetBorderAndTitleBar(false, false);
    appWindow.IsShownInSwitchers(false);
    SetWindowSubclass(hwnd, OnWindowMessage, 1, reinterpret_cast<DWORD_PTR>(this));
    auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~(WS_CAPTION | WS_THICKFRAME)) | WS_POPUP);
    auto exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    constexpr LONG_PTR edges =
        WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE | WS_EX_DLGMODALFRAME;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, (exStyle & ~edges) | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    const MARGINS margins{};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    const COLORREF border = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));

    auto resources = Application::Current().Resources();
    buttonStyle = resources.Lookup(box_value(L"ToolbarButtonStyle")).as<Style>();
    pinnedStyle = resources.Lookup(box_value(L"ToolbarPinnedButtonStyle")).as<Style>();
    auto separator = resources.Lookup(box_value(L"ToolbarDividerStyle")).as<Style>();
    auto loadIcon = [&](wchar_t const *key) {
        return resources.Lookup(box_value(key)).as<DataTemplate>().LoadContent().as<UIElement>();
    };
    root = Border();
    root.Style(resources.Lookup(box_value(L"PanelBorderStyle")).as<Style>());
    root.CornerRadius(CornerRadius{10, 10, 10, 10});
    root.Padding(Thickness{RailPadding, RailPadding, RailPadding, RailPadding});
    bar = StackPanel();
    bar.Spacing(ItemSpacing);
    bar.HorizontalAlignment(HorizontalAlignment::Center);
    bar.VerticalAlignment(VerticalAlignment::Center);
    root.Child(bar);
    AutomationProperties::SetName(root, name + L" · 投屏工具栏");
    SetTheme(theme);
    window.Content(root);

    auto makeButton = [&](Button const &button, UIElement const &icon, std::wstring label) {
        button.Style(buttonStyle);
        button.Width(ButtonSize);
        button.Height(ButtonSize);
        button.MinWidth(0);
        button.MinHeight(0);
        button.IsTabStop(false);
        button.AllowFocusOnInteraction(false);
        button.Content(icon);
        Label(button, label);
        bar.Children().Append(button);
    };
    foldButton = Button();
    auto foldIcon = loadIcon(L"ToolbarChevronIcon");
    foldDirection = Media::RotateTransform();
    foldIcon.RenderTransformOrigin({0.5f, 0.5f});
    foldIcon.RenderTransform(foldDirection);
    makeButton(foldButton, foldIcon, L"收起投屏工具栏");
    auto weak = weak_from_this();
    foldButton.Click([weak](auto &&, auto &&) {
        if (auto self = weak.lock()) {
            self->folded = !self->folded;
            self->QueueUpdate();
        }
    });
    for (size_t index = 0; index < Labels.size(); ++index) {
        if (index == 0 || index == 3 || index == 5) {
            Border divider;
            divider.Style(separator);
            dividers.push_back(divider);
            bar.Children().Append(divider);
        }
        Button button;
        auto icon = loadIcon(Icons[index]);
        if (index == static_cast<size_t>(Action::Pin)) {
            pinButton = button;
            pinIcon = icon;
            pinnedIcon = loadIcon(L"ToolbarPinnedIcon");
            AutomationProperties::SetItemStatus(pinButton, L"未置顶");
        } else {
            button.ClickMode(ClickMode::Press);
        }
        makeButton(button, icon, name + L" · " + Labels[index]);
        actionButtons.push_back(button);
        button.Click([weak, action = static_cast<Action>(index)](auto &&, auto &&) {
            if (auto self = weak.lock())
                self->Invoke(action);
        });
    }
    AddHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, session->pid);
    AddHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, session->pid);
    AddHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, session->pid);
    AddHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0);
    previousForeground = GetForegroundWindow();
    QueueUpdate();
    StartInput();
}

void MirrorToolbar::AddHook(DWORD first, DWORD last, DWORD pid) {
    auto hook = SetWinEventHook(first, last, nullptr, OnWinEvent, pid, 0,
                                pid ? WINEVENT_SKIPOWNPROCESS : WINEVENT_OUTOFCONTEXT);
    if (hook) {
        hooks.push_back(hook);
        listeners.emplace(hook, this);
    }
}

void MirrorToolbar::Close() {
    if (closed)
        return;
    closed = true;
    if (input)
        input->Stop();
    input.reset();
    for (auto hook : hooks) {
        listeners.erase(hook);
        UnhookWinEvent(hook);
    }
    hooks.clear();
    if (window) {
        if (hwnd)
            RemoveWindowSubclass(hwnd, OnWindowMessage, 1);
        try {
            window.Close();
        } catch (hresult_error const &) {
        }
        window = nullptr;
        hwnd = nullptr;
    }
}

void CALLBACK MirrorToolbar::OnWinEvent(HWINEVENTHOOK hook, DWORD event, HWND handle, LONG object,
                                        LONG child, DWORD, DWORD) {
    auto found = listeners.find(hook);
    if (found == listeners.end() || object != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    auto &self = *found->second;
    if (event == EVENT_SYSTEM_FOREGROUND) {
        if (handle && handle != self.hwnd &&
            !(GetWindowLongPtrW(handle, GWL_EXSTYLE) & WS_EX_NOACTIVATE))
            self.previousForeground = handle;
        self.QueueUpdate();
        return;
    }
    if (handle == self.target ||
        (!self.target && (event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_LOCATIONCHANGE)))
        self.QueueUpdate();
}

LRESULT CALLBACK MirrorToolbar::OnWindowMessage(HWND hwnd, UINT message, WPARAM word, LPARAM data,
                                                UINT_PTR, DWORD_PTR context) {
    auto self = reinterpret_cast<MirrorToolbar *>(context);
    if (message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (message == WM_POINTERACTIVATE)
        return PA_NOACTIVATE;
    if (message == WM_ACTIVATE && LOWORD(word) != WA_INACTIVE) {
        // Automation can activate a window programmatically despite WS_EX_NOACTIVATE.
        auto previous = reinterpret_cast<HWND>(data);
        if (previous && previous != hwnd &&
            !(GetWindowLongPtrW(previous, GWL_EXSTYLE) & WS_EX_NOACTIVATE))
            self->previousForeground = previous;
        self->QueueUpdate();
        return 0;
    }
    if (message == WM_NCCALCSIZE && word)
        return 0;
    if (message == WM_DPICHANGED || message == WM_DISPLAYCHANGE || message == WM_SETTINGCHANGE)
        self->QueueUpdate();
    return DefSubclassProc(hwnd, message, word, data);
}

void MirrorToolbar::QueueUpdate() {
    if (queued || closed)
        return;
    auto weak = weak_from_this();
    queued = dispatcher.TryEnqueue([weak] {
        if (auto self = weak.lock()) {
            self->queued = false;
            if (!self->closed)
                self->Update();
        }
    });
}

bool MirrorToolbar::OwnsTarget(HWND handle) const {
    DWORD pid = 0;
    return handle && GetWindowThreadProcessId(handle, &pid) && pid == session->pid &&
           GetWindow(handle, GW_OWNER) == nullptr;
}

void MirrorToolbar::Update() {
    if (GetForegroundWindow() == hwnd && previousForeground && previousForeground != hwnd &&
        IsWindowVisible(previousForeground) && !IsIconic(previousForeground))
        SetForegroundWindow(previousForeground);
    auto hide = [&] {
        if (IsWindowVisible(hwnd))
            ShowWindow(hwnd, SW_HIDE);
    };
    if (!session->running()) {
        hide();
        return;
    }
    if (!OwnsTarget(target)) {
        target = nullptr;
        EnumWindows(
            [](HWND handle, LPARAM context) -> BOOL {
                auto &self = *reinterpret_cast<MirrorToolbar *>(context);
                if (IsWindowVisible(handle) && self.OwnsTarget(handle) &&
                    !(GetWindowLongPtrW(handle, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) &&
                    (GetWindowLongPtrW(handle, GWL_STYLE) & WS_CAPTION)) {
                    self.target = handle;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(this));
    }
    if (!target || IsIconic(target) || !IsWindowVisible(target)) {
        hide();
        return;
    }
    DWORD cloaked = 0;
    DwmGetWindowAttribute(target, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) {
        hide();
        return;
    }
    const bool pinned = IsTopmost(target);
    UpdateButtons(pinned);
    RECT rect{};
    if (FAILED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))) &&
        !GetWindowRect(target, &rect)) {
        hide();
        return;
    }
    MONITORINFO monitor{sizeof(monitor)};
    auto display = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(display, &monitor)) {
        hide();
        return;
    }
    auto dpi = GetDpiForWindow(
        MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == display ? hwnd : target);
    auto px = [&](int dips) { return MulDiv(dips, dpi ? dpi : 96, 96); };
    const auto &work = monitor.rcWork;
    const auto gap = px(RailGap), depth = px(RailDepth), length = px(FullLength);
    const auto workWidth = work.right - work.left, workHeight = work.bottom - work.top;
    const auto right = work.right - rect.right, left = rect.left - work.left;
    const auto bottom = work.bottom - rect.bottom, top = rect.top - work.top;
    const bool sideFits = std::max(right, left) >= depth + gap;
    const bool endFits = std::max(bottom, top) >= depth + gap;
    if (workWidth < depth || workHeight < depth) {
        hide();
        return;
    }
    const bool compact = folded || std::max(workWidth, workHeight) < length;
    const bool horizontal =
        compact ? !sideFits && endFits
                : workHeight < length || (!sideFits && endFits && workWidth >= length);
    const bool outside = horizontal ? endFits : sideFits;
    const bool after = !outside || (horizontal ? bottom : right) >= depth + gap;
    const auto width = horizontal && !compact ? length : depth;
    const auto height = !horizontal && !compact ? length : depth;

    // A maximized window uses the work area. Keep the rail reachable along its inside edge.
    auto x = horizontal ? (rect.left + rect.right - width) / 2
             : !outside ? rect.right - gap - width
             : after    ? rect.right + gap
                        : rect.left - gap - width;
    auto y = !horizontal ? (rect.top + rect.bottom - height) / 2
             : !outside  ? rect.bottom - gap - height
             : after     ? rect.bottom + gap
                         : rect.top - gap - height;
    x = std::clamp(x, work.left, work.right - width);
    y = std::clamp(y, work.top, work.bottom - height);
    auto side =
        horizontal ? (after ? Side::Bottom : Side::Top) : (after ? Side::Right : Side::Left);
    SetLayout(side, compact);
    constexpr UINT positionFlags = SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    RECT actual{};
    GetWindowRect(hwnd, &actual);
    if (x != actual.left || y != actual.top || width != actual.right - actual.left ||
        height != actual.bottom - actual.top)
        SetWindowPos(hwnd, nullptr, x, y, width, height, positionFlags | SWP_NOZORDER);
    if (!IsWindowVisible(hwnd))
        appWindow.Show(false);

    // Place the rail immediately above its cast window, in the same topmost group.
    constexpr UINT orderFlags = positionFlags | SWP_NOMOVE | SWP_NOSIZE;
    if (IsTopmost(hwnd) != pinned)
        SetWindowPos(hwnd, pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, orderFlags);
    auto predecessor = GetWindow(target, GW_HWNDPREV);
    if (predecessor != hwnd) {
        const auto order = predecessor && IsTopmost(predecessor) == pinned ? predecessor
                           : pinned                                        ? HWND_TOPMOST
                                                                           : HWND_TOP;
        SetWindowPos(hwnd, order, 0, 0, 0, 0, orderFlags);
    }
}

void MirrorToolbar::SetLayout(Side side, bool compact) {
    if (layoutReady && dockedSide == side && laidOutCompact == compact)
        return;
    layoutReady = true;
    dockedSide = side;
    laidOutCompact = compact;
    const bool horizontal = side == Side::Bottom || side == Side::Top;
    bar.Orientation(horizontal ? Orientation::Horizontal : Orientation::Vertical);
    constexpr std::array<double, 4> outwardAngle{0, 180, 90, 270};
    foldDirection.Angle(outwardAngle[static_cast<size_t>(side)] + (compact ? 180 : 0));
    Label(foldButton, compact ? L"展开投屏工具栏" : L"收起投屏工具栏");
    auto visible = compact ? Visibility::Collapsed : Visibility::Visible;
    for (auto const &button : actionButtons)
        button.Visibility(visible);
    for (auto const &divider : dividers) {
        divider.Width(horizontal ? 1 : DividerLength);
        divider.Height(horizontal ? DividerLength : 1);
        divider.Margin(horizontal ? Thickness{DividerMargin, 0, DividerMargin, 0}
                                  : Thickness{0, DividerMargin, 0, DividerMargin});
        divider.HorizontalAlignment(HorizontalAlignment::Center);
        divider.VerticalAlignment(VerticalAlignment::Center);
        divider.Visibility(visible);
    }
}

void MirrorToolbar::SetTheme(ElementTheme theme) {
    if (root)
        root.RequestedTheme(theme);
}

void MirrorToolbar::SetOnline(bool connected) {
    if (closed || online == connected)
        return;
    online = connected;
    inputBusy = false;
    if (online) {
        StartInput();
    } else if (input) {
        input->Stop();
        input.reset();
    }
    ToolTipService::SetToolTip(root, online ? nullptr : box_value(name + L" · 设备已断开"));
    AutomationProperties::SetName(root, name + (online ? L" · 投屏工具栏" : L" · 设备已断开"));
    for (auto const &button : actionButtons)
        button.IsEnabled(online);
    QueueUpdate();
}

void MirrorToolbar::UpdateButtons(bool pinned) {
    if (shownPinned != pinned) {
        shownPinned = pinned;
        pinButton.Style(pinned ? pinnedStyle : buttonStyle);
        pinButton.Content(pinned ? pinnedIcon : pinIcon);
        AutomationProperties::SetItemStatus(pinButton, pinned ? L"已置顶" : L"未置顶");
        Label(pinButton, name + (pinned ? L" · 取消置顶" : L" · 置顶"));
    }
}

void MirrorToolbar::Invoke(Action action) {
    if (closed || !online || !session->running() || !OwnsTarget(target))
        return;
    if (action == Action::Pin) {
        bool pinned = IsTopmost(target);
        SetWindowPos(target, pinned ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
        UpdateButtons(IsTopmost(target));
        QueueUpdate();
        return;
    }
    if (!input)
        StartInput();
    if (!input || !input->Post(action)) {
        inputBusy = true;
        ToolTipService::SetToolTip(root, box_value(L"投屏控制繁忙，请稍后再试。"));
    } else if (inputBusy) {
        inputBusy = false;
        ToolTipService::SetToolTip(root, nullptr);
    }
}

void MirrorToolbar::StartInput() {
    input = std::make_shared<core::CastInput>();
    auto status = [weak = weak_from_this(), queue = dispatcher,
                   channel = std::weak_ptr(input)](bool ok) {
        try {
            queue.TryEnqueue([weak, channel, ok] {
                auto self = weak.lock();
                if (self && !self->closed && self->online && self->input == channel.lock()) {
                    self->inputBusy = false;
                    ToolTipService::SetToolTip(self->root,
                                               ok ? nullptr : box_value(L"设备未响应投屏控制。"));
                }
            });
        } catch (hresult_error const &) {
            // The main dispatcher may have shut down with this cast.
        }
    };
    try {
        std::thread([channel = input, cast = session, id = serial, status] {
            channel->Run(*cast, id, status);
        }).detach();
    } catch (std::system_error const &) {
        input.reset();
    }
}
} // namespace winrt::MirrorLink::implementation
