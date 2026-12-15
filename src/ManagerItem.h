#pragma once
#include "ManagerItem.g.h"
namespace winrt::MirrorLink::implementation {
struct ManagerItem : ManagerItemT<ManagerItem> {
    ManagerItem() = default;
    ManagerItem(std::wstring title, std::wstring detail, std::wstring glyph,
                std::wstring modified = {})
        : title_(title), detail_(detail), glyph_(glyph), modified_(modified) {}
    hstring Title() const { return title_; }
    hstring Detail() const { return detail_; }
    hstring Glyph() const { return glyph_; }
    hstring Modified() const { return modified_; }
    Microsoft::UI::Xaml::Media::ImageSource Icon() const { return icon_; }
    Microsoft::UI::Xaml::Visibility FallbackVisibility() const {
        return icon_ ? Microsoft::UI::Xaml::Visibility::Collapsed
                     : Microsoft::UI::Xaml::Visibility::Visible;
    }
    void SetIcon(Microsoft::UI::Xaml::Media::ImageSource const &icon) {
        icon_ = icon;
        changed(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs(L"Icon"));
        changed(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs(L"FallbackVisibility"));
    }
    event_token
    PropertyChanged(Microsoft::UI::Xaml::Data::PropertyChangedEventHandler const &handler) {
        return changed.add(handler);
    }
    void PropertyChanged(event_token const &token) noexcept { changed.remove(token); }
    uint32_t fileIndex = UINT32_MAX;
    event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> changed;
    Microsoft::UI::Xaml::Media::ImageSource icon_{nullptr};
    hstring title_, detail_, glyph_, modified_;
};
} // namespace winrt::MirrorLink::implementation
namespace winrt::MirrorLink::factory_implementation {
struct ManagerItem : ManagerItemT<ManagerItem, implementation::ManagerItem> {};
} // namespace winrt::MirrorLink::factory_implementation
