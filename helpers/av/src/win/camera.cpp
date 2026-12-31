// Cameras, by Media Foundation, and the plain rules for choosing and copying their pictures.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

enum class PictureKind { None, Nv12, Yuy2, Mjpg, Rgb32 };

struct NativePicture {
    PictureKind kind = PictureKind::None;
    int width = 0, height = 0;
    int rate_num = 0, rate_den = 0;
};

double rate_of(const NativePicture& p)
{
    return p.rate_den > 0 ? double(p.rate_num) / double(p.rate_den) : 0;
}

// A native picture as it lies in memory: `base` is the lowest-addressed byte, `size` is how much
// there is, and `pitch` is the signed stride (negative when the rows run bottom-up).
struct RawBuffer {
    const uint8_t* base = nullptr;
    size_t size = 0;
    int pitch = 0;
};

// Where one of our pictures goes: top-down rows and positive strides.
struct CopyTarget {
    uint8_t* plane0 = nullptr;
    int stride0 = 0;
    uint8_t* plane1 = nullptr;  // NV12's interleaved colour plane
    int stride1 = 0;
};

size_t row_bytes(PictureKind kind, int width)
{
    switch (kind) {
    case PictureKind::Nv12: return size_t(width);
    case PictureKind::Yuy2: return size_t(width) * 2;
    case PictureKind::Rgb32: return size_t(width) * 4;
    default: return 0;
    }
}

bool valid_shape(PictureKind kind, int width, int height)
{
    if (width < 1 || height < 1 || width > 16384 || height > 16384) return false;
    switch (kind) {
    case PictureKind::Nv12: return width >= 2 && height >= 2 && !(width & 1) && !(height & 1);
    case PictureKind::Yuy2: return width >= 2 && !(width & 1);
    case PictureKind::Rgb32: return true;
    default: return false;
    }
}

// Bytes needed by a picture with this stride, or 0 if the stride cannot carry the rows.
size_t picture_span(PictureKind kind, int width, int height, int pitch)
{
    if (!valid_shape(kind, width, height) || pitch == 0) return 0;
    uint64_t ap = pitch < 0 ? uint64_t(-int64_t(pitch)) : uint64_t(pitch);
    uint64_t row = row_bytes(kind, width);
    if (ap < row) return 0;
    uint64_t span = 0;
    if (kind == PictureKind::Nv12) {
        uint64_t chroma = uint64_t(height / 2);
        span = uint64_t(height) * ap + (chroma - 1) * ap + row;
    }
    else span = (uint64_t(height) - 1) * ap + row;
    if (span < row || span > SIZE_MAX) return 0;
    return size_t(span);
}

bool copy_picture(PictureKind kind, int width, int height, const RawBuffer& src, const CopyTarget& dst)
{
    size_t need = picture_span(kind, width, height, src.pitch);
    if (!need || !src.base || src.size < need) return false;
    size_t row = row_bytes(kind, width);
    uint64_t ap = src.pitch < 0 ? uint64_t(-int64_t(src.pitch)) : uint64_t(src.pitch);
    if (kind == PictureKind::Nv12) {
        if (!dst.plane0 || !dst.plane1 || dst.stride0 < int(row) || dst.stride1 < int(row)) return false;
    }
    else if (!dst.plane0 || dst.stride0 < int(row)) return false;
    for (int y = 0; y < height; ++y) {
        uint64_t at = src.pitch > 0 ? uint64_t(y) * ap : uint64_t(height - 1 - y) * ap;
        memcpy(dst.plane0 + size_t(y) * size_t(dst.stride0), src.base + at, row);
    }
    if (kind == PictureKind::Nv12) {
        const uint8_t* uv = src.base + uint64_t(height) * ap;
        int chroma = height / 2;
        for (int y = 0; y < chroma; ++y) {
            uint64_t at = src.pitch > 0 ? uint64_t(y) * ap : uint64_t(chroma - 1 - y) * ap;
            memcpy(dst.plane1 + size_t(y) * size_t(dst.stride1), uv + at, row);
        }
    }
    return true;
}

int kind_rank(PictureKind kind, bool large)
{
    if (large) {
        switch (kind) {
        case PictureKind::Mjpg: return 0;
        case PictureKind::Nv12: return 1;
        case PictureKind::Yuy2: return 2;
        case PictureKind::Rgb32: return 3;
        case PictureKind::None: break;
        }
    }
    else {
        switch (kind) {
        case PictureKind::Nv12: return 0;
        case PictureKind::Yuy2: return 1;
        case PictureKind::Rgb32: return 2;
        case PictureKind::Mjpg: return 3;
        case PictureKind::None: break;
        }
    }
    return 4;
}

