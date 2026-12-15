#include <windows.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <atomic>
#include <algorithm>
#include <filesystem>
#include <string>
#include "Apk.h"

namespace {
constexpr CLSID clsid{0x089b6d2d, 0x6ff7, 0x48b7, {0xae, 0x9b, 0x5f, 0x64, 0xb6, 0x65, 0xb4, 0x82}};
std::atomic<long> objects{0}, locks{0};
HBITMAP Bitmap(apk::Image const &image) {
    if (!image)
        return nullptr;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width;
    info.bmiHeader.biHeight = -LONG(image.height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels{};
    auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (bitmap)
        memcpy(pixels, image.pixels.data(), image.pixels.size());
    return bitmap;
}
apk::Image Read(std::wstring const &file, unsigned size) {
    auto cache = apk::IconCachePath(file, size);
    auto image = apk::ReadImage(cache, size);
    if (!image) {
        image = apk::Read(file, size).icon;
        if (image) {
            auto temp = cache + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                        std::to_wstring(GetCurrentThreadId()) + L".tmp";
            if (apk::WritePng(image, temp))
                MoveFileExW(temp.c_str(), cache.c_str(), MOVEFILE_REPLACE_EXISTING);
            DeleteFileW(temp.c_str());
        }
    }
    return image;
}
HICON Icon(std::wstring const &file, unsigned size) {
    auto image = Read(file, std::clamp(size, 16u, 256u));
    auto bitmap = Bitmap(image);
    if (!bitmap)
        return nullptr;
    auto mask = CreateBitmap(image.width, image.height, 1, 1, nullptr);
    ICONINFO info{TRUE, 0, 0, mask, bitmap};
    auto icon = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(bitmap);
    return icon;
}
class Handler final : public IPersistFile,
                      public IExtractIconW,
                      public IInitializeWithFile,
                      public IInitializeWithStream,
                      public IThumbnailProvider {
    std::atomic<ULONG> refs{1};
    std::wstring file;
    IStream *stream{};

  public:
    Handler() { ++objects; }
    ~Handler() {
        if (stream)
            stream->Release();
        --objects;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id == IID_IUnknown || id == IID_IPersist || id == IID_IPersistFile)
            *out = static_cast<IPersistFile *>(this);
        else if (id == IID_IExtractIconW)
            *out = static_cast<IExtractIconW *>(this);
        else if (id == IID_IInitializeWithFile)
            *out = static_cast<IInitializeWithFile *>(this);
        else if (id == IID_IInitializeWithStream)
            *out = static_cast<IInitializeWithStream *>(this);
        else if (id == IID_IThumbnailProvider)
            *out = static_cast<IThumbnailProvider *>(this);
        else
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto n = --refs;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID *out) override {
        if (!out)
            return E_POINTER;
        *out = clsid;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsDirty() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Load(LPCOLESTR path, DWORD) override {
        try {
            if (!path || wcslen(path) > 32760)
                return E_INVALIDARG;
            file = path;
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
    HRESULT STDMETHODCALLTYPE Initialize(LPCWSTR path, DWORD mode) override {
        return Load(path, mode);
    }
    HRESULT STDMETHODCALLTYPE Initialize(IStream *input, DWORD mode) override {
        if (!input)
            return E_POINTER;
        if ((mode & 3) != STGM_READ)
            return STG_E_ACCESSDENIED;
        if (stream)
            return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        stream = input;
        stream->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Save(LPCOLESTR, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SaveCompleted(LPCOLESTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCurFile(LPOLESTR *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIconLocation(UINT, LPWSTR path, UINT count, int *index,
                                              UINT *flags) override {
        if (!path || !index || !flags)
            return E_POINTER;
        if (file.empty() || file.size() >= count)
            return E_FAIL;
        wcscpy_s(path, count, file.c_str());
        *index = 0;
        *flags = GIL_NOTFILENAME | GIL_PERINSTANCE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Extract(LPCWSTR, UINT, HICON *large, HICON *smallIcon,
                                      UINT sizes) override {
        if (large)
            *large = nullptr;
        if (smallIcon)
            *smallIcon = nullptr;
        try {
            if (large)
                *large = Icon(file, LOWORD(sizes) ? LOWORD(sizes) : 32);
            if (smallIcon)
                *smallIcon = Icon(file, HIWORD(sizes) ? HIWORD(sizes) : 16);
            return ((large && *large) || (smallIcon && *smallIcon)) ? S_OK : S_FALSE;
        } catch (...) {
            return S_FALSE;
        }
    }
    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT size, HBITMAP *bitmap,
                                           WTS_ALPHATYPE *alpha) override {
        if (!bitmap || !alpha)
            return E_POINTER;
        *bitmap = nullptr;
        *alpha = WTSAT_ARGB;
        try {
            auto image = stream ? apk::ReadStream(stream, std::clamp(size, 16u, 256u)).icon
                                : Read(file, std::clamp(size, 16u, 256u));
            *bitmap = Bitmap(image);
            return *bitmap ? S_OK : E_FAIL;
        } catch (...) {
            return E_FAIL;
        }
    }
};
class Factory final : public IClassFactory {
    std::atomic<ULONG> refs{1};

  public:
    Factory() { ++objects; }
    ~Factory() { --objects; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IClassFactory)
            return E_NOINTERFACE;
        *out = static_cast<IClassFactory *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto n = --refs;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID id, void **out) override {
        if (outer)
            return CLASS_E_NOAGGREGATION;
        auto p = new (std::nothrow) Handler;
        if (!p)
            return E_OUTOFMEMORY;
        auto hr = p->QueryInterface(id, out);
        p->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL value) override {
        if (value)
            ++locks;
        else
            --locks;
        return S_OK;
    }
};
} // namespace
STDAPI DllGetClassObject(REFCLSID id, REFIID iid, void **out) {
    if (id != clsid)
        return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = new (std::nothrow) Factory;
    if (!factory)
        return E_OUTOFMEMORY;
    auto hr = factory->QueryInterface(iid, out);
    factory->Release();
    return hr;
}
STDAPI DllCanUnloadNow() { return objects == 0 && locks == 0 ? S_OK : S_FALSE; }
