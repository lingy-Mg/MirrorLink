#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct IStream;

namespace apk {
// Premultiplied BGRA, independent of WinUI and safe to build on a worker thread.
struct Image {
    unsigned width = 0, height = 0;
    std::vector<uint8_t> pixels;
    explicit operator bool() const {
        return width && height && pixels.size() == width * height * 4;
    }
};
struct Info {
    bool valid = false;
    std::wstring label, package, version, error, iconKind;
    Image icon;
};
Info Read(std::wstring const &file, unsigned size = 128) noexcept;
Info ReadStream(IStream *, unsigned size = 128) noexcept;
Image Decode(std::vector<uint8_t> const &, unsigned size = 128);
Image ReadImage(std::wstring const &, unsigned size = 128) noexcept;
bool WritePng(Image const &, std::wstring const &) noexcept;
std::wstring IconCachePath(std::wstring const &file, unsigned size = 128);
void TrimCache(std::wstring const &directory) noexcept;
} // namespace apk
