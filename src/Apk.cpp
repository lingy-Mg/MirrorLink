#include "Apk.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <d3d11.h>
#include <d2d1_3.h>
#include <d2d1svg.h>
#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include "../third_party/miniz/miniz_tinfl.h"
#include "../third_party/libwebp/src/webp/decode.h"

namespace apk {
using Microsoft::WRL::ComPtr;
using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;
static void Require(bool ok) {
    if (!ok)
        throw std::runtime_error("Invalid APK resource");
}
static void Hr(HRESULT h) { Require(SUCCEEDED(h)); }
struct Com {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Com() {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};
struct View {
    std::span<uint8_t const> b;
    size_t size() const { return b.size(); }
    View sub(size_t p, size_t n) const {
        Require(p <= size() && n <= size() - p);
        return {b.subspan(p, n)};
    }
    uint8_t u8(size_t p) const { return sub(p, 1).b[0]; }
    uint16_t u16(size_t p) const {
        auto s = sub(p, 2);
        return s.b[0] | (s.b[1] << 8);
    }
    uint32_t u32(size_t p) const { return u16(p) | (uint32_t(u16(p + 2)) << 16); }
    View chunk(size_t p) const {
        auto n = u32(p + 4);
        auto h = u16(p + 2);
        Require(h >= 8 && n >= h);
        return sub(p, n);
    }
};
static std::string Narrow(std::wstring const &s) {
    if (s.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), r.data(), n, nullptr, nullptr);
    return r;
}
static std::wstring Wide(std::string const &s) {
    if (s.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    Require(n > 0);
    std::wstring r(n, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), r.data(), n);
    return r;
}
static Bytes FileBytes(std::wstring const &path, size_t limit) {
    std::ifstream f(fs::path(path), std::ios::binary);
    Require(bool(f));
    f.seekg(0, std::ios::end);
    auto n = f.tellg();
    Require(n >= 0 && uint64_t(n) <= limit);
    Bytes b{std::vector<uint8_t>(size_t(n))};
    f.seekg(0);
    f.read(reinterpret_cast<char *>(b.data()), b.size());
    Require(bool(f));
    return b;
}
// Only selected bounded ZIP members are read, never extracted to the filesystem.
struct Zip {
    struct Entry {
        uint32_t offset, packed, size, crc;
        uint16_t method;
    };
    std::ifstream f;
    ComPtr<IStream> stream;
    uint64_t length = 0;
    std::map<std::string, Entry> entries;
    Bytes at(uint64_t p, size_t n) {
        Require(p <= length && n <= length - p && n <= 64 * 1024 * 1024);
        Bytes b(n);
        if (stream) {
            LARGE_INTEGER offset{};
            offset.QuadPart = p;
            Hr(stream->Seek(offset, STREAM_SEEK_SET, nullptr));
            ULONG read = 0;
            Hr(stream->Read(b.data(), ULONG(n), &read));
            Require(read == n);
        } else {
            f.clear();
            f.seekg(p);
            f.read(reinterpret_cast<char *>(b.data()), n);
            Require(bool(f));
        }
        return b;
    }
    explicit Zip(std::wstring const &path) : f(fs::path(path), std::ios::binary) {
        Require(bool(f));
        f.seekg(0, std::ios::end);
        length = f.tellg();
        Require(length >= 22);
        init();
    }
    explicit Zip(IStream *input) : stream(input) {
        Require(bool(stream));
        STATSTG stat{};
        Hr(stream->Stat(&stat, STATFLAG_NONAME));
        length = stat.cbSize.QuadPart;
        Require(length >= 22);
        init();
    }
    void init() {
        auto tail = at(length - std::min<uint64_t>(length, 65557),
                       size_t(std::min<uint64_t>(length, 65557)));
        View v{tail};
        size_t e = tail.size() - 22;
        while (v.u32(e) != 0x06054b50 || e + 22 + v.u16(e + 20) != tail.size()) {
            Require(e > 0);
            --e;
        }
        Require(v.u16(e + 4) == 0 && v.u16(e + 6) == 0 && v.u16(e + 8) == v.u16(e + 10));
        auto count = v.u16(e + 10);
        Require(count < 65535);
        auto cd = at(v.u32(e + 16), v.u32(e + 12));
        View c{cd};
        size_t p = 0;
        for (unsigned i = 0; i < count; ++i) {
            Require(c.u32(p) == 0x02014b50 && !(c.u16(p + 8) & 1));
            auto name = c.sub(p + 46, c.u16(p + 28));
            std::string key(reinterpret_cast<char const *>(name.b.data()), name.size());
            Require(key.find('\0') == std::string::npos);
            entries.emplace(key, Entry{c.u32(p + 42), c.u32(p + 20), c.u32(p + 24), c.u32(p + 16),
                                       c.u16(p + 10)});
            p += 46 + name.size() + c.u16(p + 30) + c.u16(p + 32);
            Require(p <= c.size());
        }
    }
    Bytes get(std::string const &name) {
        auto it = entries.find(name);
        Require(it != entries.end());
        auto e = it->second;
        Require(e.size <= 32 * 1024 * 1024 && e.packed <= 32 * 1024 * 1024);
        auto header = at(e.offset, 30);
        View h{header};
        Require(h.u32(0) == 0x04034b50);
        auto packed = at(uint64_t(e.offset) + 30 + h.u16(26) + h.u16(28), e.packed);
        Bytes data(e.size);
        if (e.method == 0) {
            Require(packed.size() == data.size());
            data = std::move(packed);
        } else {
            Require(e.method == 8);
            Require(tinfl_decompress_mem_to_mem(data.data(), data.size(), packed.data(),
                                                packed.size(), 0) == data.size());
        }
        uint32_t crc = ~0u;
        static auto const table = [] {
            std::array<uint32_t, 256> t{};
            for (unsigned i = 0; i < 256; ++i) {
                uint32_t a = i;
                for (int j = 0; j < 8; ++j)
                    a = (a >> 1) ^ (0xedb88320u & (0u - (a & 1)));
                t[i] = a;
            }
            return t;
        }();
        for (auto b : data)
            crc = table[(crc ^ b) & 255] ^ (crc >> 8);
        Require(~crc == e.crc);
        return data;
    }
};
struct Pool {
    std::vector<std::string> strings;
    std::string get(uint32_t i) const { return i < strings.size() ? strings[i] : ""; }
    explicit Pool(View c) {
        Require(c.u16(0) == 1 && c.u16(2) >= 28);
        auto count = c.u32(8);
        auto start = c.u32(20);
        Require(count <= 1000000 && start <= c.size() &&
                uint64_t(c.u16(2)) + count * 4ull <= start);
        strings.reserve(count);
        size_t textBytes = 0;
        for (uint32_t i = 0; i < count; ++i) {
            size_t p = size_t(start) + c.u32(c.u16(2) + i * 4);
            auto len8 = [&] {
                uint32_t n = c.u8(p++);
                if (n & 128)
                    n = ((n & 127) << 8) | c.u8(p++);
                return n;
            };
            auto len16 = [&] {
                uint32_t n = c.u16(p);
                p += 2;
                if (n & 32768) {
                    n = ((n & 32767) << 16) | c.u16(p);
                    p += 2;
                }
                return n;
            };
            if (c.u32(16) & 256) {
                len8();
                auto n = len8();
                textBytes += n;
                Require(textBytes <= 32 * 1024 * 1024);
                auto s = c.sub(p, n);
                Require(c.u8(p + n) == 0);
                strings.emplace_back(reinterpret_cast<char const *>(s.b.data()), n);
            } else {
                auto n = len16();
                Require(n <= 1000000);
                textBytes += size_t(n) * 2;
                Require(textBytes <= 32 * 1024 * 1024);
                c.sub(p, size_t(n) * 2 + 2);
                std::wstring w;
                w.reserve(n);
                for (uint32_t j = 0; j < n; ++j)
                    w += wchar_t(c.u16(p + j * 2));
                strings.push_back(Narrow(w));
            }
        }
    }
    Pool() = default;
};
struct Value {
    uint8_t type = 0;
    uint32_t data = 0;
    std::string text;
};
static Value Typed(View v, size_t p, Pool const &pool) {
    Require(v.u16(p) >= 8);
    Value r{v.u8(p + 3), v.u32(p + 4)};
    if (r.type == 3)
        r.text = pool.get(r.data);
    return r;
}
struct Node {
    std::string name;
    std::map<std::string, Value> attrs;
    std::vector<std::unique_ptr<Node>> children;
    Value attr(std::string const &key) const {
        auto i = attrs.find(key);
        return i == attrs.end() ? Value{} : i->second;
    }
};
static std::unique_ptr<Node> Xml(Bytes const &bytes) {
    View v{bytes};
    Require(v.u16(0) == 3 && v.u32(4) == v.size());
    Pool pool;
    std::unique_ptr<Node> root;
    std::vector<Node *> stack;
    unsigned nodes = 0;
    for (size_t p = v.u16(2); p < v.size();) {
        auto c = v.chunk(p);
        auto type = c.u16(0);
        if (type == 1)
            pool = Pool(c);
        if (type == 0x102) {
            Require(++nodes <= 20000 && stack.size() < 64);
            auto n = std::make_unique<Node>();
            n->name = pool.get(c.u32(20));
            Require(!n->name.empty());
            uint32_t base = 16u + c.u16(24), stride = c.u16(26), count = c.u16(28);
            Require(stride >= 20 && count <= 512);
            for (unsigned i = 0; i < count; ++i) {
                size_t a = base + size_t(i) * stride;
                auto key = pool.get(c.u32(a + 4));
                auto val = Typed(c, a + 12, pool);
                n->attrs[key] = std::move(val);
            }
            auto ptr = n.get();
            if (stack.empty()) {
                Require(!root);
                root = std::move(n);
            } else
                stack.back()->children.push_back(std::move(n));
            stack.push_back(ptr);
        } else if (type == 0x103) {
            Require(!stack.empty());
            stack.pop_back();
        }
        p += c.size();
    }
    Require(root && stack.empty());
    return root;
}
struct Resources {
    struct Candidate {
        int score;
        Value value;
    };
    std::map<uint32_t, std::vector<Candidate>> values;
    void parse(Bytes const &bytes) {
        View v{bytes};
        Require(v.u16(0) == 2 && v.u32(4) == v.size());
        Pool pool;
        size_t work = 0;
        for (size_t p = v.u16(2); p < v.size();) {
            auto c = v.chunk(p);
            if (c.u16(0) == 1)
                pool = Pool(c);
            if (c.u16(0) == 0x200) {
                uint32_t package = c.u32(8), typeOffset = c.u16(2) >= 288 ? c.u32(284) : 0;
                Require(package <= 255 && typeOffset <= 255);
                for (size_t q = c.u16(2); q < c.size();) {
                    auto t = c.chunk(q);
                    if (t.u16(0) == 0x201) {
                        uint32_t count = t.u32(12), start = t.u32(16), header = t.u16(2);
                        auto flags = t.u8(9);
                        Require(count <= 65536 && start <= t.size() && start >= header &&
                                header >= 24);
                        int score = 0;
                        if (header >= 48) {
                            auto lang = t.u16(28), density = t.u16(34), sdk = t.u16(44);
                            score = (lang == 0        ? 100000
                                     : lang == 0x687a ? 110000
                                                      : 0) +
                                    std::min<int>(sdk, 100) * 100;
                            if (density == 0xfffe)
                                score += 9000; // anydpi adaptive/vector
                            else if (density != 0xffff)
                                score += std::min<int>(density, 1000);
                            if (header >= 50 && (t.u8(49) & 0x30) == 0x20)
                                score -= 50000; // day icon
                        }
                        for (uint32_t i = 0; i < count; ++i) {
                            Require(++work <= 1000000 && values.size() <= 200000);
                            uint32_t index = i, offset;
                            if (flags & 1) {
                                Require(size_t(header) + (i + 1ull) * 4 <= start);
                                index = t.u16(header + i * 4);
                                offset = t.u16(header + i * 4 + 2) * 4u;
                            } else if (flags & 2) {
                                Require(size_t(header) + (i + 1ull) * 2 <= start);
                                auto o = t.u16(header + i * 2);
                                if (o == 65535)
                                    continue;
                                offset = o * 4u;
                            } else {
                                Require(size_t(header) + (i + 1ull) * 4 <= start);
                                offset = t.u32(header + i * 4);
                                if (offset == 0xffffffff)
                                    continue;
                            }
                            size_t entry = size_t(start) + offset;
                            auto ef = t.u16(entry + 2);
                            if (ef & 1)
                                continue;
                            Value val;
                            if (ef & 8) {
                                val.type = ef >> 8;
                                val.data = t.u32(entry + 4);
                                if (val.type == 3)
                                    val.text = pool.get(val.data);
                            } else
                                val = Typed(t, entry + t.u16(entry), pool);
                            uint32_t id = (package << 24) | ((t.u8(8) + typeOffset) << 16) | index;
                            auto &list = values[id];
                            if (list.size() < 512)
                                list.push_back({score, std::move(val)});
                        }
                    }
                    q += t.size();
                }
            }
            p += c.size();
        }
        for (auto &[id, list] : values)
            std::stable_sort(list.begin(), list.end(),
                             [](auto const &a, auto const &b) { return a.score > b.score; });
    }
    Value resolve(Value v, unsigned depth = 0) const {
        if ((v.type == 1 || v.type == 7) && depth < 24) {
            auto it = values.find(v.data);
            if (it != values.end() && !it->second.empty())
                return resolve(it->second.front().value, depth + 1);
        }
        return v;
    }
};
static ComPtr<IWICImagingFactory> Wic() {
    ComPtr<IWICImagingFactory> f;
    Hr(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)));
    return f;
}
static Image SourceImage(IWICBitmapSource *source, unsigned size) {
    UINT w, h;
    Hr(source->GetSize(&w, &h));
    Require(w && h && w <= 8192 && h <= 8192 && uint64_t(w) * h <= 32000000);
    auto f = Wic();
    ComPtr<IWICBitmapScaler> scaler;
    Hr(f->CreateBitmapScaler(&scaler));
    auto scale = double(size) / std::max(w, h);
    UINT width = std::max(1u, unsigned(std::round(w * scale))),
         height = std::max(1u, unsigned(std::round(h * scale)));
    Hr(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant));
    ComPtr<IWICFormatConverter> cv;
    Hr(f->CreateFormatConverter(&cv));
    Hr(cv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                      0, WICBitmapPaletteTypeCustom));
    Image out{size, size, Bytes(size * size * 4)};
    Bytes row(width * height * 4);
    Hr(cv->CopyPixels(nullptr, width * 4, UINT(row.size()), row.data()));
    unsigned x = (size - width) / 2, y = (size - height) / 2;
    for (unsigned j = 0; j < height; ++j)
        memcpy(out.pixels.data() + ((y + j) * size + x) * 4, row.data() + j * width * 4, width * 4);
    return out;
}
Image Decode(Bytes const &data, unsigned size) {
    Require(size > 0 && size <= 1024 && !data.empty() && data.size() <= 32 * 1024 * 1024);
    Com com;
    auto f = Wic();
    if (data.size() >= 12 && memcmp(data.data(), "RIFF", 4) == 0 &&
        memcmp(data.data() + 8, "WEBP", 4) == 0) {
        int w, h;
        Require(WebPGetInfo(data.data(), data.size(), &w, &h) && w > 0 && h > 0 && w <= 8192 &&
                h <= 8192 && int64_t(w) * h <= 32000000);
        WebPDecoderConfig config;
        Require(WebPInitDecoderConfig(&config));
        config.options.use_scaling = 1;
        config.options.scaled_width = std::max(1, int(w * double(size) / std::max(w, h)));
        config.options.scaled_height = std::max(1, int(h * double(size) / std::max(w, h)));
        config.output.colorspace = MODE_bgrA;
        Require(WebPDecode(data.data(), data.size(), &config) == VP8_STATUS_OK);
        Image out{size, size, Bytes(size * size * 4)};
        auto &b = config.output.u.RGBA;
        unsigned x = (size - config.output.width) / 2, y = (size - config.output.height) / 2;
        for (int j = 0; j < config.output.height; ++j)
            memcpy(out.pixels.data() + ((y + j) * size + x) * 4, b.rgba + j * b.stride,
                   config.output.width * 4);
        WebPFreeDecBuffer(&config.output);
        return out;
    }
    ComPtr<IWICStream> stream;
    Hr(f->CreateStream(&stream));
    Hr(stream->InitializeFromMemory(const_cast<BYTE *>(data.data()), DWORD(data.size())));
    ComPtr<IWICBitmapDecoder> dec;
    Hr(f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec));
    ComPtr<IWICBitmapFrameDecode> frame;
    Hr(dec->GetFrame(0, &frame));
    return SourceImage(frame.Get(), size);
}
Image ReadImage(std::wstring const &file, unsigned size) noexcept {
    try {
        return Decode(FileBytes(file, 4 * 1024 * 1024), size);
    } catch (...) {
        return {};
    }
}
bool WritePng(Image const &image, std::wstring const &path) noexcept {
    try {
        Require(bool(image));
        Com com;
        auto f = Wic();
        ComPtr<IWICStream> s;
        Hr(f->CreateStream(&s));
        Hr(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
        ComPtr<IWICBitmapEncoder> e;
        Hr(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e));
        Hr(e->Initialize(s.Get(), WICBitmapEncoderNoCache));
        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> props;
        Hr(e->CreateNewFrame(&frame, &props));
        Hr(frame->Initialize(props.Get()));
        Hr(frame->SetSize(image.width, image.height));
        auto format = GUID_WICPixelFormat32bppBGRA;
        Hr(frame->SetPixelFormat(&format));
        // PNG stores straight alpha; convert the internal premultiplied pixels.
        auto data = image.pixels;
        for (size_t i = 0; i < data.size(); i += 4)
            if (data[i + 3])
                for (int k = 0; k < 3; ++k)
                    data[i + k] =
                        uint8_t(std::min(255u, unsigned(data[i + k]) * 255 / data[i + 3]));
        Hr(frame->WritePixels(image.height, image.width * 4, UINT(data.size()), data.data()));
        Hr(frame->Commit());
        Hr(e->Commit());
        return true;
    } catch (...) {
        return false;
    }
}
static Image Svg(std::string const &xml, unsigned size) {
    Require(xml.size() <= 8 * 1024 * 1024);
    Com com;
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> dc;
    Hr(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                         nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, &dc));
    ComPtr<IDXGIDevice> dxgi;
    Hr(d3d.As(&dxgi));
    ComPtr<ID2D1Factory1> factory;
    Hr(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&factory)));
    ComPtr<ID2D1Device> device;
    Hr(factory->CreateDevice(dxgi.Get(), &device));
    ComPtr<ID2D1DeviceContext> context;
    Hr(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context));
    ComPtr<ID2D1DeviceContext5> svgContext;
    Hr(context.As(&svgContext));
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<BYTE const *>(xml.data()), UINT(xml.size())));
    Require(bool(stream));
    ComPtr<ID2D1SvgDocument> doc;
    Hr(svgContext->CreateSvgDocument(stream.Get(), D2D1::SizeF(float(size), float(size)), &doc));
    auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> target;
    Hr(context->CreateBitmap(D2D1::SizeU(size, size), nullptr, 0, &props, &target));
    context->SetTarget(target.Get());
    context->BeginDraw();
    context->Clear(D2D1::ColorF(0, 0));
    svgContext->DrawSvgDocument(doc.Get());
    Hr(context->EndDraw());
    props.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    ComPtr<ID2D1Bitmap1> cpu;
    Hr(context->CreateBitmap(D2D1::SizeU(size, size), nullptr, 0, &props, &cpu));
    Hr(cpu->CopyFromBitmap(nullptr, target.Get(), nullptr));
    D2D1_MAPPED_RECT mapped{};
    Hr(cpu->Map(D2D1_MAP_OPTIONS_READ, &mapped));
    Image out{size, size, Bytes(size * size * 4)};
    for (unsigned y = 0; y < size; ++y)
        memcpy(out.pixels.data() + y * size * 4, mapped.bits + y * mapped.pitch, size * 4);
    cpu->Unmap();
    return out;
}
static std::string Escape(std::string const &s) {
    std::string r;
    for (char c : s) {
        switch (c) {
        case '&':
            r += "&amp;";
            break;
        case '<':
            r += "&lt;";
            break;
        case '"':
            r += "&quot;";
            break;
        default:
            if (uint8_t(c) >= 32)
                r += c;
        }
    }
    return r;
}
struct Renderer {
    Zip &zip;
    Resources &resources;
    unsigned calls = 0, unique = 0;
    std::string kind;
    // Accumulate nested bounds in canvas pixels and resample only the final drawable.
    struct Canvas {
        unsigned size;
        double pixelsPerDp;
        int x = 0, y = 0, width = int(size), height = int(size);
    };
    Value val(Node const &n, std::string const &key) { return resources.resolve(n.attr(key)); }
    static double complexValue(Value const &v) {
        static constexpr double radix[] = {1, 1.0 / 128, 1.0 / 32768, 1.0 / 8388608};
        return (int32_t(v.data) >> 8) * radix[(v.data >> 4) & 3];
    }
    double number(Node const &n, std::string const &key, double fallback = 0) {
        auto v = val(n, key);
        if (v.type == 4) {
            float f;
            memcpy(&f, &v.data, 4);
            return std::isfinite(f) ? std::clamp<double>(f, -100000, 100000) : fallback;
        }
        if (v.type == 5)
            return complexValue(v);
        if (v.type >= 16 && v.type <= 18)
            return int32_t(v.data);
        try {
            if (!v.text.empty())
                return std::clamp(std::stod(v.text), -100000.0, 100000.0);
        } catch (...) {
        }
        return fallback;
    }
    std::string num(Node const &n, std::string const &key, double fallback = 0) {
        return std::to_string(number(n, key, fallback));
    }
    std::pair<std::string, double> color(Value v) {
        v = resources.resolve(v);
        uint32_t argb = v.data;
        if (v.type == 3 && !v.text.empty() && v.text[0] == '#') {
            auto s = v.text.substr(1);
            try {
                argb = std::stoul(s, nullptr, 16);
            } catch (...) {
                return {"none", 1};
            }
            if (s.size() == 6)
                argb |= 0xff000000;
            else if (s.size() == 3 || s.size() == 4) {
                uint32_t a = s.size() == 4 ? (argb >> 12) & 15 : 15;
                argb = (a * 17 << 24) | (((argb >> 8) & 15) * 17 << 16) |
                       (((argb >> 4) & 15) * 17 << 8) | ((argb & 15) * 17);
            }
        } else if (v.type < 28 || v.type > 31)
            return {"none", 1};
        char b[10];
        sprintf_s(b, "#%06x", argb & 0xffffff);
        return {b, (argb >> 24) / 255.0};
    }
    std::string paint(Node const &n, std::string const &key, std::string const &dest,
                      std::string const &alpha) {
        auto [c, a] = color(n.attr(key));
        return " " + dest + "=\"" + c + "\" " + dest + "-opacity=\"" +
               std::to_string(a * number(n, alpha, 1)) + "\"";
    }
    std::string gradient(Node const &g, std::string const &id) {
        bool radial = number(g, "type") == 1;
        if (number(g, "type") == 2)
            throw std::runtime_error("Sweep gradient");
        std::string tag = radial ? "radialGradient" : "linearGradient";
        std::string s = "<defs><" + tag + " id=\"" + id + "\" gradientUnits=\"userSpaceOnUse\"";
        if (radial)
            s += " cx=\"" + num(g, "centerX") + "\" cy=\"" + num(g, "centerY") + "\" r=\"" +
                 num(g, "gradientRadius") + "\"";
        else
            s += " x1=\"" + num(g, "startX") + "\" y1=\"" + num(g, "startY") + "\" x2=\"" +
                 num(g, "endX") + "\" y2=\"" + num(g, "endY") + "\"";
        s += ">";
        auto stop = [&](Value v, double offset) {
            auto [c, a] = color(v);
            s += "<stop offset=\"" + std::to_string(offset) + "\" stop-color=\"" + c +
                 "\" stop-opacity=\"" + std::to_string(a) + "\"/>";
        };
        if (g.children.empty()) {
            stop(g.attr("startColor"), 0);
            if (g.attrs.count("centerColor"))
                stop(g.attr("centerColor"), .5);
            stop(g.attr("endColor"), 1);
        } else
            for (auto const &c : g.children)
                if (c->name == "item")
                    stop(c->attr("color"), number(*c, "offset"));
        return s + "</" + tag + "></defs>";
    }
    std::string vectorChildren(Node const &root) {
        std::string s;
        unsigned clips = 0;
        for (auto const &ptr : root.children) {
            Require(s.size() <= 8 * 1024 * 1024);
            auto const &n = *ptr;
            if (n.name == "group") {
                auto px = number(n, "pivotX"), py = number(n, "pivotY");
                s += "<g transform=\"translate(" + std::to_string(number(n, "translateX") + px) +
                     " " + std::to_string(number(n, "translateY") + py) + ") rotate(" +
                     num(n, "rotation") + ") scale(" + num(n, "scaleX", 1) + " " +
                     num(n, "scaleY", 1) + ") translate(" + std::to_string(-px) + " " +
                     std::to_string(-py) + ")\">" + vectorChildren(n) + "</g>";
            } else if (n.name == "path" || n.name == "clip-path") {
                auto d = val(n, "pathData").text;
                Require(d.size() <= 1024 * 1024);
                if (n.name == "clip-path") {
                    auto id = "clip" + std::to_string(++unique);
                    s += "<defs><clipPath id=\"" + id + "\"><path d=\"" + Escape(d) +
                         "\" clip-rule=\"" + (number(n, "fillType") == 1 ? "evenodd" : "nonzero") +
                         "\"/></clipPath></defs><g clip-path=\"url(#" + id + ")\">";
                    ++clips;
                    continue;
                }
                std::string fill = paint(n, "fillColor", "fill", "fillAlpha");
                for (auto const &a : n.children)
                    for (auto const &g : a->children)
                        if (g->name == "gradient") {
                            auto id = "grad" + std::to_string(++unique);
                            s += gradient(*g, id);
                            fill = " fill=\"url(#" + id + ")\"";
                        }
                s += "<path d=\"" + Escape(d) + "\"" + fill +
                     paint(n, "strokeColor", "stroke", "strokeAlpha") + " stroke-width=\"" +
                     num(n, "strokeWidth") + "\" fill-rule=\"" +
                     (number(n, "fillType") == 1 ? "evenodd" : "nonzero") + "\" stroke-linecap=\"" +
                     (number(n, "strokeLineCap") == 1   ? "round"
                      : number(n, "strokeLineCap") == 2 ? "square"
                                                        : "butt") +
                     "\" stroke-linejoin=\"" +
                     (number(n, "strokeLineJoin") == 1   ? "round"
                      : number(n, "strokeLineJoin") == 2 ? "bevel"
                                                         : "miter") +
                     "\"/>";
            }
        }
        while (clips--)
            s += "</g>";
        return s;
    }
    static void over(Image &bg, Image const &fg) {
        Require(bg.width == fg.width && bg.height == fg.height);
        for (size_t i = 0; i < bg.pixels.size(); i += 4) {
            unsigned inv = 255 - fg.pixels[i + 3];
            for (int c = 0; c < 4; ++c)
                bg.pixels[i + c] =
                    uint8_t(std::min(255u, unsigned(fg.pixels[i + c]) +
                                               (unsigned(bg.pixels[i + c]) * inv + 127) / 255));
        }
    }
    // Fit a premultiplied layer to its bounds, clipping any part outside the canvas.
    static Image place(Image layer, Canvas canvas) {
        auto [side, density, x, y, width, height] = canvas;
        int size = int(side);
        if (x == 0 && y == 0 && width == size && height == size && layer.width == side &&
            layer.height == side)
            return layer;
        Image out{side, side, Bytes(side * side * 4)};
        int left = std::max(0, x), top = std::max(0, y);
        int right = std::min(size, x + width), bottom = std::min(size, y + height);
        if (right <= left || bottom <= top)
            return out;
        WICRect region{left - x, top - y, right - left, bottom - top};
        auto offset = (top * size + left) * 4;
        auto dest = out.pixels.data() + offset;
        if (width == int(layer.width) && height == int(layer.height)) {
            for (int row = 0; row < region.Height; ++row)
                memcpy(dest + row * size * 4,
                       layer.pixels.data() + ((region.Y + row) * width + region.X) * 4,
                       region.Width * 4);
            return out;
        }
        auto f = Wic();
        ComPtr<IWICBitmap> bitmap;
        Hr(f->CreateBitmapFromMemory(layer.width, layer.height, GUID_WICPixelFormat32bppPBGRA,
                                     layer.width * 4, UINT(layer.pixels.size()),
                                     layer.pixels.data(), &bitmap));
        ComPtr<IWICBitmapScaler> scaler;
        Hr(f->CreateBitmapScaler(&scaler));
        Hr(scaler->Initialize(bitmap.Get(), width, height, WICBitmapInterpolationModeFant));
        Hr(scaler->CopyPixels(&region, size * 4, UINT(out.pixels.size() - offset), dest));
        return out;
    }
    Image content(Node const &n, Canvas canvas, unsigned depth) {
        if (n.attrs.count("drawable"))
            return drawable(n.attr("drawable"), canvas, depth + 1);
        if (!n.children.empty())
            return node(*n.children.front(), canvas, depth + 1);
        throw std::runtime_error("Unsupported Android drawable");
    }
    Image inset(Node const &n, Canvas canvas, unsigned depth) {
        int size = int(canvas.size);
        bool item = n.name == "item";
        auto common = item ? Value{} : val(n, "inset");
        auto edge = [&](char const *key, int extent) {
            auto v = n.attrs.count(key) ? val(n, key) : common;
            double pixels = 0;
            if (v.type == 6) // TYPE_FRACTION already stores a ratio, including %p.
                pixels = complexValue(v) * extent;
            else if (v.type == 5) // TYPE_DIMENSION: px or density-independent units.
                pixels = complexValue(v) * ((v.data & 15) == 0 ? 1.0 : canvas.pixelsPerDp);
            return int(std::clamp(pixels, -double(size), double(size)));
        };
        int left = edge(item ? "left" : "insetLeft", canvas.width);
        int top = edge(item ? "top" : "insetTop", canvas.height);
        canvas.x += left;
        canvas.y += top;
        canvas.width -= left + edge(item ? "right" : "insetRight", canvas.width);
        canvas.height -= top + edge(item ? "bottom" : "insetBottom", canvas.height);
        if (canvas.width <= 0 || canvas.height <= 0)
            return {canvas.size, canvas.size, Bytes(size * size * 4)};
        Require(canvas.width <= size * 3 && canvas.height <= size * 3);
        return content(n, canvas, depth);
    }
    Image node(Node const &n, Canvas canvas, unsigned depth) {
        Require(depth < 24 && ++calls < 512);
        auto size = canvas.size;
        if (n.name == "vector") {
            auto w = number(n, "viewportWidth", 24), h = number(n, "viewportHeight", 24);
            Require(w > 0 && h > 0);
            auto xml = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + std::to_string(size) +
                       "\" height=\"" + std::to_string(size) + "\" viewBox=\"0 0 " +
                       std::to_string(w) + " " + std::to_string(h) + "\"><g opacity=\"" +
                       num(n, "alpha", 1) + "\">" + vectorChildren(n) + "</g></svg>";
            kind = "矢量图标";
            return place(Svg(xml, size), canvas);
        }
        if (n.name == "adaptive-icon") {
            // The center 72dp of each 108dp layer is visible. Keep at least one
            // sample per dp for small Shell icons and crop only after compositing.
            unsigned full = size + size / 2;
            unsigned samples = std::clamp(full, 108u, 1024u);
            Image image{samples, samples, Bytes(samples * samples * 4)};
            bool any = false;
            for (auto const &c : n.children)
                if (c->name == "background" || c->name == "foreground") {
                    auto layer = node(*c, {samples, samples / 108.0}, depth + 1);
                    over(image, layer);
                    any = true;
                }
            Require(any);
            int offset = -int((full - size) / 2);
            auto cropped =
                place(std::move(image), {size, full / 108.0, offset, offset, int(full), int(full)});
            for (unsigned y = 0; y < size; ++y)
                for (unsigned x = 0; x < size; ++x) {
                    auto i = (y * size + x) * 4;
                    double nx = (x + .5) / size * 2 - 1, ny = (y + .5) / size * 2 - 1;
                    double mask =
                        std::clamp((1 - std::sqrt(nx * nx + ny * ny)) * size / 2 + .5, 0.0, 1.0);
                    for (int c = 0; c < 4; ++c)
                        cropped.pixels[i + c] = uint8_t(cropped.pixels[i + c] * mask);
                }
            kind = "自适应图标";
            return place(std::move(cropped), canvas);
        }
        if (n.name == "layer-list") {
            Image image{size, size, Bytes(size * size * 4)};
            Require(!n.children.empty());
            for (auto const &c : n.children)
                over(image, node(*c, canvas, depth + 1));
            return image;
        }
        if (n.name == "inset" || n.name == "item")
            return inset(n, canvas, depth);
        if (n.name == "selector") {
            for (auto const &c : n.children)
                if (c->attrs.size() <= 1)
                    return node(*c, canvas, depth + 1);
            Require(!n.children.empty());
            return node(*n.children.back(), canvas, depth + 1);
        }
        if (n.name == "shape") {
            for (auto const &c : n.children)
                if (c->name == "solid")
                    return drawable(c->attr("color"), canvas, depth + 1);
        }
        if (n.name == "bitmap")
            return drawable(n.attr("src"), canvas, depth + 1);
        return content(n, canvas, depth);
    }
    Image drawable(Value v, Canvas canvas, unsigned depth = 0) {
        Require(depth < 24 && ++calls < 512);
        if (v.type == 1 || v.type == 7) {
            auto it = resources.values.find(v.data);
            Require(it != resources.values.end());
            for (auto const &c : it->second)
                try {
                    return drawable(c.value, canvas, depth + 1);
                } catch (...) {
                }
            throw std::runtime_error("Resource missing");
        }
        auto size = canvas.size;
        if (v.type >= 28 && v.type <= 31) {
            Image image{size, size, Bytes(size * size * 4)};
            unsigned a = v.data >> 24;
            for (size_t i = 0; i < image.pixels.size(); i += 4) {
                for (int c = 0; c < 3; ++c)
                    image.pixels[i + c] = uint8_t(((v.data >> (c * 8)) & 255) * a / 255);
                image.pixels[i + 3] = uint8_t(a);
            }
            return place(std::move(image), canvas);
        }
        Require(v.type == 3 && !v.text.empty());
        auto data = zip.get(v.text);
        if (data.size() >= 8 && View{data}.u16(0) == 3)
            return node(*Xml(data), canvas, depth + 1);
        kind = "位图图标";
        return place(Decode(data, size), canvas);
    }
};
static Info ReadZip(Zip &zip, unsigned size) {
    Info out;
    try {
        Require(size > 0 && size <= 1024);
        Com com;
        auto manifest = Xml(zip.get("AndroidManifest.xml"));
        Require(manifest->name == "manifest");
        Resources resources;
        if (zip.entries.count("resources.arsc"))
            try {
                resources.parse(zip.get("resources.arsc"));
            } catch (...) {
                resources.values.clear();
            }
        out.package = Wide(manifest->attr("package").text);
        out.version = Wide(resources.resolve(manifest->attr("versionName")).text);
        out.valid = !out.package.empty();
        Renderer render{zip, resources};
        for (auto const &app : manifest->children)
            if (app->name == "application") {
                out.label = Wide(resources.resolve(app->attr("label")).text);
                for (auto const &key : {"icon", "roundIcon"})
                    try {
                        out.icon = render.drawable(app->attr(key), {size, size / 48.0});
                        out.iconKind = Wide(render.kind);
                        break;
                    } catch (...) {
                    }
            }
        if (out.label.empty())
            out.label = out.package;
        if (!out.icon)
            out.error = L"未能解析此 APK 的图标，使用默认图标。";
        if (!out.valid)
            out.error = L"APK 清单缺少包名。";
    } catch (...) {
        out.error = L"无法读取 APK，请确认安装包完整且未被其他程序占用。";
    }
    return out;
}
Info Read(std::wstring const &file, unsigned size) noexcept {
    try {
        Zip zip(file);
        return ReadZip(zip, size);
    } catch (...) {
        Info out;
        out.error = L"无法读取 APK，请确认安装包完整且未被其他程序占用。";
        return out;
    }
}
Info ReadStream(IStream *stream, unsigned size) noexcept {
    try {
        Zip zip(stream);
        return ReadZip(zip, size);
    } catch (...) {
        return {};
    }
}
std::wstring IconCachePath(std::wstring const &file, unsigned size) {
    auto absolute = fs::absolute(file).wstring();
    std::transform(absolute.begin(), absolute.end(), absolute.begin(), towlower);
    auto key = absolute + L"|" + std::to_wstring(fs::file_size(file)) + L"|" +
               std::to_wstring(fs::last_write_time(file).time_since_epoch().count()) +
               L"|icons-v2|" + std::to_wstring(size);
    uint64_t hash = 14695981039346656037ull;
    for (auto c : key) {
        hash ^= uint16_t(c);
        hash *= 1099511628211ull;
    }
    wchar_t local[32768];
    auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    Require(n && n < 32768);
    auto dir = fs::path(local) / L"MirrorLink" / L"icons" / L"apk";
    fs::create_directories(dir);
    TrimCache(dir.wstring());
    wchar_t name[40];
    swprintf_s(name, L"%016llx.png", hash);
    return (dir / name).wstring();
}
void TrimCache(std::wstring const &directory) noexcept {
    try {
        static std::mutex mutex;
        static std::map<std::wstring, ULONGLONG> last;
        std::lock_guard lock(mutex);
        auto now = GetTickCount64();
        if (last.count(directory) && now - last[directory] < 1800000)
            return;
        last[directory] = now;
        struct Entry {
            fs::path path;
            fs::file_time_type modified;
            uint64_t size;
        };
        std::vector<Entry> files;
        uint64_t bytes = 0;
        for (auto const &item : fs::directory_iterator(directory)) {
            if (!item.is_regular_file() || item.path().extension() != L".png")
                continue;
            auto size = item.file_size();
            files.push_back({item.path(), item.last_write_time(), size});
            bytes += size;
            if (files.size() > 10000)
                break;
        }
        std::sort(files.begin(), files.end(),
                  [](auto const &a, auto const &b) { return a.modified < b.modified; });
        size_t count = files.size();
        for (auto const &f : files) {
            if (count <= 2048 && bytes <= 64 * 1024 * 1024 &&
                fs::file_time_type::clock::now() - f.modified < std::chrono::hours(24 * 30))
                break;
            std::error_code ec;
            if (fs::remove(f.path, ec)) {
                --count;
                bytes -= f.size;
            }
        }
    } catch (...) {
    }
}
} // namespace apk