// Never takes a type smaller than the ask in size or rate while a type that is not smaller exists.
int pick_by_size_rate(const std::vector<NativePicture>& types, std::vector<int> pick, int want_w, int want_h, int want_fps)
{
    if (pick.empty()) return -1;
    std::vector<int> keep;
    for (int i : pick)
        if (types[size_t(i)].width >= want_w && types[size_t(i)].height >= want_h) keep.push_back(i);
    if (!keep.empty()) pick = std::move(keep);
    keep.clear();
    for (int i : pick)
        if (rate_of(types[size_t(i)]) >= want_fps) keep.push_back(i);
    if (!keep.empty()) pick = std::move(keep);
    auto area = [&](int i) { return int64_t(types[size_t(i)].width) * types[size_t(i)].height; };
    int best = pick.front();
    double best_score = 0;
    for (size_t n = 0; n < pick.size(); ++n) {
        int i = pick[n];
        const auto& t = types[size_t(i)];
        double score = std::abs(t.width - want_w) / double(want_w) + std::abs(t.height - want_h) / double(want_h)
                     + std::abs(rate_of(t) - want_fps) / double(want_fps);
        if (!n) best_score = score;
        else if (score < best_score - 1e-12
                 || (std::abs(score - best_score) <= 1e-12
                     && (area(i) > area(best) || (area(i) == area(best) && rate_of(t) > rate_of(types[size_t(best)]))))) {
            best = i;
            best_score = score;
        }
    }
    return best;
}

// Index of the native type to ask for, or -1 when the camera offers no kind we read ourselves.
int choose_type(const std::vector<NativePicture>& types, int want_w, int want_h, int want_fps)
{
    if (types.empty() || want_w <= 0 || want_h <= 0 || want_fps <= 0) return -1;
    bool large = int64_t(want_w) * want_h > 640 * 480;
    int best_rank = 4;
    for (auto& t : types) best_rank = std::min(best_rank, kind_rank(t.kind, large));
    if (best_rank == 4) return -1;
    std::vector<int> pick;
    for (int i = 0; i < int(types.size()); ++i)
        if (kind_rank(types[size_t(i)].kind, large) == best_rank) pick.push_back(i);
    return pick_by_size_rate(types, std::move(pick), want_w, want_h, want_fps);
}

// For a camera that offers only other compressed or planar kinds: the closest size and rate to convert from.
int choose_any_type(const std::vector<NativePicture>& types, int want_w, int want_h, int want_fps)
{
    if (types.empty() || want_w <= 0 || want_h <= 0 || want_fps <= 0) return -1;
    std::vector<int> all(types.size());
    for (size_t i = 0; i < types.size(); ++i) all[i] = int(i);
    return pick_by_size_rate(types, std::move(all), want_w, want_h, want_fps);
}

} // namespace

#ifdef _WIN32

