#pragma once
#include "App.xaml.g.h"
namespace winrt::MirrorLink::implementation {
struct App : AppT<App> {
  App();
  void OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const &);
  fire_and_forget OpenMainWindow();
  Microsoft::UI::Xaml::Window window{nullptr};
  HANDLE instance{};
};
} // namespace winrt::MirrorLink::implementation
