#pragma once
#include <dwmapi.h>

namespace ui {
inline void SetWindowIcon(HWND hwnd) {
    // The same icon is embedded in App.rc. No separate disk lookup during activation.
    for (auto kind : {ICON_SMALL, ICON_BIG}) {
        auto size = GetSystemMetricsForDpi(kind == ICON_SMALL ? SM_CXSMICON : SM_CXICON,
                                           GetDpiForWindow(hwnd));
        auto icon =
            LoadImageW(GetModuleHandleW(nullptr), L"IDI_APP", IMAGE_ICON, size, size, LR_SHARED);
        if (icon)
            SendMessageW(hwnd, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
    }
}
inline wchar_t const *TransportGlyph(core::Transport transport) {
    switch (transport) {
    case core::Transport::Usb:
        return L"\uE88E";
    case core::Transport::Ip:
        return L"\uE71B";
    case core::Transport::Emulator:
        return L"\uE7F4";
    case core::Transport::WirelessDebug:
        return L"\uE701";
    default:
        return L"\uE8EA";
    }
}
// XAML themes do not automatically theme an unpackaged desktop window's non-client area.
inline void SyncTitleBar(HWND hwnd, winrt::Microsoft::UI::Windowing::AppWindow const &window,
                         winrt::Microsoft::UI::Xaml::ElementTheme theme) {
    using winrt::Windows::UI::Color;
    bool dark = theme == winrt::Microsoft::UI::Xaml::ElementTheme::Dark;
    BOOL immersive = dark;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    HIGHCONTRASTW contrast{sizeof(contrast)};
    bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    COLORREF background = dark ? RGB(26, 32, 31) : RGB(245, 247, 246);
    COLORREF foreground = dark ? RGB(241, 246, 245) : RGB(25, 37, 34);
    if (highContrast) {
        background = GetSysColor(COLOR_WINDOW);
        foreground = GetSysColor(COLOR_WINDOWTEXT);
    }
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &background, sizeof(background));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &foreground, sizeof(foreground));
    auto title = window.TitleBar();
    title.ButtonBackgroundColor(Color{0, 0, 0, 0});
    title.ButtonInactiveBackgroundColor(Color{0, 0, 0, 0});
    auto color = [](COLORREF value) {
        return Color{255, GetRValue(value), GetGValue(value), GetBValue(value)};
    };
    auto hover = dark ? RGB(49, 61, 58) : RGB(235, 241, 239);
    auto pressed = dark ? RGB(59, 75, 71) : RGB(215, 230, 225);
    auto inactive = dark ? RGB(172, 187, 184) : RGB(87, 102, 98);
    auto highlightedText = foreground;
    if (highContrast) {
        hover = pressed = GetSysColor(COLOR_HIGHLIGHT);
        inactive = foreground;
        highlightedText = GetSysColor(COLOR_HIGHLIGHTTEXT);
    }
    title.ButtonForegroundColor(color(foreground));
    title.ButtonInactiveForegroundColor(color(inactive));
    title.ButtonHoverBackgroundColor(color(hover));
    title.ButtonPressedBackgroundColor(color(pressed));
    title.ButtonHoverForegroundColor(color(highlightedText));
    title.ButtonPressedForegroundColor(color(highlightedText));
    RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
}
} // namespace ui