#include "video.hpp"
#include "win.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
}
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {

const GUID kIidUnknown{0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
const GUID kIidSourceReaderCallback{0xdeec8d99, 0xfa1d, 0x4d82, {0x84, 0xc2, 0x2c, 0x89, 0x69, 0x94, 0x48, 0x67}};
const GUID kIidMediaSource{0x279a808d, 0xaec7, 0x40c8, {0x9c, 0x6b, 0xa6, 0xb4, 0x92, 0xc7, 0x8a, 0x66}};
const GUID kIid2DBuffer{0x7dc9d5f9, 0x9ed9, 0x44ec, {0x9b, 0xbf, 0x06, 0x00, 0xbb, 0x58, 0x9f, 0xbb}};
const GUID kMediaTypeVideo{0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kFormatNv12{0x3231564e, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kFormatYuy2{0x32595559, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kFormatMjpg{0x47504a4d, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kFormatRgb32{0x00000016, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

const GUID kAttrSourceType{0xc60ac5fe, 0x252a, 0x478f, {0xa0, 0xef, 0xbc, 0x8f, 0xa5, 0xf7, 0xca, 0xd3}};
const GUID kAttrSourceTypeVidcap{0x8ac3587a, 0x4ae7, 0x42d8, {0x99, 0xe0, 0x0a, 0x60, 0x13, 0xee, 0xf9, 0x0f}};
const GUID kAttrFriendlyName{0x60d0e559, 0x52f8, 0x4fa2, {0xbb, 0xce, 0xac, 0xdb, 0x34, 0xa8, 0xec, 0x01}};
const GUID kAttrSymbolicLink{0x58f0aad8, 0x22bf, 0x4f8a, {0xbb, 0x3d, 0xd2, 0xc4, 0x97, 0x8c, 0x6e, 0x2f}};
const GUID kMtMajorType{0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
const GUID kMtSubtype{0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
const GUID kMtFrameSize{0x1652c33d, 0xd6b2, 0x4012, {0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d}};
const GUID kMtFrameRate{0xc459a2e8, 0x3d2c, 0x4e44, {0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0}};
const GUID kMtDefaultStride{0x644b4e48, 0x1e02, 0x4516, {0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6}};
const GUID kMtNominalRange{0xc21b8ee5, 0xb956, 0x4071, {0x8d, 0xaf, 0x32, 0x5e, 0xdf, 0x5c, 0xab, 0x11}};
const GUID kAttrAsyncCallback{0x1e3dbeac, 0xbb43, 0x4c35, {0xb5, 0x07, 0xcd, 0x64, 0x44, 0x64, 0xc9, 0x65}};
const GUID kAttrVideoProcessing{0xfb394f3d, 0xccf1, 0x42ee, {0xbb, 0xb3, 0xf9, 0xb8, 0x45, 0xd5, 0x68, 0x1d}};
const GUID kAttrDisconnectSource{0x56b67165, 0x219e, 0x456d, {0xa2, 0x2e, 0x2d, 0x30, 0x04, 0xc7, 0xfe, 0x56}};

bool same_guid(REFGUID a, REFGUID b)
{
    return memcmp(&a, &b, sizeof(GUID)) == 0;
}

const char* const kPrivacy = "Windows does not let desktop programs use the camera (Settings, Privacy, Camera).";

struct MfApi {
    using StartupFn = HRESULT (WINAPI*)(ULONG, DWORD);
    using ShutdownFn = HRESULT (WINAPI*)();
    using CreateAttributesFn = HRESULT (WINAPI*)(IMFAttributes**, UINT32);
    using CreateMediaTypeFn = HRESULT (WINAPI*)(IMFMediaType**);
    using EnumDeviceSourcesFn = HRESULT (WINAPI*)(IMFAttributes*, IMFActivate***, UINT32*);
    using CreateSourceReaderFn = HRESULT (WINAPI*)(IMFMediaSource*, IMFAttributes*, IMFSourceReader**);
    bool ok = false;
    StartupFn startup = nullptr;
    ShutdownFn shutdown = nullptr;
    CreateAttributesFn create_attributes = nullptr;
    CreateMediaTypeFn create_media_type = nullptr;
    EnumDeviceSourcesFn enum_devices = nullptr;
    CreateSourceReaderFn create_reader = nullptr;
};

template <class F>
bool load_proc(HMODULE dll, const char* name, F& out)
{
    out = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
    return out != nullptr;
}

// Media Foundation is an optional feature pack on Windows N: load it ourselves, and never import it.
const MfApi& mf()
{
    static const MfApi api = [] {
        MfApi a;
        HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE mf_dll = LoadLibraryExW(L"mf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!plat || !mf_dll || !rw) return a;
        a.ok = load_proc(plat, "MFStartup", a.startup) && load_proc(plat, "MFShutdown", a.shutdown)
            && load_proc(plat, "MFCreateAttributes", a.create_attributes) && load_proc(plat, "MFCreateMediaType", a.create_media_type)
            && load_proc(mf_dll, "MFEnumDeviceSources", a.enum_devices)
            && load_proc(rw, "MFCreateSourceReaderFromMediaSource", a.create_reader);
        return a;
    }();
    return api;
}

// Keeps COM's shared apartment alive while a camera is open, whichever of our threads come and go.
class MtaHold {
  public:
    MtaHold() : good_(SUCCEEDED(CoIncrementMTAUsage(&cookie_))) {}
    ~MtaHold() { if (good_) CoDecrementMTAUsage(cookie_); }
    MtaHold(const MtaHold&) = delete;

  private:
    CO_MTA_USAGE_COOKIE cookie_{};
    bool good_;
};

class MfUse {
  public:
    MfUse() : api_(mf()) { ok_ = api_.ok && SUCCEEDED(api_.startup(MF_VERSION, MFSTARTUP_FULL)); }
    ~MfUse() { if (ok_) api_.shutdown(); }
    MfUse(const MfUse&) = delete;
    explicit operator bool() const { return ok_; }

  private:
    const MfApi& api_;
    bool ok_ = false;
};

template <class T>
Com<T> adopt(T* p)
{
    Com<T> c;
    *reinterpret_cast<T**>(c.out_void()) = p;
    return c;
}

bool busy(HRESULT hr)
{
    return hr == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED || hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)
        || hr == HRESULT_FROM_WIN32(ERROR_BUSY) || hr == HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION);
}

std::string open_failure(HRESULT hr)
{
    if (hr == E_ACCESSDENIED) return kPrivacy;
    if (busy(hr)) return "Another program is using the camera.";
    return "The camera could not be opened.";
}

std::string with_fallback(HRESULT hr, const char* other)
{
    if (hr == E_ACCESSDENIED) return kPrivacy;
    if (busy(hr)) return "Another program is using the camera.";
    return other;
}

std::wstring attr_string(IMFAttributes* a, REFGUID key)
{
    WCHAR* text = nullptr;
    UINT32 len = 0;
    if (FAILED(a->GetAllocatedString(key, &text, &len)) || !text) return {};
    std::wstring out(text);
    CoTaskMemFree(text);
    return out;
}

std::vector<Com<IMFActivate>> video_devices(const MfApi& api, HRESULT* result)
{
    std::vector<Com<IMFActivate>> out;
    Com<IMFAttributes> search;
    if (FAILED(api.create_attributes(search.out(), 1)) || !search) {
        if (result) *result = E_FAIL;
        return out;
    }
    if (FAILED(search->SetGUID(kAttrSourceType, kAttrSourceTypeVidcap))) {
        if (result) *result = E_FAIL;
        return out;
    }
    IMFActivate** array = nullptr;
    UINT32 count = 0;
    HRESULT hr = api.enum_devices(search.get(), &array, &count);
    if (result) *result = hr;
    if (FAILED(hr) || !array) {
        if (array) CoTaskMemFree(array);
        return out;
    }
    for (UINT32 i = 0; i < count; ++i) {
        if (!array[i]) continue;
        out.push_back(adopt(array[i]));
        array[i] = nullptr;
    }
    CoTaskMemFree(array);
    return out;
}

PictureKind kind_of(REFGUID sub)
{
    if (same_guid(sub, kFormatNv12)) return PictureKind::Nv12;
    if (same_guid(sub, kFormatYuy2)) return PictureKind::Yuy2;
    if (same_guid(sub, kFormatMjpg)) return PictureKind::Mjpg;
    if (same_guid(sub, kFormatRgb32)) return PictureKind::Rgb32;
    return PictureKind::None;
}

bool parse_native(IMFMediaType* type, NativePicture& out)
{
    GUID major{};
    GUID sub{};
    if (FAILED(type->GetGUID(kMtMajorType, &major)) || !same_guid(major, kMediaTypeVideo)) return false;
    if (FAILED(type->GetGUID(kMtSubtype, &sub))) return false;
    UINT64 size = 0;
    if (FAILED(type->GetUINT64(kMtFrameSize, &size))) return false;
    int64_t w = int64_t(size >> 32), h = int64_t(size & 0xffffffff);
    if (w < 2 || h < 2 || w > 16384 || h > 16384) return false;
    out.kind = kind_of(sub);
    if (out.kind == PictureKind::Nv12 && ((w & 1) || (h & 1))) out.kind = PictureKind::None;
    if (out.kind == PictureKind::Yuy2 && (w & 1)) out.kind = PictureKind::None;
    out.width = int(w);
    out.height = int(h);
    UINT64 rate = 0;
    if (SUCCEEDED(type->GetUINT64(kMtFrameRate, &rate))) {
        out.rate_num = int(rate >> 32);
        out.rate_den = int(rate & 0xffffffff);
    }
    return true;
}

struct Layout {
    PictureKind kind = PictureKind::None;
    int width = 0, height = 0, stride = 0;
    bool full = false;
};

int minimum_stride(PictureKind kind, int width)
{
    switch (kind) {
    case PictureKind::Nv12: return width;
    case PictureKind::Yuy2: return width * 2;
    case PictureKind::Rgb32: return width * 4;
    default: return 0;
    }
}

bool read_layout(IMFMediaType* type, Layout& out)
{
    NativePicture picture;
    if (!parse_native(type, picture) || picture.kind == PictureKind::None) return false;
    out.kind = picture.kind;
    out.width = picture.width;
    out.height = picture.height;
    out.stride = minimum_stride(out.kind, out.width);
    UINT32 raw = 0;
    if (SUCCEEDED(type->GetUINT32(kMtDefaultStride, &raw))) {
        int stride = int(int32_t(raw));
        if (stride) out.stride = stride;
    }
    out.full = false;
    UINT32 range = 0;
    if (SUCCEEDED(type->GetUINT32(kMtNominalRange, &range))) out.full = range == MFNominalRange_0_255;
    return true;
}

const char* kind_name(PictureKind kind)
{
    switch (kind) {
    case PictureKind::Nv12: return "NV12";
    case PictureKind::Yuy2: return "YUY2";
    case PictureKind::Mjpg: return "MJPG";
    case PictureKind::Rgb32: return "RGB32";
    default: return "none";
    }
}

// The source reader's callback. It lives by its own reference count because Media Foundation may
// call it once more while a reader is being released.
class ReaderSink final : public IMFSourceReaderCallback {
  public:
    struct Item {
        HRESULT status = S_OK;
        DWORD flags = 0;
        Com<IMFSample> sample;
    };

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (!out) return E_POINTER;
        if (same_guid(id, kIidUnknown) || same_guid(id, kIidSourceReaderCallback)) {
            *out = static_cast<IMFSourceReaderCallback*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG left = ULONG(refs_.fetch_sub(1) - 1);
        if (!left) delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE OnReadSample(HRESULT status, DWORD, DWORD flags, LONGLONG, IMFSample* sample) override
    {
        AddRef();
        std::unique_lock lock(m_);
        ++active_;
        if (!halted_) {
            Item item;
            item.status = status;
            item.flags = flags;
            if (sample) {
                sample->AddRef();
                item.sample = adopt(sample);
            }
            if (queue_.size() >= 4) queue_.pop_front();
            queue_.push_back(std::move(item));
            if (SUCCEEDED(status) && !(flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) && reader_) {
                HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, nullptr, nullptr, nullptr);
                if (FAILED(hr)) {
                    Item bad;
                    bad.status = hr;
                    if (queue_.size() >= 4) queue_.pop_front();
                    queue_.push_back(std::move(bad));
                }
            }
        }
        lock.unlock();
        cv_.notify_all();
        lock.lock();
        --active_;
        bool quiet = active_ == 0;
        lock.unlock();
        if (quiet) cv_.notify_all();
        Release();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnFlush(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }

    void attach(IMFSourceReader* reader)
    {
        std::lock_guard lock(m_);
        reader_ = reader;
        halted_ = false;
    }
    HRESULT start()
    {
        std::lock_guard lock(m_);
        if (!reader_) return E_FAIL;
        return reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, nullptr, nullptr, nullptr);
    }
    void halt()
    {
        {
            std::lock_guard lock(m_);
            halted_ = true;
            reader_ = nullptr;
            queue_.clear();
        }
        cv_.notify_all();
    }
    // 1 for an item, 0 when the deadline passed, -1 when stopping or halted.
    int next(Item& out, int64_t deadline, const std::atomic<bool>& stopping)
    {
        std::unique_lock lock(m_);
        for (;;) {
            if (stopping.load() || halted_) return -1;
            int64_t now = now_us();
            if (now >= deadline) return 0;
            if (!queue_.empty()) {
                out = std::move(queue_.front());
                queue_.pop_front();
                return 1;
            }
            cv_.wait_for(lock, std::chrono::microseconds(deadline - now), [&] {
                return stopping.load() || halted_ || !queue_.empty();
            });
        }
    }
    bool current_type(IMFMediaType** type)
    {
        std::lock_guard lock(m_);
        if (!reader_) return false;
        return SUCCEEDED(reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, type));
    }
    void wait_idle(int ms)
    {
        std::unique_lock lock(m_);
        cv_.wait_for(lock, std::chrono::milliseconds(ms), [&] { return active_ == 0; });
    }

  private:
    std::atomic<ULONG> refs_{1};
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    IMFSourceReader* reader_ = nullptr;
    bool halted_ = false;
    int active_ = 0;
};

class WinCam : public Camera {
  public:
    WinCam(Got got, Gone gone);
    ~WinCam() override;
    bool open(const std::string& device, int want_w, int want_h, int want_fps, std::string& why);

  private:
    void run();
    bool picture_from_sample(IMFSample* sample, AVFrame* frame);
    bool deliver_jpeg(IMFSample* sample, AVFrame* frame, AVPacket* pkt);
    void refresh_layout();

    Got got_;
    Gone gone_;
    MtaHold com_;
    std::unique_ptr<MfUse> mf_;
    Com<ReaderSink> sink_;
    Com<IMFMediaSource> source_;
    Com<IMFSourceReader> reader_;
    Layout layout_;
    AVCodecContext* jpeg_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    bool started_ = false;
};

WinCam::WinCam(Got got, Gone gone) : got_(std::move(got)), gone_(std::move(gone)), mf_(std::make_unique<MfUse>())
{
    sink_ = adopt(new ReaderSink);
}

HRESULT start_reader(const MfApi& api, IMFSourceReader** reader, IMFMediaSource* source, ReaderSink* sink, bool convert)
{
    Com<IMFAttributes> attrs;
    if (FAILED(api.create_attributes(attrs.out(), 3)) || !attrs) return E_FAIL;
    if (FAILED(attrs->SetUnknown(kAttrAsyncCallback, static_cast<IUnknown*>(sink)))) return E_FAIL;
    if (FAILED(attrs->SetUINT32(kAttrDisconnectSource, 1))) return E_FAIL;
    if (convert && FAILED(attrs->SetUINT32(kAttrVideoProcessing, 1))) return E_FAIL;
    return api.create_reader(source, attrs.get(), reader);
}

WinCam::~WinCam()
{
    Mta mta;
    stopping_ = true;
    if (sink_) sink_->halt();
    if (started_ && reader_) reader_->Flush(MF_SOURCE_READER_ALL_STREAMS);
    if (source_) source_->Shutdown();
    if (sink_) sink_->wait_idle(400);
    reader_.reset();
    source_.reset();
    if (thread_.joinable()) thread_.join();
    if (jpeg_) {
        close_codec(jpeg_);
        jpeg_ = nullptr;
    }
    sink_.reset();
    mf_.reset();
}

bool WinCam::open(const std::string& device, int want_w, int want_h, int want_fps, std::string& why)
{
    const MfApi& api = mf();
    if (!mf_ || !*mf_) {
        why = device.empty() ? "There is no camera." : "There is no such camera.";
        return false;
    }
    HRESULT enum_hr = S_OK;
    auto devices = video_devices(api, &enum_hr);
    if (enum_hr == E_ACCESSDENIED) {
        why = kPrivacy;
        return false;
    }
    std::wstring wanted = wide(device);
    Com<IMFActivate> chosen;
    for (auto& d : devices) {
        if (!d) continue;
        if (device.empty() || attr_string(d.get(), kAttrSymbolicLink) == wanted) {
            chosen = d;
            break;
        }
    }
    devices.clear();
    if (!chosen) {
        why = device.empty() ? "There is no camera." : "There is no such camera.";
        return false;
    }
    HRESULT hr = chosen->ActivateObject(kIidMediaSource, source_.out_void());
    if (FAILED(hr) || !source_) {
        why = open_failure(hr);
        return false;
    }
    hr = start_reader(api, reader_.out(), source_.get(), sink_.get(), false);
    if (FAILED(hr) || !reader_) {
        why = open_failure(hr);
        return false;
    }
    std::vector<Com<IMFMediaType>> native_media;
    std::vector<NativePicture> native_pictures;
    for (DWORD i = 0; i < 512; ++i) {
        Com<IMFMediaType> type;
        if (FAILED(reader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, type.out())) || !type) break;
        NativePicture picture;
        if (!parse_native(type.get(), picture)) continue;
        native_pictures.push_back(picture);
        native_media.push_back(std::move(type));
    }
    int pick = choose_type(native_pictures, want_w, want_h, want_fps);
    if (pick >= 0) {
        hr = reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, native_media[size_t(pick)].get());
        if (FAILED(hr)) {
            why = with_fallback(hr, "The camera refused the picture size.");
            return false;
        }
    }
    else {
        // Only kinds we do not read ourselves: let the source reader turn them into NV12.
        reader_.reset();
        hr = start_reader(api, reader_.out(), source_.get(), sink_.get(), true);
        if (FAILED(hr) || !reader_) {
            why = "The camera has no kind of picture we understand.";
            return false;
        }
        int any = choose_any_type(native_pictures, want_w, want_h, want_fps);
        int tw = want_w, th = want_h, num = want_fps, den = 1;
        IMFMediaType* source_type = nullptr;
        if (any >= 0) {
            const auto& t = native_pictures[size_t(any)];
            tw = t.width;
            th = t.height;
            if (t.rate_num > 0 && t.rate_den > 0) {
                num = t.rate_num;
                den = t.rate_den;
            }
            source_type = native_media[size_t(any)].get();
        }
        tw &= ~1;
        th &= ~1;
        if (tw < 2 || th < 2 || tw > 16384 || th > 16384 || num <= 0 || den <= 0) {
            why = "The camera has no kind of picture we understand.";
            return false;
        }
        Com<IMFMediaType> target;
        if (FAILED(api.create_media_type(target.out())) || !target) {
            why = "The camera could not be opened.";
            return false;
        }
        target->SetGUID(kMtMajorType, kMediaTypeVideo);
        target->SetGUID(kMtSubtype, kFormatNv12);
        target->SetUINT64(kMtFrameSize, (uint64_t(uint32_t(tw)) << 32) | uint32_t(th));
        target->SetUINT64(kMtFrameRate, (uint64_t(uint32_t(num)) << 32) | uint32_t(den));
        if (source_type) {
            UINT32 range = 0;
            if (SUCCEEDED(source_type->GetUINT32(kMtNominalRange, &range)) && range)
                target->SetUINT32(kMtNominalRange, range);
        }
        hr = reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, target.get());
        if (FAILED(hr)) {
            why = with_fallback(hr, "The camera has no kind of picture we understand.");
            return false;
        }
    }
    Com<IMFMediaType> current;
    if (FAILED(reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, current.out())) || !current
        || !read_layout(current.get(), layout_)) {
        why = "The camera has no kind of picture we understand.";
        return false;
    }
    if (layout_.kind == PictureKind::Mjpg) {
        jpeg_ = open_decoder(AV_CODEC_ID_MJPEG, nullptr, true);
        if (!jpeg_) {
            why = "The camera's pictures cannot be decoded.";
            return false;
        }
    }
    sink_->attach(reader_.get());
    hr = sink_->start();
    if (FAILED(hr)) {
        why = open_failure(hr);
        return false;
    }
    started_ = true;
    thread_ = std::thread([this] { run(); });
    say("camera: %dx%d %s", layout_.width, layout_.height, kind_name(layout_.kind));
    return true;
}

void WinCam::refresh_layout()
{
    Com<IMFMediaType> type;
    if (!sink_->current_type(type.out()) || !type) return;
    Layout next;
    if (!read_layout(type.get(), next)) return;
    PictureKind old = layout_.kind;
    layout_ = next;
    if (layout_.kind != old) {
        if (old == PictureKind::Mjpg) {
            close_codec(jpeg_);
            jpeg_ = nullptr;
        }
        if (layout_.kind == PictureKind::Mjpg && !jpeg_) jpeg_ = open_decoder(AV_CODEC_ID_MJPEG, nullptr, true);
    }
}

bool WinCam::picture_from_sample(IMFSample* sample, AVFrame* frame)
{
    Com<IMFMediaBuffer> buffer;
    if (FAILED(sample->GetBufferByIndex(0, buffer.out())) || !buffer) return false;
    AVPixelFormat format = AV_PIX_FMT_NONE;
    switch (layout_.kind) {
    case PictureKind::Nv12: format = AV_PIX_FMT_NV12; break;
    case PictureKind::Yuy2: format = AV_PIX_FMT_YUYV422; break;
    case PictureKind::Rgb32: format = AV_PIX_FMT_BGR0; break;
    default: return false;
    }
    av_frame_unref(frame);
    frame->format = format;
    frame->width = layout_.width;
    frame->height = layout_.height;
    frame->color_range = layout_.full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(frame, 0) < 0) {
        av_frame_unref(frame);
        return false;
    }
    CopyTarget dst;
    dst.plane0 = frame->data[0];
    dst.stride0 = frame->linesize[0];
    if (layout_.kind == PictureKind::Nv12) {
        dst.plane1 = frame->data[1];
        dst.stride1 = frame->linesize[1];
    }
    bool ok = false;
    Com<IMF2DBuffer> two_d;
    if (SUCCEEDED(buffer->QueryInterface(kIid2DBuffer, two_d.out_void())) && two_d) {
        BYTE* scan = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(two_d->Lock2D(&scan, &pitch)) && scan && pitch) {
            size_t span = picture_span(layout_.kind, layout_.width, layout_.height, int(pitch));
            if (span) {
                const uint8_t* base = scan;
                if (pitch < 0) base = scan + int64_t(pitch) * (layout_.height - 1);
                RawBuffer raw{base, span, int(pitch)};
                ok = copy_picture(layout_.kind, layout_.width, layout_.height, raw, dst);
            }
            two_d->Unlock2D();
        }
    }
    else {
        BYTE* data = nullptr;
        DWORD most = 0, used = 0;
        if (SUCCEEDED(buffer->Lock(&data, &most, &used)) && data) {
            RawBuffer raw{data, size_t(used), layout_.stride};
            ok = copy_picture(layout_.kind, layout_.width, layout_.height, raw, dst);
            buffer->Unlock();
        }
    }
    if (!ok) {
        av_frame_unref(frame);
        return false;
    }
    bool delivered = false;
    if (!stopping_) {
        got_(frame);
        delivered = true;
    }
    av_frame_unref(frame);
    return delivered;
}

bool WinCam::deliver_jpeg(IMFSample* sample, AVFrame* frame, AVPacket* pkt)
{
    if (!jpeg_ || stopping_) return false;
    Com<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(buffer.out())) || !buffer) return false;
    BYTE* data = nullptr;
    DWORD most = 0, used = 0;
    if (FAILED(buffer->Lock(&data, &most, &used)) || !data) return false;
    bool any = false;
    if (used >= 4 && used <= (64u << 20) && av_new_packet(pkt, int(used)) == 0) {
        memcpy(pkt->data, data, used);
        buffer->Unlock();
        data = nullptr;
        if (avcodec_send_packet(jpeg_, pkt) == 0)
            while (avcodec_receive_frame(jpeg_, frame) == 0) {
                frame->color_range = AVCOL_RANGE_JPEG;
                if (!stopping_) {
                    got_(frame);
                    any = true;
                }
                av_frame_unref(frame);
                if (stopping_) break;
            }
        av_packet_unref(pkt);
    }
    if (data) buffer->Unlock();
    return any;
}

