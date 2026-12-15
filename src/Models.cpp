#include "Core.h"
#include "ModelTable.h"
#include <algorithm>
#include <cwctype>
#include <iterator>
#include <string_view>
namespace core {
void Identify(Device &device) {
    if (device.model.empty())
        return;
    std::wstring key;
    for (auto c : device.model)
        if (c != L'_' && c != L'-' && !iswspace(c))
            key += towupper(c);
    auto it =
        std::lower_bound(std::begin(ModelTable), std::end(ModelTable), key,
                         [](auto const &a, auto const &b) { return std::wstring_view(a.key) < b; });
    if (it == std::end(ModelTable) || key != it->key)
        return;
    device.name = it->name;
    device.category = it->kind;
    device.modelNote = L"表内匹配：" + std::wstring(it->confidence) + L"\n" + it->note +
                       L"\n来源：" + it->source + L"\n工作表：" + it->sheet + L" · 第 " + it->row +
                       L" 行";
}
} // namespace core
