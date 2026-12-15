#pragma once
#include <string>
#include <vector>
namespace integration {
std::wstring ApkArgument(std::vector<std::wstring> const &args);
// Per-user registration; never modifies the protected UserChoice key.
bool RegisterApk(std::wstring const &directory, std::wstring &error);
bool UnregisterApk(std::wstring const &directory, std::wstring &error);
bool OpenDefaults();
inline constexpr wchar_t IconClass[] = L"{089B6D2D-6FF7-48B7-AE9B-5F64B665B482}";
} // namespace integration
