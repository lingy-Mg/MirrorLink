#pragma once
#include "CastInput.h"

namespace winrt::MirrorLink::implementation {
class MirrorToolbar : public std::enable_shared_from_this<MirrorToolbar> {
  public:
    using Action = core::CastAction;

    static std::shared_ptr<MirrorToolbar> Create(std::shared_ptr<core::Session> const &session,
                                                 std::wstring serial, std::wstring name,
                                                 Microsoft::UI::Xaml::ElementTheme theme);
    ~MirrorToolbar();
    void Close();
    void Invoke(Action action);
    void SetOnline(bool online);
    void SetTheme(Microsoft::UI::Xaml::ElementTheme theme);

  private:
    enum class Side { Right, Left, Bottom, Top };

    MirrorToolbar(std::shared_ptr<core::Session> session, std::wstring serial, std::wstring name);
    void Initialize(Microsoft::UI::Xaml::ElementTheme theme);
    void AddHook(DWORD first, DWORD last, DWORD pid);
    void QueueUpdate();
    void Update();
    bool OwnsTarget(HWND handle) const;
    void SetLayout(Side side, bool compact);
    void UpdateButtons(bool pinned);
    void StartInput();
    static void CALLBACK OnWinEvent(HWINEVENTHOOK hook, DWORD event, HWND handle, LONG object,
                                    LONG child, DWORD thread, DWORD time);
    static LRESULT CALLBACK OnWindowMessage(HWND hwnd, UINT message, WPARAM word, LPARAM data,
                                            UINT_PTR id, DWORD_PTR context);

    std::shared_ptr<core::Session> session;
    std::wstring const serial, name;
    Microsoft::UI::Xaml::Window window{nullptr};
    Microsoft::UI::Windowing::AppWindow appWindow{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueue dispatcher{nullptr};
    Microsoft::UI::Xaml::Controls::Border root{nullptr};
    Microsoft::UI::Xaml::Controls::StackPanel bar{nullptr};
    Microsoft::UI::Xaml::Controls::Button foldButton{nullptr};
    Microsoft::UI::Xaml::Media::RotateTransform foldDirection{nullptr};
    Microsoft::UI::Xaml::Controls::Button pinButton{nullptr};
    Microsoft::UI::Xaml::Style buttonStyle{nullptr}, pinnedStyle{nullptr};
    Microsoft::UI::Xaml::UIElement pinIcon{nullptr}, pinnedIcon{nullptr};
    std::vector<Microsoft::UI::Xaml::Controls::Button> actionButtons;
    std::vector<Microsoft::UI::Xaml::Controls::Border> dividers;
    std::vector<HWINEVENTHOOK> hooks;
    HWND hwnd = nullptr, target = nullptr, previousForeground = nullptr;
    bool closed = false, queued = false, folded = false, online = true;
    bool inputBusy = false;
    bool layoutReady = false, laidOutCompact = false, shownPinned = false;
    Side dockedSide = Side::Right;
    std::shared_ptr<core::CastInput> input;
};
} // namespace winrt::MirrorLink::implementation
