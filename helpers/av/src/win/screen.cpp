// The screen: Windows.Graphics.Capture hands out pictures of the source the panel chose.
#include "../video.hpp"
#include "win.hpp"
#include "screens.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

extern "C" {
#include <libavutil/frame.h>
}
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace {

// Their IIDs are from windows.graphics.capture.idl.
const IID kIidUnknown = {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const IID kIidAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
const IID kIidClosable = {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
const IID kIidCaptureItem = {0x79c3f95b, 0x31f7, 0x4ec2, {0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60}};
const IID kIidItemInterop = {0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
const IID kIidPoolStatics2 = {0x589b103f, 0x6bbc, 0x5df5, {0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5}};
const IID kIidSessionStatics = {0x2224a540, 0x5974, 0x49aa, {0xb2, 0x32, 0x08, 0x82, 0x53, 0x6f, 0x4c, 0xb5}};
const IID kIidSession2 = {0x2c39ae40, 0x7d2e, 0x5044, {0x80, 0x4e, 0x8b, 0x67, 0x99, 0xd4, 0xcf, 0x9e}};
const IID kIidDxgiAccess = {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};
const IID kIidDirect3DDevice = {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};
const IID kIidDxgiDevice = {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
const IID kIidTexture2D = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
const IID kIidFrameHandler = {0x51a947f7, 0x79cf, 0x5a3e, {0xa3, 0xa5, 0x12, 0x89, 0xcf, 0xa6, 0xdf, 0xe8}};
const IID kIidClosedHandler = {0xe9c610c0, 0xa68c, 0x5bd9, {0x80, 0x21, 0x85, 0x89, 0x34, 0x6e, 0xee, 0xe2}};

const char* const kNoShare = "This Windows can not share the screen; it takes Windows 10 version 1903 or newer.";
const char* const kNothing = "Nothing was chosen.";
const char* const kGone = "That window is not there any more.";

using CaptureItem = ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
using CaptureFrame = ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame;
using CapturePool = ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool;
using CaptureSession = ABI::Windows::Graphics::Capture::IGraphicsCaptureSession;
using Direct3DDevice = ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using Direct3DSurface = ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
using DxgiAccess = Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;

struct Win {
    HMODULE d3d11 = nullptr, combase = nullptr;
    HRESULT(WINAPI* d3d11_create_device)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
        ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**) = nullptr;
    HRESULT(WINAPI* device_from_dxgi)(IDXGIDevice*, IInspectable**) = nullptr;
    HRESULT(WINAPI* ro_initialize)(int) = nullptr;
    void(WINAPI* ro_uninitialize)() = nullptr;
    HRESULT(WINAPI* ro_activate_instance)(HSTRING, IInspectable**) = nullptr;
    HRESULT(WINAPI* ro_get_activation_factory)(HSTRING, REFIID, void**) = nullptr;
    HRESULT(WINAPI* create_string)(const wchar_t*, UINT32, HSTRING*) = nullptr;
    HRESULT(WINAPI* delete_string)(HSTRING) = nullptr;

    bool good() const
    {
        return d3d11_create_device && device_from_dxgi && ro_initialize && ro_uninitialize && ro_activate_instance
            && ro_get_activation_factory && create_string && delete_string;
    }
};

template <class F>
void grab(HMODULE module, const char* name, F& out)
{
    if (!module) return;
    out = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, name)));
}

Win load_win()
{
    Win w;
    w.d3d11 = LoadLibraryW(L"d3d11.dll");
    w.combase = LoadLibraryW(L"combase.dll");
    grab(w.d3d11, "D3D11CreateDevice", w.d3d11_create_device);
    grab(w.d3d11, "CreateDirect3D11DeviceFromDXGIDevice", w.device_from_dxgi);
    grab(w.combase, "RoInitialize", w.ro_initialize);
    grab(w.combase, "RoUninitialize", w.ro_uninitialize);
    grab(w.combase, "RoActivateInstance", w.ro_activate_instance);
    grab(w.combase, "RoGetActivationFactory", w.ro_get_activation_factory);
    grab(w.combase, "WindowsCreateString", w.create_string);
    grab(w.combase, "WindowsDeleteString", w.delete_string);
    // Windows can unload GraphicsCapture.dll when the last capture object is let go while one of
    // its own threads is still leaving an event, so keep the DLL in the process.
    LoadLibraryW(L"GraphicsCapture.dll");
    return w;
}

const Win& api()
{
    static const Win w = load_win();
    return w;
}

// WinRT activation needs COM on the calling thread. A thread that already has another apartment
// is left as it is.
struct Apartment {
    const Win* win;
    bool made = false;

    Apartment() : win(&api())
    {
        if (win->ro_initialize) made = SUCCEEDED(win->ro_initialize(1));
    }
    ~Apartment()
    {
        if (made) win->ro_uninitialize();
    }
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
};

struct HString {
    const Win* win;
    HSTRING value = nullptr;

    HString(const Win& w, const wchar_t* text) : win(&w)
    {
        if (FAILED(w.create_string(text, UINT32(wcslen(text)), &value))) value = nullptr;
    }
    ~HString()
    {
        if (value) win->delete_string(value);
    }
    HString(const HString&) = delete;
    HString& operator=(const HString&) = delete;
};

void close_object(IUnknown* object)
{
    if (!object) return;
    Com<ABI::Windows::Foundation::IClosable> closable;
    if (SUCCEEDED(object->QueryInterface(kIidClosable, closable.out_void()))) closable->Close();
}

void pump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool has_screen(std::string& why)
{
    why = kNoShare;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof version;
    auto rtl_get_version = reinterpret_cast<LONG(WINAPI*)(OSVERSIONINFOW*)>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (rtl_get_version && rtl_get_version(&version) == 0) {
        if (version.dwMajorVersion < 10 || (version.dwMajorVersion == 10 && version.dwBuildNumber < 18362)) return false;
    }
    const Win& win = api();
    if (!win.good()) return false;
    HString name(win, L"Windows.Graphics.Capture.GraphicsCaptureSession");
    if (!name.value) return false;
    Com<ABI::Windows::Graphics::Capture::IGraphicsCaptureSessionStatics> statics;
    if (FAILED(win.ro_get_activation_factory(name.value, kIidSessionStatics, statics.out_void())) || !statics) return false;
    boolean supported = 0;
    if (FAILED(statics->IsSupported(&supported)) || !supported) return false;
    why.clear();
    return true;
}

struct State {
    std::mutex m;
    std::condition_variable cv;
    Com<CaptureFrame> latest;
    int inside = 0;  // event callbacks using the pool or item right now
    bool stop = false, closed = false;
};

// Empties the pool and keeps the newest picture. All of them: two arrivals may be told as one, and what stays in the pool
// fills it until Windows has no room for another picture and never tells of one again.
void take_all(CapturePool* pool, State& state)
{
    for (int i = 0; i < 8; ++i) {
        Com<CaptureFrame> frame, old;
        if (FAILED(pool->TryGetNextFrame(frame.out())) || !frame) return;
        {
            std::lock_guard lock(state.m);
            if (state.stop) old = std::move(frame);
            else {
                old = std::move(state.latest);
                state.latest = std::move(frame);
            }
        }
        close_object(old.get());
    }
}

class FrameHandler final : public ABI::Windows::Foundation::ITypedEventHandler<
    ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool*, IInspectable*> {
  public:
    explicit FrameHandler(std::shared_ptr<State> state) : state_(std::move(state)) {}

    void forget() { dead_.store(true); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) noexcept override
    {
        if (!out) return E_POINTER;
        if (IsEqualGUID(riid, kIidUnknown) || IsEqualGUID(riid, kIidAgile)) {
            *out = static_cast<IUnknown*>(
                static_cast<ABI::Windows::Foundation::ITypedEventHandler<
                    ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool*, IInspectable*>*>(this));
            AddRef();
            return S_OK;
        }
        if (IsEqualGUID(riid, kIidFrameHandler)) {
            *out = static_cast<ABI::Windows::Foundation::ITypedEventHandler<
                ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool*, IInspectable*>*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ULONG(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() noexcept override
    {
        ULONG n = ULONG(InterlockedDecrement(&refs_));
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE Invoke(CapturePool* sender, IInspectable*) noexcept override
    {
        if (!sender || dead_.load()) return S_OK;
        {
            std::lock_guard lock(state_->m);
            if (state_->stop || dead_.load()) return S_OK;
            ++state_->inside;
        }
        // For tests: two arrivals of seven are lost, and each takes its time, as when Windows tells of several in one.
        static const bool loses = getenv("BLUDCORD_AV_TEST") && getenv("BLUDCORD_AV_LOSE_ARRIVALS");
        static std::atomic<int> count{0};
        const bool lost = loses && count.fetch_add(1) % 7 >= 5;
        if (loses) Sleep(5);
        if (!lost) take_all(sender, *state_);
        {
            std::lock_guard lock(state_->m);
            --state_->inside;
        }
        state_->cv.notify_all();
        return S_OK;
    }

  private:
    std::shared_ptr<State> state_;
    std::atomic<bool> dead_{false};
    volatile LONG refs_ = 1;
};

class ClosedHandler final : public ABI::Windows::Foundation::ITypedEventHandler<
    ABI::Windows::Graphics::Capture::GraphicsCaptureItem*, IInspectable*> {
  public:
    explicit ClosedHandler(std::shared_ptr<State> state) : state_(std::move(state)) {}

    void forget() { dead_.store(true); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) noexcept override
    {
        if (!out) return E_POINTER;
        if (IsEqualGUID(riid, kIidUnknown) || IsEqualGUID(riid, kIidAgile)) {
            *out = static_cast<IUnknown*>(
                static_cast<ABI::Windows::Foundation::ITypedEventHandler<
                    ABI::Windows::Graphics::Capture::GraphicsCaptureItem*, IInspectable*>*>(this));
            AddRef();
            return S_OK;
        }
        if (IsEqualGUID(riid, kIidClosedHandler)) {
            *out = static_cast<ABI::Windows::Foundation::ITypedEventHandler<
                ABI::Windows::Graphics::Capture::GraphicsCaptureItem*, IInspectable*>*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ULONG(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() noexcept override
    {
        ULONG n = ULONG(InterlockedDecrement(&refs_));
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE Invoke(CaptureItem*, IInspectable*) noexcept override
    {
        {
            std::lock_guard lock(state_->m);
            if (state_->stop || dead_.load()) return S_OK;
            ++state_->inside;
            state_->closed = true;
            --state_->inside;
        }
        state_->cv.notify_all();
        return S_OK;
    }

  private:
    std::shared_ptr<State> state_;
    std::atomic<bool> dead_{false};
    volatile LONG refs_ = 1;
};

class Core {
  public:
    Core(Camera::Got got, Camera::Gone gone, int fps)
      : got_(std::move(got)), gone_(std::move(gone)), fps_(std::max(1, fps)), state_(std::make_shared<State>())
    {
    }
    std::shared_ptr<State> state() const { return state_; }

    void take(Com<CaptureItem> item, HWND watch)
    {
        item_ = std::move(item);
        watch_ = watch;
    }

    bool wait_ready(std::string& why)
    {
        std::unique_lock lock(ready_m_);
        ready_cv_.wait(lock, [this] { return ready_; });
        why = why_;
        return ok_;
    }

    void run();

  private:
    bool setup(std::string& why);
    bool make_device()
    {
        const Win& win = api();
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        HRESULT hr = win.d3d11_create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
            device_.out(), nullptr, context_.out());
        if (FAILED(hr))
            hr = win.d3d11_create_device(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                device_.out(), nullptr, context_.out());
        if (FAILED(hr) || !device_ || !context_) return false;
        Com<IDXGIDevice> dxgi;
        if (FAILED(device_->QueryInterface(kIidDxgiDevice, dxgi.out_void()))) return false;
        Com<IInspectable> graphics;
        if (FAILED(win.device_from_dxgi(dxgi.get(), graphics.out())) || !graphics) return false;
        if (FAILED(graphics->QueryInterface(kIidDirect3DDevice, direct_.out_void())) || !direct_) return false;
        return true;
    }

    bool make_pool(int w, int h)
    {
        const Win& win = api();
        HString name(win, L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
        if (!name.value) return false;
        Com<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2> statics;
        if (FAILED(win.ro_get_activation_factory(name.value, kIidPoolStatics2, statics.out_void())) || !statics) return false;
        ABI::Windows::Graphics::SizeInt32 size{w, h};
        if (FAILED(statics->CreateFreeThreaded(direct_.get(),
                ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, size, pool_.out()))
            || !pool_)
            return false;
        pool_w_ = w;
        pool_h_ = h;
        return true;
    }

    bool make_session()
    {
        if (FAILED(pool_->CreateCaptureSession(item_.get(), session_.out())) || !session_) return false;
        Com<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> cursor;
        if (SUCCEEDED(session_->QueryInterface(kIidSession2, cursor.out_void())) && cursor)
            cursor->put_IsCursorCaptureEnabled(TRUE);
        return true;
    }

    bool attach_closed()
    {
        Com<ClosedHandler> handler;
        *handler.out() = new ClosedHandler(state_);
        HRESULT hr = item_->add_Closed(handler.get(), &closed_token_);
        if (FAILED(hr)) {
            say("screen: add_Closed failed (0x%08lx)", static_cast<unsigned long>(hr));
            return false;
        }
        closed_handler_ = std::move(handler);
        closed_hooked_ = true;
        return true;
    }

    bool attach_frames()
    {
        Com<FrameHandler> handler;
        *handler.out() = new FrameHandler(state_);
        HRESULT hr = pool_->add_FrameArrived(handler.get(), &frame_token_);
        if (FAILED(hr)) {
            say("screen: add_FrameArrived failed (0x%08lx)", static_cast<unsigned long>(hr));
            return false;
        }
        frame_handler_ = std::move(handler);
        frame_hooked_ = true;
        return true;
    }

    void detach_frames()
    {
        if (frame_handler_) frame_handler_->forget();
        if (frame_hooked_ && pool_) pool_->remove_FrameArrived(frame_token_);
        frame_hooked_ = false;
        {
            std::unique_lock lock(state_->m);
            state_->cv.wait(lock, [this] { return state_->inside == 0; });
        }
        frame_handler_.reset();
    }

    void detach_closed()
    {
        if (closed_handler_) closed_handler_->forget();
        if (closed_hooked_ && item_) item_->remove_Closed(closed_token_);
        closed_hooked_ = false;
        {
            std::unique_lock lock(state_->m);
            state_->cv.wait(lock, [this] { return state_->inside == 0; });
        }
        closed_handler_.reset();
    }

    void drop_frame()
    {
        Com<CaptureFrame> old;
        {
            std::lock_guard lock(state_->m);
            old = std::move(state_->latest);
        }
        close_object(old.get());
    }

    void cleanup()
    {
        {
            std::lock_guard lock(state_->m);
            state_->stop = true;
        }
        state_->cv.notify_all();
        detach_frames();
        detach_closed();
        drop_frame();
        close_object(session_.get());
        session_.reset();
        close_object(pool_.get());
        pool_.reset();
        staging_.reset();
        staging_w_ = staging_h_ = 0;
        context_.reset();
        device_.reset();
        direct_.reset();
        item_.reset();
    }

    bool lost(HRESULT hr) const
    {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) return true;
        return device_ && FAILED(device_->GetDeviceRemovedReason());
    }

    bool lost_once()
    {
        if (remade_) return false;
        remade_ = true;
        say("screen: device lost, making it again");
        return remake();
    }

    bool remake();
    HRESULT poll_size();
    HRESULT ensure_staging(int w, int h);
    HRESULT show(CaptureFrame* frame, bool& shown);

    Camera::Got got_;
    Camera::Gone gone_;
    int fps_;
    std::shared_ptr<State> state_;
    Com<CaptureItem> item_;
    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> context_;
    Com<Direct3DDevice> direct_;
    Com<CapturePool> pool_;
    Com<CaptureSession> session_;
    Com<FrameHandler> frame_handler_;
    Com<ClosedHandler> closed_handler_;
    EventRegistrationToken frame_token_{}, closed_token_{};
    bool frame_hooked_ = false, closed_hooked_ = false;
    Com<ID3D11Texture2D> staging_;
    int staging_w_ = 0, staging_h_ = 0;
    int pool_w_ = 0, pool_h_ = 0;
    int item_w_ = 0, item_h_ = 0;
    HWND watch_ = nullptr;
    bool remade_ = false;
    std::mutex ready_m_;
    std::condition_variable ready_cv_;
    bool ready_ = false, ok_ = false;
    std::string why_;
};

bool Core::setup(std::string& why)
{
    why = "The screen could not be captured.";
    if (!make_device()) {
        say("screen: no Direct3D 11 device");
        return false;
    }
    ABI::Windows::Graphics::SizeInt32 size{};
    HRESULT hr = item_->get_Size(&size);
    if (FAILED(hr)) {
        say("screen: item size failed (0x%08lx)", static_cast<unsigned long>(hr));
        return false;
    }
    int w = std::clamp<int>(size.Width, 1, 16384), h = std::clamp<int>(size.Height, 1, 16384);
    item_w_ = w;
    item_h_ = h;
    say("screen: %dx%d", w, h);
    if (!make_pool(w, h)) {
        say("screen: no frame pool");
        return false;
    }
    if (!make_session()) {
        say("screen: no capture session");
        return false;
    }
    if (!attach_closed()) {
        say("screen: closed handler failed");
        return false;
    }
    if (!attach_frames()) {
        say("screen: frame handler failed");
        return false;
    }
    if (FAILED(session_->StartCapture())) {
        say("screen: StartCapture failed");
        return false;
    }
    return true;
}

bool Core::remake()
{
    detach_frames();
    drop_frame();
    close_object(session_.get());
    session_.reset();
    close_object(pool_.get());
    pool_.reset();
    staging_.reset();
    staging_w_ = staging_h_ = 0;
    context_.reset();
    device_.reset();
    direct_.reset();
    int w = pool_w_, h = pool_h_;
    if (!make_device()) return false;
    if (w < 1 || h < 1) {
        ABI::Windows::Graphics::SizeInt32 size{};
        if (SUCCEEDED(item_->get_Size(&size))) {
            w = std::clamp<int>(size.Width, 1, 16384);
            h = std::clamp<int>(size.Height, 1, 16384);
        }
        else w = h = 1;
    }
    if (!make_pool(w, h) || !make_session() || !attach_frames()) return false;
    if (FAILED(session_->StartCapture())) return false;
    return true;
}

HRESULT Core::poll_size()
{
    ABI::Windows::Graphics::SizeInt32 size{};
    if (!item_ || FAILED(item_->get_Size(&size))) return S_OK;
    int w = std::clamp<int>(size.Width, 1, 16384), h = std::clamp<int>(size.Height, 1, 16384);
    if (w == item_w_ && h == item_h_) return S_OK;
    item_w_ = w;
    item_h_ = h;
    say("screen: size %dx%d", w, h);
    if (w == pool_w_ && h == pool_h_) return S_OK;
    ABI::Windows::Graphics::SizeInt32 want{w, h};
    HRESULT hr = pool_->Recreate(direct_.get(),
        ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, want);
    if (SUCCEEDED(hr)) {
        pool_w_ = w;
        pool_h_ = h;
    }
    return hr;
}

HRESULT Core::ensure_staging(int w, int h)
{
    if (staging_ && staging_w_ == w && staging_h_ == h) return S_OK;
    staging_.reset();
    staging_w_ = staging_h_ = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(w);
    desc.Height = UINT(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    HRESULT hr = device_->CreateTexture2D(&desc, nullptr, staging_.out());
    if (SUCCEEDED(hr) && staging_) {
        staging_w_ = w;
        staging_h_ = h;
    }
    return hr;
}

HRESULT Core::show(CaptureFrame* frame, bool& shown)
{
    shown = false;
    ABI::Windows::Graphics::SizeInt32 content{};
    HRESULT hr = frame->get_ContentSize(&content);
    if (FAILED(hr)) return hr;
    if (content.Width <= 0 || content.Height <= 0) return S_FALSE;
    int w = std::min<int>(content.Width, 16384), h = std::min<int>(content.Height, 16384);
    if (w < 1 || h < 1) return S_FALSE;
    if (w != pool_w_ || h != pool_h_) {
        ABI::Windows::Graphics::SizeInt32 size{w, h};
        hr = pool_->Recreate(direct_.get(),
            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, size);
        if (FAILED(hr)) return hr;
        pool_w_ = w;
        pool_h_ = h;
    }
    Com<Direct3DSurface> surface;
    hr = frame->get_Surface(surface.out());
    if (FAILED(hr) || !surface) return FAILED(hr) ? hr : E_FAIL;
    Com<DxgiAccess> access;
    hr = surface->QueryInterface(kIidDxgiAccess, access.out_void());
    if (FAILED(hr) || !access) return FAILED(hr) ? hr : E_FAIL;
    Com<ID3D11Texture2D> texture;
    hr = access->GetInterface(kIidTexture2D, texture.out_void());
    if (FAILED(hr) || !texture) return FAILED(hr) ? hr : E_FAIL;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Width < UINT(w) || desc.Height < UINT(h)) return S_FALSE;
    hr = ensure_staging(w, h);
    if (FAILED(hr)) return hr;
    D3D11_BOX box{0, 0, 0, UINT(w), UINT(h), 1};
    context_->CopySubresourceRegion(staging_.get(), 0, 0, 0, 0, texture.get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context_->Map(staging_.get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return hr;
    AVFrame* out = av_frame_alloc();
    bool made = false;
    if (out) {
        out->format = AV_PIX_FMT_BGR0;
        out->width = w;
        out->height = h;
        if (av_frame_get_buffer(out, 0) == 0) {
            auto from = static_cast<const uint8_t*>(mapped.pData);
            for (int y = 0; y < h; ++y)
                memcpy(out->data[0] + y * out->linesize[0], from + size_t(y) * mapped.RowPitch, size_t(w) * 4);
            made = true;
        }
    }
    context_->Unmap(staging_.get(), 0);
    if (made) {
        shown = true;
        if (got_) got_(out);
    }
    av_frame_free(&out);
    return S_OK;
}

void Core::run()
{
    name_thread("av-screen");
    const Win& win = api();
    const bool ro = SUCCEEDED(win.ro_initialize(1));  // multi-threaded: frames come from any thread
    std::string why;
    bool ok = ro && setup(why);
    if (!ok) {
        if (why.empty()) why = "The screen could not be captured.";
        cleanup();
        {
            std::lock_guard lock(ready_m_);
            ok_ = false;
            why_ = why;
            ready_ = true;
        }
        ready_cv_.notify_all();
        if (ro) win.ro_uninitialize();
        return;
    }
    {
        std::lock_guard lock(ready_m_);
        ok_ = true;
        ready_ = true;
    }
    ready_cv_.notify_all();
    bool told = false;
    auto tell_gone = [&](const char* why) {
        if (told) return;
        told = true;
        if (gone_) gone_(why);
    };
    const int64_t step = 1000000 / fps_;
    int64_t next = 0;
    while (true) {
        pump();
        Com<CaptureFrame> frame;
        bool stop = false, closed = false;
        {
            std::unique_lock lock(state_->m);
            stop = state_->stop;
            closed = state_->closed;
            if (!stop && !closed) {
                int64_t now = now_us();
                if (state_->latest && now >= next) {
                    frame = std::move(state_->latest);
                }
                else {
                    int64_t wait_ms = 50;
                    if (state_->latest) wait_ms = std::clamp<int64_t>((next - now + 999) / 1000, 1, 50);
                    state_->cv.wait_for(lock, std::chrono::milliseconds(wait_ms));
                    // Nothing was told of for a while: perhaps nothing moves, perhaps a word was lost and the pool is full.
                    if (!state_->stop && !state_->latest && now_us() - now > 40000) {
                        lock.unlock();
                        take_all(pool_.get(), *state_);
                        lock.lock();
                    }
                    stop = state_->stop;
                    closed = state_->closed;
                    if (!stop && !closed && state_->latest && now_us() >= next) frame = std::move(state_->latest);
                }
            }
        }
        if (stop) break;
        if (closed) {
            tell_gone("");
            break;
        }
        if (watch_ && !IsWindow(watch_)) {
            close_object(frame.get());
            frame.reset();
            tell_gone("");
            break;
        }
        if (!frame) {
            HRESULT size_hr = poll_size();
            if (lost(size_hr)) {
                if (!lost_once()) {
                    tell_gone("");
                    break;
                }
                next = 0;
                continue;
            }
            if (FAILED(size_hr)) say("screen: resize failed (0x%08lx)", static_cast<unsigned long>(size_hr));
            if (device_ && FAILED(device_->GetDeviceRemovedReason())) {
                if (!lost_once()) {
                    tell_gone("");
                    break;
                }
                next = 0;
            }
            continue;
        }
        HRESULT size_hr = poll_size();
        if (lost(size_hr)) {
            close_object(frame.get());
            if (!lost_once()) {
                tell_gone("");
                break;
            }
            next = 0;
            continue;
        }
        bool shown = false;
        HRESULT hr = show(frame.get(), shown);
        close_object(frame.get());
        frame.reset();
        if (lost(hr)) {
            if (!lost_once()) {
                tell_gone("");
                break;
            }
            next = 0;
            continue;
        }
        if (FAILED(hr)) say("screen: picture failed (0x%08lx)", static_cast<unsigned long>(hr));
        if (shown) next = now_us() + step;
    }
    cleanup();
    if (ro) win.ro_uninitialize();
}

class Cast final : public Camera {
  public:
    Cast(Got got, Gone gone, int fps) : core_(std::make_shared<Core>(std::move(got), std::move(gone), fps)) {}

    ~Cast() override
    {
        auto state = core_->state();
        {
            std::lock_guard lock(state->m);
            state->stop = true;
        }
        state->cv.notify_all();
        if (thread_.joinable()) {
            if (thread_.get_id() == std::this_thread::get_id()) thread_.detach();
            else thread_.join();
        }
        core_.reset();
    }

    bool open(Com<CaptureItem> item, HWND watch, std::string& why)
    {
        core_->take(std::move(item), watch);
        thread_ = std::thread([core = core_] { core->run(); });
        if (!core_->wait_ready(why)) {
            if (thread_.joinable()) thread_.join();
            return false;
        }
        return true;
    }

  private:
    std::shared_ptr<Core> core_;
    std::thread thread_;
};

} // namespace

std::unique_ptr<Camera> open_screen(const std::string& source, int fps, Camera::Got got, Camera::Gone gone, std::string& why,
                                    std::function<bool()>)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (source.empty()) {
        why = kNothing;
        return nullptr;
    }
    bool listed = false;
    for (auto& item : screen_items())
        if (item.id == source) {
            listed = true;
            break;
        }
    if (!listed) {
        why = kGone;
        return nullptr;
    }
    Apartment apartment;
    if (!has_screen(why)) return nullptr;
    const Win& win = api();
    HString cls(win, L"Windows.Graphics.Capture.GraphicsCaptureItem");
    Com<IGraphicsCaptureItemInterop> interop;
    if (!cls.value || FAILED(win.ro_get_activation_factory(cls.value, kIidItemInterop, interop.out_void())) || !interop) {
        say("screen: no item interop");
        why = kNoShare;
        return nullptr;
    }
    Com<CaptureItem> item;
    HWND watch = nullptr;
    HRESULT hr = E_FAIL;
    if (source.rfind("m:", 0) == 0) {
        char* end = nullptr;
        long number = strtol(source.c_str() + 2, &end, 10);
        HMONITOR monitor = end == source.c_str() + 2 || *end || number < 1 ? nullptr : screen_monitor(int(number));
        if (!monitor) {
            why = kGone;
            return nullptr;
        }
        hr = interop->CreateForMonitor(monitor, kIidCaptureItem, item.out_void());
    }
    else if (source.rfind("w:", 0) == 0) {
        char* end = nullptr;
        unsigned long long number = strtoull(source.c_str() + 2, &end, 10);
        if (end == source.c_str() + 2 || *end || !number) {
            why = kGone;
            return nullptr;
        }
        watch = reinterpret_cast<HWND>(static_cast<uintptr_t>(number));
        hr = interop->CreateForWindow(watch, kIidCaptureItem, item.out_void());
        if (FAILED(hr) || !item) {
            say("screen: CreateForWindow failed (0x%08lx)", static_cast<unsigned long>(hr));
            why = kGone;
            return nullptr;
        }
    }
    else {
        why = kGone;
        return nullptr;
    }
    if (FAILED(hr) || !item) {
        say("screen: CreateForMonitor failed (0x%08lx)", static_cast<unsigned long>(hr));
        why = kGone;
        return nullptr;
    }
    auto cast = std::make_unique<Cast>(std::move(got), std::move(gone), fps);
    if (!cast->open(std::move(item), watch, why)) return nullptr;
    screen_used(source);
    return cast;
}