void WinCam::run()
{
    Mta mta;
    name_thread("av-camera");
    AVFrame* frame = av_frame_alloc();
    AVFrame* decoded = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    if (!frame || !decoded || !pkt) {
        if (!stopping_) gone_("The camera stopped.");
        av_packet_free(&pkt);
        av_frame_free(&decoded);
        av_frame_free(&frame);
        return;
    }
    int64_t last = now_us();
    ReaderSink::Item item;
    while (!stopping_) {
        int w = sink_->next(item, last + 5000000, stopping_);
        if (w < 0) break;
        if (w == 0) {
            if (!stopping_) gone_("The camera stopped.");
            sink_->halt();
            break;
        }
        if (stopping_) break;
        if (FAILED(item.status)) {
            if (!stopping_) gone_(with_fallback(item.status, "The camera stopped."));
            sink_->halt();
            break;
        }
        if (item.flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (!stopping_) gone_("The camera stopped.");
            sink_->halt();
            break;
        }
        if (item.flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) refresh_layout();
        if (!item.sample) continue;
        bool got_one = false;
        if (layout_.kind == PictureKind::Mjpg)
            got_one = frame && decoded && pkt && deliver_jpeg(item.sample.get(), decoded, pkt);
        else if (frame)
            got_one = picture_from_sample(item.sample.get(), frame);
        if (got_one) last = now_us();
    }
    av_packet_free(&pkt);
    av_frame_free(&decoded);
    av_frame_free(&frame);
}

} // namespace

std::vector<CameraName> cameras()
{
    std::vector<CameraName> out;
    Mta mta;
    MfUse mf_use;
    if (!mf_use) return out;
    const MfApi& api = mf();
    auto devices = video_devices(api, nullptr);
    for (auto& device : devices) {
        CameraName name;
        name.id = narrow(attr_string(device.get(), kAttrSymbolicLink));
        name.name = narrow(attr_string(device.get(), kAttrFriendlyName));
        out.push_back(std::move(name));
    }
    return out;
}

std::unique_ptr<Camera> open_camera(const std::string& device, int w, int h, int fps, Camera::Got got, Camera::Gone gone, std::string& why)
{
    if (testing() && device.empty()) return open_pattern(w, h, fps, std::move(got), std::move(gone));
    Mta mta;
    auto cam = std::make_unique<WinCam>(std::move(got), std::move(gone));
    if (!cam->open(device, w, h, fps, why)) return nullptr;
    return cam;
}

#endif
