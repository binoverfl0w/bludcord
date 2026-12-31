#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../sound.hpp"
#include "win.hpp"

#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <propidl.h>
#include <propsys.h>
#include <tlhelp32.h>

// WASAPI does not call into this namespace on audio threads of its own. Threads we start call only
// sound::captured, sound::render and sound::set_latency, which take sound.cpp's locks and never take
// pulse_mutex or sound.cpp's device_m. So open/close may hold pulse_mutex across waiting for or joining
// our thread even though sound::tick already holds device_m: that thread cannot be waiting for either
// lock. The desktop thread takes only Desktop::pcm_mutex, and read_desktop takes that only after it has
// released pulse_mutex, so joining the desktop thread under pulse_mutex cannot close a lock cycle.
namespace pulse {
namespace {

std::mutex pulse_mutex;

// audioclientactivationparams.h is absent from this toolchain. These are Microsoft's process loopback
// activation types, with the layout from the documentation.
enum AUDIOCLIENT_ACTIVATION_TYPE {
    AUDIOCLIENT_ACTIVATION_TYPE_DEFAULT = 0,
    AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1,
};
enum PROCESS_LOOPBACK_MODE {
    PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0,
    PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE = 1,
};
struct AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS {
    DWORD TargetProcessId;
    PROCESS_LOOPBACK_MODE ProcessLoopbackMode;
};
struct AUDIOCLIENT_ACTIVATION_PARAMS {
    AUDIOCLIENT_ACTIVATION_TYPE ActivationType;
    union {
        AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS ProcessLoopbackParams;
    } DUMMYUNIONNAME;
};
constexpr wchar_t kProcessLoopback[] = L"VAD\\Process_Loopback";

std::atomic<uint32_t> in_epoch{0}, out_epoch{0}, came_epoch{0};

// Counts default-device changes for the two roles we use. The callback touches only atomics, so it
// can never throw, allocate or wait on a lock that a closing stream holds.
class Notify final : public IMMNotificationClient {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) noexcept override
    {
        if (!object) return E_POINTER;
        if (IsEqualGUID(riid, __uuidof(IUnknown)) || IsEqualGUID(riid, __uuidof(IMMNotificationClient))) {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ULONG(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return ULONG(InterlockedDecrement(&refs_)); }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD state) noexcept override
    {
        if (state == DEVICE_STATE_ACTIVE) came_epoch.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) noexcept override
    {
        if (flow == eCapture && role == eCommunications) in_epoch.fetch_add(1, std::memory_order_relaxed);
        if (flow == eRender && role == eCommunications) out_epoch.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) noexcept override { return S_OK; }

  private:
    LONG refs_ = 1;
};
Notify notify;

struct Registration {
    IMMDeviceEnumerator* enumerator;
    bool on;
    Registration(IMMDeviceEnumerator* e, bool registered) : enumerator(e), on(registered) {}
    ~Registration()
    {
        if (on) enumerator->UnregisterEndpointNotificationCallback(&notify);
    }
    Registration(const Registration&) = delete;
    Registration& operator=(const Registration&) = delete;
};

struct Handle {
    HANDLE h = nullptr;
    explicit Handle(HANDLE handle = nullptr) : h(handle) {}
    ~Handle() { if (h) CloseHandle(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h(std::exchange(o.h, nullptr)) {}
    Handle& operator=(Handle&& o) noexcept
    {
        if (this != &o) {
            if (h) CloseHandle(h);
            h = std::exchange(o.h, nullptr);
        }
        return *this;
    }
    explicit operator bool() const { return h != nullptr; }
};

struct Stream {
    HANDLE stop = nullptr;
    HANDLE ready = nullptr;
    std::atomic<bool> started{false};
    std::atomic<bool> ok{false};
    std::atomic<bool> failed{false};
    bool uses_default = false;
    uint32_t epoch = 0;
    bool missed = false;  // the device chosen by name was not there; it is taken when one comes
    uint32_t came = 0;
    std::thread thread;
};

struct Desktop;
struct Client;
std::shared_ptr<Stream> in_stream, out_stream;
std::shared_ptr<Desktop> desktop_stream;

class ProAudio {
  public:
    ProAudio()
    {
        DWORD index = 0;
        handle_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
    }
    ~ProAudio()
    {
        if (handle_) AvRevertMmThreadCharacteristics(handle_);
    }
    ProAudio(const ProAudio&) = delete;
    ProAudio& operator=(const ProAudio&) = delete;

  private:
    HANDLE handle_ = nullptr;
};

void log_hr(const char* what, HRESULT hr)
{
    say("%s (0x%08lX)", what, static_cast<unsigned long>(hr));
}

void log_mic_hr(const char* what, HRESULT hr)
{
    if (hr == E_ACCESSDENIED)
        say("microphone: Windows refused access (E_ACCESSDENIED); check Settings > Privacy > Microphone");
    else
        log_hr(what, hr);
}

REFERENCE_TIME hns_for(int frames)
{
    return REFERENCE_TIME(frames) * 10000000 / kRate;
}

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT would ask the linker for a uuid-library symbol; this is the same
// GUID without that dependency.
constexpr GUID kIeeeFloat{0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

WAVEFORMATEXTENSIBLE float_format(int channels, DWORD mask)
{
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = WORD(channels);
    f.Format.nSamplesPerSec = kRate;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = WORD(channels * 4);
    f.Format.nAvgBytesPerSec = DWORD(kRate * channels * 4);
    f.Format.cbSize = WORD(sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = mask;
    f.SubFormat = kIeeeFloat;
    return f;
}

std::atomic<uint32_t>& epoch_of(EDataFlow flow)
{
    return flow == eCapture ? in_epoch : out_epoch;
}

// While somebody's "communications" stream is open, Windows turns down what every other program plays,
// by 80 % unless told otherwise. A device that was asked for by that role makes such a stream; the same
// device by its id does not.
HRESULT system_own(IMMDeviceEnumerator* enumerator, EDataFlow flow, ERole role, Com<IMMDevice>& device)
{
    Com<IMMDevice> by_role;
    HRESULT hr = enumerator->GetDefaultAudioEndpoint(flow, role, by_role.out());
    if (FAILED(hr)) return hr;
    LPWSTR id = nullptr;
    hr = by_role->GetId(&id);
    if (FAILED(hr)) return hr;
    hr = enumerator->GetDevice(id, device.out());
    CoTaskMemFree(id);
    return hr;
}

// A named device that is gone gives the system's own; the test run gets nothing instead, so that it
// can never fall back to real hardware.
bool choose(IMMDeviceEnumerator* enumerator, EDataFlow flow, ERole role, const std::string& wanted,
            Com<IMMDevice>& device, bool& uses_default, uint32_t& epoch, HRESULT& why)
{
    uses_default = false;
    epoch = 0;
    why = S_OK;
    if (wanted.empty()) {
        if (testing()) return false;
        uses_default = true;
        epoch = epoch_of(flow).load(std::memory_order_relaxed);
        why = system_own(enumerator, flow, role, device);
        return SUCCEEDED(why);
    }
    Com<IMMDeviceCollection> all;
    why = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, all.out());
    if (SUCCEEDED(why)) {
        UINT count = 0;
        if (SUCCEEDED(all->GetCount(&count))) {
            std::wstring match = wide(wanted);
            for (UINT i = 0; i < count; ++i) {
                Com<IMMDevice> item;
                if (FAILED(all->Item(i, item.out()))) continue;
                LPWSTR id = nullptr;
                if (FAILED(item->GetId(&id)) || !id) continue;
                bool same = std::wcscmp(id, match.c_str()) == 0;
                CoTaskMemFree(id);
                if (same) {
                    device = std::move(item);
                    why = S_OK;
                    return true;
                }
            }
        }
    }
    if (testing()) return false;
    uses_default = true;
    epoch = epoch_of(flow).load(std::memory_order_relaxed);
    why = system_own(enumerator, flow, role, device);
    return SUCCEEDED(why);
}

std::string friendly_name(IMMDevice* device)
{
    Com<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.out()))) return {};
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR && value.pwszVal)
        name = narrow(value.pwszVal);
    PropVariantClear(&value);
    return name;
}

// Not the category for communications, which turns down all other programs (see system_own). Raw turns
// off Windows' own echo and noise work, which we do ourselves. False means this client did not accept raw.
bool set_mic_properties(IAudioClient* client, bool raw)
{
    Com<IAudioClient2> client2;
    if (FAILED(client->QueryInterface(__uuidof(IAudioClient2), client2.out_void()))) return false;
    AudioClientProperties props{};
    props.cbSize = sizeof(props);
    props.bIsOffload = FALSE;
    props.eCategory = AudioCategory_Other;
    props.Options = raw ? AUDCLNT_STREAMOPTIONS_RAW : AUDCLNT_STREAMOPTIONS_NONE;
    return SUCCEEDED(client2->SetClientProperties(&props));
}

bool drain_mic(IAudioCaptureClient* capture, HANDLE stop, std::vector<float>& zeros)
{
    UINT32 next = 0;
    for (;;) {
        HRESULT hr = capture->GetNextPacketSize(&next);
        if (FAILED(hr) || next == 0) return SUCCEEDED(hr);
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY) return true;
        if (FAILED(hr)) return false;
        if (frames > 0) {
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                zeros.assign(frames, 0.0f);
                sound::captured(zeros.data(), int(frames));
            }
            else if (!data) {
                return false;
            }
            else {
                sound::captured(reinterpret_cast<const float*>(data), int(frames));
            }
        }
        hr = capture->ReleaseBuffer(frames);
        if (FAILED(hr)) return false;
        if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) return true;
    }
}

bool run_in(const std::shared_ptr<Stream>& s, const std::string& wanted)
{
    if (wanted.empty() && testing()) {
        say("microphone: not opened in a test run");
        return false;
    }
    Mta mta;
    ProAudio pro;
    Com<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), enumerator.out_void());
    if (FAILED(hr)) {
        log_mic_hr("microphone: sound service unavailable", hr);
        return false;
    }
    bool registered = SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(&notify));
    Registration registration(enumerator.get(), registered);
    Com<IMMDevice> device;
    HRESULT why = S_OK;
    s->came = came_epoch.load(std::memory_order_relaxed);
    if (!choose(enumerator.get(), eCapture, eCommunications, wanted, device, s->uses_default, s->epoch, why)) {
        if (why == S_OK) say("microphone: no capture device");
        else log_mic_hr("microphone: no capture device", why);
        return false;
    }
    s->missed = s->uses_default && !wanted.empty();
    Handle audio(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!audio) {
        say("microphone: could not create an event");
        return false;
    }
    Com<IAudioClient> client;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out_void());
    if (FAILED(hr)) {
        log_mic_hr("microphone: activate failed", hr);
        return false;
    }
    bool raw = set_mic_properties(client.get(), true);
    if (!raw) set_mic_properties(client.get(), false);
    WAVEFORMATEXTENSIBLE format = float_format(1, SPEAKER_FRONT_CENTER);
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            hns_for(4 * kTick), 0, &format.Format, nullptr);
    if (FAILED(hr) && raw && hr == AUDCLNT_E_RAW_MODE_UNSUPPORTED) {
        // A failed Initialize can leave the client unusable, so activate a fresh one without raw.
        client.reset();
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out_void());
        if (SUCCEEDED(hr)) {
            set_mic_properties(client.get(), false);
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                    hns_for(4 * kTick), 0, &format.Format, nullptr);
        }
    }
    if (FAILED(hr)) {
        log_mic_hr("microphone: initialize failed", hr);
        return false;
    }
    hr = client->SetEventHandle(audio.h);
    if (FAILED(hr)) {
        log_mic_hr("microphone: set event failed", hr);
        return false;
    }
    Com<IAudioCaptureClient> capture;
    hr = client->GetService(__uuidof(IAudioCaptureClient), capture.out_void());
    if (FAILED(hr)) {
        log_mic_hr("microphone: capture service failed", hr);
        return false;
    }
    hr = client->Start();
    if (FAILED(hr)) {
        log_mic_hr("microphone: start failed", hr);
        return false;
    }

    s->started = true;
    s->ok = true;
    SetEvent(s->ready);

    std::vector<float> zeros;
    bool good = true;
    HANDLE waits[2] = {s->stop, audio.h};
    for (;;) {
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
        if (w == WAIT_OBJECT_0) break;
        if (w == WAIT_OBJECT_0 + 1) {
            if (!drain_mic(capture.get(), s->stop, zeros)) {
                good = false;
                break;
            }
        }
        else if (w == WAIT_TIMEOUT) {
            UINT32 next = 0;
            if (FAILED(capture->GetNextPacketSize(&next)) ||
                (next > 0 && !drain_mic(capture.get(), s->stop, zeros))) {
                good = false;
                break;
            }
        }
        else {
            good = false;
            break;
        }
    }
    if (!good) {
        s->failed = true;
        say("microphone: device went away");
    }
    client->Stop();
    return true;
}

void in_thread(std::shared_ptr<Stream> s, std::string wanted)
{
    try {
        if (run_in(s, wanted)) return;
    }
    catch (...) {
    }
    s->failed = true;
    if (!s->started.exchange(true)) {
        s->ok = false;
        SetEvent(s->ready);
    }
}

// Another program's communications stream lets Windows turn down all others. Our speakers' session
// opts out, so the call, its chimes and clips stay at their set level. Failure is harmless.
void opt_out_of_ducking(IAudioClient* client)
{
    Com<IAudioSessionControl> control;
    if (FAILED(client->GetService(__uuidof(IAudioSessionControl), control.out_void()))) return;
    Com<IAudioSessionControl2> control2;
    if (FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2), control2.out_void()))) return;
    control2->SetDuckingPreference(TRUE);
}

// Fills whatever space the endpoint buffer has, and reports latency as stream latency plus queued
// frames. Runs before Start to preload the buffer, then on each event.
bool fill_out(IAudioClient* client, IAudioRenderClient* render, UINT32 buffer_frames)
{
    UINT32 padding = 0;
    HRESULT hr = client->GetCurrentPadding(&padding);
    if (FAILED(hr)) return false;
    if (padding >= buffer_frames) return true;
    UINT32 frames = buffer_frames - padding;
    REFERENCE_TIME stream_latency = 0;
    if (FAILED(client->GetStreamLatency(&stream_latency))) stream_latency = 0;
    int64_t us = int64_t(stream_latency / 10) + int64_t(padding) * 1000000LL / kRate;
    if (us < 0) us = 0;
    sound::set_latency(us);
    BYTE* data = nullptr;
    hr = render->GetBuffer(frames, &data);
    if (FAILED(hr) || !data) return false;
    sound::render(reinterpret_cast<float*>(data), int(frames));
    hr = render->ReleaseBuffer(frames, 0);
    return SUCCEEDED(hr);
}

bool run_out(const std::shared_ptr<Stream>& s, const std::string& wanted)
{
    if (wanted.empty() && testing()) {
        say("speakers: not opened in a test run");
        return false;
    }
    Mta mta;
    ProAudio pro;
    Com<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), enumerator.out_void());
    if (FAILED(hr)) {
        log_hr("speakers: sound service unavailable", hr);
        return false;
    }
    bool registered = SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(&notify));
    Registration registration(enumerator.get(), registered);
    Com<IMMDevice> device;
    HRESULT why = S_OK;
    s->came = came_epoch.load(std::memory_order_relaxed);
    if (!choose(enumerator.get(), eRender, eCommunications, wanted, device, s->uses_default, s->epoch, why)) {
        say("speakers: no playback device");
        return false;
    }
    s->missed = s->uses_default && !wanted.empty();
    Handle audio(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!audio) {
        say("speakers: could not create an event");
        return false;
    }
    Com<IAudioClient> client;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out_void());
    if (FAILED(hr)) {
        log_hr("speakers: activate failed", hr);
        return false;
    }
    WAVEFORMATEXTENSIBLE format = float_format(2, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            hns_for(4 * kTick), 0, &format.Format, nullptr);
    if (FAILED(hr)) {
        log_hr("speakers: initialize failed", hr);
        return false;
    }
    UINT32 buffer_frames = 0;
    hr = client->GetBufferSize(&buffer_frames);
    if (FAILED(hr) || buffer_frames == 0) {
        log_hr("speakers: buffer size failed", hr);
        return false;
    }
    hr = client->SetEventHandle(audio.h);
    if (FAILED(hr)) {
        log_hr("speakers: set event failed", hr);
        return false;
    }
    Com<IAudioRenderClient> render;
    hr = client->GetService(__uuidof(IAudioRenderClient), render.out_void());
    if (FAILED(hr)) {
        log_hr("speakers: render service failed", hr);
        return false;
    }
    opt_out_of_ducking(client.get());
    if (!fill_out(client.get(), render.get(), buffer_frames)) {
        say("speakers: initial render failed");
        return false;
    }
    hr = client->Start();
    if (FAILED(hr)) {
        log_hr("speakers: start failed", hr);
        return false;
    }

    s->started = true;
    s->ok = true;
    SetEvent(s->ready);

    bool good = true;
    HANDLE waits[2] = {s->stop, audio.h};
    for (;;) {
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
        if (w == WAIT_OBJECT_0) break;
        if (w == WAIT_OBJECT_0 + 1) {
            if (!fill_out(client.get(), render.get(), buffer_frames)) {
                good = false;
                break;
            }
        }
        else if (w == WAIT_TIMEOUT) {
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding)) ||
                (padding < buffer_frames && !fill_out(client.get(), render.get(), buffer_frames))) {
                good = false;
                break;
            }
        }
        else {
            good = false;
            break;
        }
    }
    if (!good) {
        s->failed = true;
        say("speakers: device went away");
    }
    client->Stop();
    return true;
}

void out_thread(std::shared_ptr<Stream> s, std::string wanted)
{
    try {
        if (run_out(s, wanted)) return;
    }
    catch (...) {
    }
    s->failed = true;
    if (!s->started.exchange(true)) {
        s->ok = false;
        SetEvent(s->ready);
    }
}

void stop_stream(std::shared_ptr<Stream>& s)
{
    if (!s) return;
    SetEvent(s->stop);
    if (s->thread.joinable()) s->thread.join();
    CloseHandle(s->stop);
    CloseHandle(s->ready);
    s.reset();
}

bool collect(IMMDeviceEnumerator* enumerator, EDataFlow flow, std::vector<Device>& list)
{
    Com<IMMDeviceCollection> all;
    HRESULT hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, all.out());
    if (FAILED(hr)) return hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    UINT count = 0;
    hr = all->GetCount(&count);
    if (FAILED(hr)) return false;
    for (UINT i = 0; i < count; ++i) {
        Com<IMMDevice> device;
        if (FAILED(all->Item(i, device.out()))) continue;
        LPWSTR id = nullptr;
        if (FAILED(device->GetId(&id)) || !id) continue;
        std::string sid = narrow(id);
        CoTaskMemFree(id);
        std::string name = friendly_name(device.get());
        if (name.empty()) name = sid;
        list.push_back({std::move(sid), std::move(name)});
    }
    return true;
}

// ---- the desktop's sound

constexpr size_t kDesktopMaxFloats = 2 * 5760;   // 120 ms of stereo
constexpr size_t kDesktopKeepFloats = 2 * 2880;  // 60 ms kept when catching up
constexpr size_t kDesktopPrimeFloats = 2 * 3840; // 80 ms a new program gathers before it is mixed in
constexpr size_t kDesktopMost = 16;              // one loopback client for each program at most

// ---- which programs a share's sound takes (kept free of Windows calls, so it can be tried on a table)

struct ProcRow {
    uint32_t pid = 0, parent = 0;
    std::string path;  // lowercased executable: the full path when Windows lets us read it
};

struct ProcSnap {
    std::vector<ProcRow> rows;
    std::map<uint32_t, size_t> index;
    std::map<uint32_t, std::string> full;  // full paths already looked up in this scan
};

struct Player {
    uint32_t pid = 0;
    bool active = false;  // playing now on an output the person listens with
    bool heard = false;   // has a session on an output the person listens with
    bool other = false;   // has a session on an output they do not listen with
};

struct Choice {
    std::vector<uint32_t> roots;
    size_t calls = 0, own = 0, covered = 0, capped = 0;
};

const ProcRow* row_of(const std::vector<ProcRow>& rows, uint32_t pid)
{
    for (auto& r : rows)
        if (r.pid == pid) return &r;
    return nullptr;
}

std::string exe_base(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

/// Programs that people talk in. Their sound is left out of a shared screen, or the others would hear themselves.
bool plays_calls(std::string_view exe)
{
    static const std::set<std::string, std::less<>> names{
        "discord.exe", "discordptb.exe", "discordcanary.exe", "discorddevelopment.exe", "vesktop.exe", "legcord.exe",
        "armcord.exe", "webcord.exe", "krew.exe", "krew-av.exe", "bludcord.exe", "bludcord-av.exe"};
    return names.contains(exe);
}

// The topmost ancestor of `pid` that runs the same executable: a browser's window and sound live in
// processes of its own, under the one process the person started.
uint32_t tree_root(const std::vector<ProcRow>& rows, uint32_t pid)
{
    const ProcRow* row = row_of(rows, pid);
    if (!row) return 0;
    uint32_t cur = pid;
    std::string path = row->path;
    for (int n = 0; n < 64; ++n) {
        const ProcRow* up = row_of(rows, row->parent);
        if (!up || up->pid == cur || up->path != path) break;
        cur = up->pid;
        row = up;
    }
    return cur;
}

bool is_ancestor(const std::vector<ProcRow>& rows, uint32_t ancestor, uint32_t pid)
{
    const ProcRow* row = row_of(rows, pid);
    for (int n = 0; row && n < 64; ++n) {
        if (row->parent == ancestor) return true;
        if (row->parent == row->pid || row->parent == 0) return false;
        row = row_of(rows, row->parent);
    }
    return false;
}

std::vector<uint32_t> subtree(const std::vector<ProcRow>& rows, uint32_t root)
{
    std::vector<uint32_t> out;
    for (auto& r : rows)
        if (r.pid == root || is_ancestor(rows, root, r.pid)) out.push_back(r.pid);
    return out;
}

// 0: take it; 1: our own process or the tree of the program that started us; 2: a program for calls.
int root_rule(const std::vector<ProcRow>& rows, uint32_t root, uint32_t self, uint32_t parent)
{
    std::vector<uint32_t> own{self};
    if (parent) {
        auto t = subtree(rows, parent);
        own.insert(own.end(), t.begin(), t.end());
    }
    auto has = [](const std::vector<uint32_t>& all, uint32_t p) { return std::find(all.begin(), all.end(), p) != all.end(); };
    auto tree = subtree(rows, root);
    for (uint32_t p : tree)
        if (has(own, p)) return 1;
    for (uint32_t p : tree)
        if (auto r = row_of(rows, p); r && plays_calls(exe_base(r->path))) return 2;
    return 0;
}

// Processes that play only on outputs the person does not listen with. A tree holding one cannot be
// taken whole: process loopback follows a whole tree and would bring that sound along.
std::set<uint32_t> only_elsewhere(const std::vector<Player>& players)
{
    std::set<uint32_t> bad;
    for (auto& p : players)
        if (p.pid && p.other && !p.heard) bad.insert(p.pid);
    return bad;
}

bool holds_bad(const std::vector<ProcRow>& rows, const std::set<uint32_t>& bad, uint32_t root)
{
    for (uint32_t p : subtree(rows, root))
        if (bad.contains(p)) return true;
    return false;
}

bool clean_tree(const std::vector<ProcRow>& rows, const std::set<uint32_t>& bad, uint32_t root, uint32_t self, uint32_t parent)
{
    return root_rule(rows, root, self, parent) == 0 && !holds_bad(rows, bad, root);
}

// The highest ancestor of `pid` (no higher than `stop`, the tainted root it must stay under) whose own
// tree is clean and allowed; 0 when not even `pid`'s own tree can be separated.
uint32_t clean_height(const std::vector<ProcRow>& rows, const std::set<uint32_t>& bad, uint32_t pid, uint32_t stop, uint32_t self,
                      uint32_t parent)
{
    if (!clean_tree(rows, bad, pid, self, parent)) return 0;
    uint32_t cur = pid;
    for (int n = 0; n < 64; ++n) {
        const ProcRow* r = row_of(rows, cur);
        if (!r || !r->parent || r->parent == r->pid) break;
        uint32_t up = r->parent;
        if (up != stop && !is_ancestor(rows, stop, up)) break;
        if (!clean_tree(rows, bad, up, self, parent)) break;
        cur = up;
    }
    return cur;
}

// Active trees first, an ancestor instead of its descendant, at most `most` together.
void select_targets(const std::vector<ProcRow>& rows, const std::vector<std::pair<uint32_t, bool>>& targets, size_t most, Choice& out)
{
    struct Item {
        uint32_t root;
        bool active;
        int depth;
    };
    std::vector<Item> items;
    for (auto& [root, active] : targets) {
        int depth = 0;
        for (const ProcRow* r = row_of(rows, root); r && r->parent && r->parent != r->pid && depth < 64; ++depth)
            r = row_of(rows, r->parent);
        items.push_back({root, active, depth});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.active != b.active) return a.active;
        if (a.depth != b.depth) return a.depth < b.depth;
        return a.root < b.root;
    });
    std::vector<Item> chosen;
    for (auto& it : items) {
        bool already = false;
        for (auto& c : chosen)
            if (c.root == it.root || is_ancestor(rows, c.root, it.root)) already = true;
        if (already) {
            ++out.covered;
            continue;
        }
        // This program's tree holds one already chosen: take this instead, once, so nothing is heard twice.
        std::erase_if(chosen, [&](const Item& c) { return is_ancestor(rows, it.root, c.root); });
        if (chosen.size() >= most) {
            ++out.capped;
            continue;
        }
        chosen.push_back(it);
    }
    for (auto& c : chosen) out.roots.push_back(c.root);
}

// The program trees a screen share takes: those playing on an output the person listens with, never
// our own, the program that started us and its tree, or programs for calls. A tree that holds a program
// playing only where the person does not listen is replaced by the clean smaller trees of the players
// in it, and a player whose own tree is not clean is left out. Active players first, an ancestor
// instead of its descendant, at most `most` together.
Choice choose_screen(const std::vector<ProcRow>& rows, const std::vector<Player>& players, uint32_t self, uint32_t parent,
                     size_t most = kDesktopMost)
{
    Choice out;
    auto bad = only_elsewhere(players);
    std::map<uint32_t, std::vector<const Player*>> by_root;
    for (auto& p : players) {
        if (!p.pid || !p.heard || !row_of(rows, p.pid)) continue;
        uint32_t root = tree_root(rows, p.pid);
        if (root) by_root[root].push_back(&p);
    }
    std::map<uint32_t, bool> want;
    auto add = [&](uint32_t root, bool active) {
        auto [it, added] = want.try_emplace(root, false);
        if (active) it->second = true;
    };
    for (auto& [root, ps] : by_root) {
        int rule = root_rule(rows, root, self, parent);
        if (rule == 1) {
            ++out.own;
            continue;
        }
        if (rule == 2) {
            ++out.calls;
            continue;
        }
        bool active = false;
        for (auto* p : ps) active = active || p->active;
        if (!holds_bad(rows, bad, root)) {
            add(root, active);
            continue;
        }
        for (auto* p : ps) {
            uint32_t target = clean_height(rows, bad, p->pid, root, self, parent);
            if (!target) continue;  // cannot be separated from what plays only elsewhere: lost
            bool act = false;
            for (auto* q : ps)
                if (q->pid == target || is_ancestor(rows, target, q->pid)) act = act || q->active;
            add(target, act);
        }
    }
    std::vector<std::pair<uint32_t, bool>> targets(want.begin(), want.end());
    select_targets(rows, targets, most, out);
    return out;
}

// The program trees a window share takes: the window's own program tree, or, when that tree holds a
// program playing only where the person does not listen, the clean smaller trees of the heard players
// in it. A window of something we never take gives nothing.
Choice choose_window(const std::vector<ProcRow>& rows, uint32_t window_pid, const std::vector<Player>& players, uint32_t self,
                     uint32_t parent, size_t most = kDesktopMost)
{
    Choice out;
    if (!window_pid || !row_of(rows, window_pid)) return out;
    uint32_t root = tree_root(rows, window_pid);
    if (!root) return out;
    int rule = root_rule(rows, root, self, parent);
    if (rule == 1) {
        out.own = 1;
        return out;
    }
    if (rule == 2) {
        out.calls = 1;
        return out;
    }
    auto bad = only_elsewhere(players);
    if (!holds_bad(rows, bad, root)) {
        out.roots.push_back(root);
        return out;
    }
    std::map<uint32_t, bool> want;
    for (auto& p : players) {
        if (!p.pid || !p.heard || !row_of(rows, p.pid)) continue;
        if (p.pid != root && !is_ancestor(rows, root, p.pid)) continue;
        uint32_t target = clean_height(rows, bad, p.pid, root, self, parent);
        if (!target) continue;
        auto [it, added] = want.try_emplace(target, false);
        if (p.active) it->second = true;
    }
    std::vector<std::pair<uint32_t, bool>> targets(want.begin(), want.end());
    select_targets(rows, targets, most, out);
    return out;
}

// ---- one loopback client for each chosen program

struct Client {
    std::atomic<bool> leaving{false};
    std::mutex q_mutex;
    std::vector<float> pcm;
    bool primed = false;  // the mixer's alone: it has its lead and is heard
    float gain = 0;       // the mixer's alone: its fade in or out
};

struct Desktop {
    HANDLE stop = nullptr;
    HANDLE ready = nullptr;
    HANDLE wake = nullptr;  // auto-reset: the share's source or output changed
    std::mutex wish_mutex;
    DesktopWish wish;
    uint64_t generation = 0;
    std::atomic<bool> started{false};
    std::atomic<bool> ok{false};
    std::atomic<bool> failed{false};
    std::mutex list_mutex;
    std::vector<std::shared_ptr<Client>> clients;  // those the mixer takes from
    std::thread thread;
};

// One program's loopback stream, read on the desktop's own thread (never the sound sender's).
struct Worker {
    uint32_t root = 0;
    std::shared_ptr<Client> client;
    Com<IAudioClient> audio;
    Com<IAudioCaptureClient> capture;
    bool dead = false;
};

void append_client(Client& c, const float* data, size_t count)
{
    std::lock_guard lock(c.q_mutex);
    c.pcm.insert(c.pcm.end(), data, data + count);
    if (c.pcm.size() > kDesktopMaxFloats) c.pcm.erase(c.pcm.begin(), c.pcm.end() - std::ptrdiff_t(kDesktopKeepFloats));
}

void append_client_silence(Client& c, UINT32 frames)
{
    std::lock_guard lock(c.q_mutex);
    c.pcm.insert(c.pcm.end(), size_t(frames) * 2, 0.0f);
    if (c.pcm.size() > kDesktopMaxFloats) c.pcm.erase(c.pcm.begin(), c.pcm.end() - std::ptrdiff_t(kDesktopKeepFloats));
}

bool drain_client(IAudioCaptureClient* capture, Client& c)
{
    // GetBuffer itself says when there is nothing, which saves a call a packet beside GetNextPacketSize.
    for (;;) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        HRESULT hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY) return true;
        if (FAILED(hr)) return false;
        if (frames > 0) {
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                append_client_silence(c, frames);
            else if (!data) {
                capture->ReleaseBuffer(frames);
                return false;
            }
            else
                append_client(c, reinterpret_cast<const float*>(data), size_t(frames) * 2);
        }
        hr = capture->ReleaseBuffer(frames);
        if (FAILED(hr)) return false;
    }
}

class ActivateHandler final : public IActivateAudioInterfaceCompletionHandler {
  public:
    ActivateHandler() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ActivateHandler() { if (done_) CloseHandle(done_); }
    HANDLE done() const { return done_; }
    HRESULT result = E_UNEXPECTED;
    Com<IAudioClient> client;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) noexcept override
    {
        if (!object) return E_POINTER;
        if (IsEqualGUID(riid, __uuidof(IUnknown)) ||
            IsEqualGUID(riid, __uuidof(IActivateAudioInterfaceCompletionHandler))) {
            *object = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualGUID(riid, __uuidof(IAgileObject))) {
            // IAgileObject adds no methods, so the same vtable starts with QueryInterface, AddRef, Release.
            *object = reinterpret_cast<IAgileObject*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ULONG(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() noexcept override
    {
        LONG n = InterlockedDecrement(&refs_);
        if (n == 0) delete this;
        return ULONG(n);
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) noexcept override
    {
        AddRef();
        HRESULT activated = E_UNEXPECTED;
        Com<IUnknown> unknown;
        HRESULT hr = operation ? operation->GetActivateResult(&activated, unknown.out()) : E_POINTER;
        if (FAILED(hr))
            result = hr;
        else if (FAILED(activated))
            result = activated;
        else if (!unknown)
            result = E_NOINTERFACE;
        else {
            hr = unknown->QueryInterface(__uuidof(IAudioClient), client.out_void());
            result = FAILED(hr) ? hr : S_OK;
        }
        if (done_) SetEvent(done_);
        Release();
        return S_OK;
    }

  private:
    LONG refs_ = 1;
    HANDLE done_ = nullptr;
};

std::string device_id(IMMDevice* d)
{
    LPWSTR id = nullptr;
    if (!d || FAILED(d->GetId(&id)) || !id) return {};
    std::string s = narrow(id);
    CoTaskMemFree(id);
    return s;
}

struct Endpoint {
    Com<IMMDevice> device;
    std::string id;
};

bool find_endpoint(IMMDeviceEnumerator* en, const std::string& id, Com<IMMDevice>& out)
{
    Com<IMMDeviceCollection> all;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.out())) || !all) return false;
    UINT count = 0;
    if (FAILED(all->GetCount(&count))) return false;
    for (UINT i = 0; i < count; ++i) {
        Com<IMMDevice> d;
        if (FAILED(all->Item(i, d.out())) || !d) continue;
        if (device_id(d.get()) == id) {
            out = std::move(d);
            return true;
        }
    }
    return false;
}

// The outputs the person listens with: the one bludcord uses (or the default) and the default outputs
// for console and multimedia. In a test run only the one BLUDCORD_AV_TEST_SOUND names, never a default.
// A program that plays on one of these and on a virtual cable at once is taken whole: process loopback
// follows its process tree and cannot tell one of its outputs from another.
std::vector<Endpoint> heard_endpoints(IMMDeviceEnumerator* en, const std::string& output)
{
    std::vector<Endpoint> out;
    auto add = [&](Com<IMMDevice> d) {
        if (!d) return;
        std::string id = device_id(d.get());
        if (id.empty()) return;
        for (auto& e : out)
            if (e.id == id) return;
        out.push_back({std::move(d), std::move(id)});
    };
    if (testing()) {
        const char* only = getenv("BLUDCORD_AV_TEST_SOUND");
        if (!only || !*only) return out;
        Com<IMMDevice> d;
        if (find_endpoint(en, only, d)) add(std::move(d));
        return out;
    }
    for (ERole role : {eConsole, eMultimedia, eCommunications}) {
        Com<IMMDevice> d;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, role, d.out()))) add(std::move(d));
    }
    if (!output.empty()) {
        Com<IMMDevice> d;
        if (find_endpoint(en, output, d)) add(std::move(d));
    }
    return out;
}

// The processes with a session that has not expired under `manager`, and whether any of them plays now.
void read_sessions(IAudioSessionManager2* manager, std::map<uint32_t, bool>& players)
{
    Com<IAudioSessionEnumerator> sessions;
    if (!manager || FAILED(manager->GetSessionEnumerator(sessions.out())) || !sessions) return;
    int count = 0;
    if (FAILED(sessions->GetCount(&count))) return;
    for (int i = 0; i < count; ++i) {
        Com<IAudioSessionControl> control;
        if (FAILED(sessions->GetSession(i, control.out())) || !control) continue;
        AudioSessionState state = AudioSessionStateExpired;
        if (FAILED(control->GetState(&state)) || state == AudioSessionStateExpired) continue;
        Com<IAudioSessionControl2> control2;
        if (FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2), control2.out_void())) || !control2) continue;
        if (control2->IsSystemSoundsSession() == S_OK) continue;
        DWORD pid = 0;
        if (FAILED(control2->GetProcessId(&pid)) || !pid) continue;
        auto [it, added] = players.try_emplace(uint32_t(pid), false);
        if (state == AudioSessionStateActive) it->second = true;
    }
}

void scan_sessions(IMMDevice* dev, std::map<uint32_t, bool>& players)
{
    Com<IAudioSessionManager2> manager;
    if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.out_void())) || !manager) return;
    read_sessions(manager.get(), players);
}

std::wstring lower_wide(std::wstring s)
{
    for (auto& c : s) c = wchar_t(std::towlower(c));
    return s;
}

// SYSTEM_PROCESS_INFORMATION, up to the parent process id; the same fields Toolhelp hands out, from
// one call rather than several passes over every process.
struct NtName {
    USHORT length, maximum;
    PWSTR buffer;
};
struct NtProcess {
    ULONG next;
    ULONG threads;
    LONGLONG working_set_private;
    ULONG hard_faults;
    ULONG threads_high;
    ULONGLONG cycle_time;
    LONGLONG create_time, user_time, kernel_time;
    NtName image;
    LONG base_priority;
    HANDLE pid;
    HANDLE parent;
};
static_assert(offsetof(NtProcess, image) == 0x38, "NtProcess layout");
static_assert(offsetof(NtProcess, pid) == 0x50 && offsetof(NtProcess, parent) == 0x58, "NtProcess layout");

ProcSnap take_procs()
{
    ProcSnap snap;
    using Query = LONG(WINAPI*)(ULONG, PVOID, ULONG, PULONG);
    static const Query query = [] {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        return nt ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(nt, "NtQuerySystemInformation"))) : nullptr;
    }();
    if (query) {
        thread_local std::vector<uint8_t> buffer;
        if (buffer.size() < (1u << 20)) buffer.resize(1u << 20);
        ULONG needed = 0;
        LONG status = query(5, buffer.data(), ULONG(buffer.size()), &needed);
        if (status == LONG(0xC0000004) && needed > buffer.size()) {
            buffer.resize(size_t(needed) + 65536);
            status = query(5, buffer.data(), ULONG(buffer.size()), &needed);
        }
        if (status == 0) {
            for (size_t at = 0; at + sizeof(NtProcess) <= buffer.size();) {
                const auto* e = reinterpret_cast<const NtProcess*>(buffer.data() + at);
                uint32_t pid = uint32_t(uintptr_t(e->pid));
                if (pid) {
                    std::wstring name;
                    if (e->image.buffer && e->image.length) name.assign(e->image.buffer, e->image.length / sizeof(wchar_t));
                    snap.index[pid] = snap.rows.size();
                    snap.rows.push_back({pid, uint32_t(uintptr_t(e->parent)), narrow(lower_wide(std::move(name)))});
                }
                if (!e->next) break;
                at += e->next;
            }
            return snap;
        }
    }
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (h == INVALID_HANDLE_VALUE) return snap;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    if (Process32FirstW(h, &e)) {
        do {
            if (!e.th32ProcessID) continue;
            snap.index[e.th32ProcessID] = snap.rows.size();
            snap.rows.push_back({e.th32ProcessID, e.th32ParentProcessID, narrow(lower_wide(e.szExeFile))});
        } while (Process32NextW(h, &e));
    }
    CloseHandle(h);
    return snap;
}

std::string full_exe(ProcSnap& snap, uint32_t pid)
{
    auto it = snap.full.find(pid);
    if (it != snap.full.end()) return it->second;
    std::string path;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        std::wstring full(32768, L'\0');
        DWORD got = DWORD(full.size());
        if (QueryFullProcessImageNameW(p, 0, full.data(), &got) && got) {
            full.resize(got);
            path = narrow(lower_wide(std::move(full)));
        }
        CloseHandle(p);
    }
    snap.full[pid] = path;
    return path;
}

// Gives `pid` and the ancestors of its program (the same executable's name) their full paths, as far
// as they match. Opening other programs is slow, so only these are asked.
void resolve_program(ProcSnap& snap, uint32_t pid)
{
    auto at = snap.index.find(pid);
    if (at == snap.index.end()) return;
    std::vector<size_t> chain;
    size_t cur = at->second;
    for (int n = 0; n < 64; ++n) {
        chain.push_back(cur);
        const ProcRow& r = snap.rows[cur];
        auto up = snap.index.find(r.parent);
        if (!r.parent || r.parent == r.pid || up == snap.index.end()) break;
        if (exe_base(snap.rows[up->second].path) != exe_base(r.path)) break;
        cur = up->second;
    }
    std::string child;
    for (size_t i = 0; i < chain.size(); ++i) {
        ProcRow& r = snap.rows[chain[i]];
        std::string full = full_exe(snap, r.pid);
        if (full.empty()) return;
        if (i && full != child) return;
        r.path = full;
        child = full;
    }
}

uint32_t parent_of(const std::vector<ProcRow>& rows, uint32_t pid)
{
    const ProcRow* r = row_of(rows, pid);
    return r && r->parent != pid ? r->parent : 0;
}

// A test can hardly share a screen, so BLUDCORD_AV_TEST_SOUND_SOURCE names a file holding the source
// the sound is to be taken from ("m:..." or "w:<number>"), read anew each time; otherwise the share's
// own source is used.
DesktopWish wish_now(const DesktopWish& w)
{
    DesktopWish out = w;
    out.output = sound::output_device();
    if (testing()) {
        const char* path = getenv("BLUDCORD_AV_TEST_SOUND_SOURCE");
        if (path && *path)
            if (FILE* f = open_file(path, "rb")) {
                char b[128];
                std::string s(b, fread(b, 1, sizeof b, f));
                fclose(f);
                while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
                size_t at = 0;
                while (at < s.size() && std::isspace(static_cast<unsigned char>(s[at]))) ++at;
                s.erase(0, at);
                if (!s.empty()) out.source = s;
            }
    }
    return out;
}

// Opens one process-tree loopback client and reads it on a thread of its own.
bool open_client(uint32_t root, Worker& out)
{
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    params.ProcessLoopbackParams.TargetProcessId = root;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof(params);
    pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    ActivateHandler* handler = new ActivateHandler();
    if (!handler->done()) {
        handler->Release();
        say("desktop sound: could not create an event");
        return false;
    }
    Com<IActivateAudioInterfaceAsyncOperation> operation;
    HRESULT hr = ActivateAudioInterfaceAsync(kProcessLoopback, __uuidof(IAudioClient), &pv, handler, operation.out());
    if (FAILED(hr)) {
        say("desktop sound: process loopback is unavailable (0x%08lX)", static_cast<unsigned long>(hr));
        handler->Release();
        return false;
    }
    DWORD wait = WaitForSingleObject(handler->done(), 5000);
    HRESULT activated = E_UNEXPECTED;
    Com<IAudioClient> client;
    if (wait == WAIT_OBJECT_0) {
        activated = handler->result;
        client = handler->client;
    }
    operation.reset();
    handler->Release();
    if (wait != WAIT_OBJECT_0) {
        say("desktop sound: process loopback activation timed out");
        return false;
    }
    if (FAILED(activated) || !client) {
        say("desktop sound: process loopback activation failed (0x%08lX)", static_cast<unsigned long>(activated));
        return false;
    }

    // Read by one timer every 10 ms, not an event for each stream: a process loopback holds only about
    // 30 ms unread, so the look is closer together than that. 80 ms in the endpoint's own buffer.
    WAVEFORMATEXTENSIBLE format = float_format(2, SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            hns_for(4 * kFrame), 0, &format.Format, nullptr);
    if (FAILED(hr)) {
        log_hr("desktop sound: initialize failed", hr);
        return false;
    }
    Com<IAudioCaptureClient> capture;
    hr = client->GetService(__uuidof(IAudioCaptureClient), capture.out_void());
    if (FAILED(hr)) {
        log_hr("desktop sound: capture service failed", hr);
        return false;
    }
    hr = client->Start();
    if (FAILED(hr)) {
        log_hr("desktop sound: start failed", hr);
        return false;
    }
    auto c = std::make_shared<Client>();
    out.root = root;
    out.client = std::move(c);
    out.audio = std::move(client);
    out.capture = std::move(capture);
    return true;
}

bool run_desktop(const std::shared_ptr<Desktop>& d)
{
    Mta mta;
    ProAudio pro;
    Com<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator.out_void());
    if (FAILED(hr)) {
        log_hr("desktop sound: sound service unavailable", hr);
        return false;
    }
    std::vector<Worker> workers;
    auto stop_worker = [&](Worker& w) {
        w.client->leaving = true;
        if (w.audio) w.audio->Stop();
        w.capture.reset();
        w.audio.reset();
    };
    // Endpoints, their session managers and the process table are kept from one look to the next:
    // COM activation and a whole process list every second cost more than the sound itself.
    std::map<std::string, Com<IMMDevice>> devices;
    std::map<std::string, Com<IAudioSessionManager2>> managers;
    auto heard_now = [&](const std::string& output) {
        std::vector<Endpoint> out;
        auto add = [&](Com<IMMDevice> d) {
            if (!d) return;
            std::string id = device_id(d.get());
            if (id.empty()) return;
            for (auto& e : out)
                if (e.id == id) return;
            out.push_back({std::move(d), std::move(id)});
        };
        auto named = [&](const std::string& id) {
            auto it = devices.find(id);
            if (it != devices.end()) {
                add(it->second);
                return;
            }
            Com<IMMDevice> d;
            if (find_endpoint(enumerator.get(), id, d)) {
                devices[id] = d;
                add(std::move(d));
            }
        };
        if (testing()) {
            const char* only = getenv("BLUDCORD_AV_TEST_SOUND");
            if (only && *only) named(only);
            return out;
        }
        for (ERole role : {eConsole, eMultimedia, eCommunications}) {
            Com<IMMDevice> d;
            if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, role, d.out()))) add(std::move(d));
        }
        if (!output.empty()) named(output);
        return out;
    };
    auto all_render = [&]() {
        std::vector<Endpoint> out;
        Com<IMMDeviceCollection> all;
        if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.out())) || !all) return out;
        UINT n = 0;
        if (FAILED(all->GetCount(&n))) return out;
        for (UINT i = 0; i < n; ++i) {
            Com<IMMDevice> d;
            if (FAILED(all->Item(i, d.out())) || !d) continue;
            std::string id = device_id(d.get());
            if (id.empty()) continue;
            devices[id] = d;
            out.push_back({std::move(d), std::move(id)});
        }
        return out;
    };
    ProcSnap snap;
    std::vector<uint32_t> snap_players;
    uint32_t snap_window = 0;
    bool snap_for_window = false;
    int64_t snap_at = 0;
    std::vector<Endpoint> all_eps;
    int64_t all_eps_at = 0;
    auto apply = [&](const DesktopWish& raw, bool first) -> bool {
        DesktopWish wish = wish_now(raw);
        int64_t now = now_ms();
        uint32_t self = GetCurrentProcessId();
        std::vector<uint32_t> want;
        bool window = wish.source.rfind("w:", 0) == 0;
        uint32_t window_pid = 0;
        if (window) {
            char* end = nullptr;
            unsigned long long number = strtoull(wish.source.c_str() + 2, &end, 10);
            HWND hwnd = end && end != wish.source.c_str() + 2 && !*end && number ? reinterpret_cast<HWND>(uintptr_t(number)) : nullptr;
            DWORD pid = 0;
            if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
            window_pid = uint32_t(pid);
        }
        // Every output is looked at: the ones the person listens with say who may be taken, and the
        // others say whose processes play only elsewhere, which taints a whole program tree. The list
        // of outputs is kept a few seconds, since a device appearing is not a second's news.
        if (all_eps.empty() || now - all_eps_at >= 5000) {
            all_eps = all_render();
            all_eps_at = now;
        }
        std::set<std::string> heard_ids, seen;
        std::vector<Endpoint> scan = all_eps;
        for (auto& ep : heard_now(wish.output)) {
            heard_ids.insert(ep.id);
            scan.push_back(ep);
        }
        std::map<uint32_t, Player> found;
        for (auto& ep : scan) {
            if (!seen.insert(ep.id).second) continue;
            bool heard = heard_ids.contains(ep.id);
            auto& manager = managers[ep.id];
            if (!manager && (FAILED(ep.device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.out_void())) || !manager))
                continue;
            std::map<uint32_t, bool> there;
            read_sessions(manager.get(), there);
            for (auto& [pid, active] : there) {
                auto& pl = found[pid];
                pl.pid = pid;
                if (heard) {
                    pl.heard = true;
                    pl.active = pl.active || active;
                }
                else pl.other = true;
            }
        }
        std::vector<Player> players;
        std::vector<uint32_t> player_pids;
        for (auto& [pid, pl] : found) {
            players.push_back(pl);
            player_pids.push_back(pid);
        }
        bool missing = snap.rows.empty();
        if (!missing) {
            if (window && window_pid && !snap.index.contains(window_pid)) missing = true;
            for (uint32_t pid : player_pids)
                if (!snap.index.contains(pid)) missing = true;
        }
        bool same = window ? (snap_for_window && snap_window == window_pid)
                           : (!snap_for_window && snap_players == player_pids);
        if (missing || !same || now - snap_at >= 5000) {
            snap = take_procs();
            snap_at = now;
            snap_for_window = window;
            snap_players = window ? std::vector<uint32_t>{} : player_pids;
            snap_window = window ? window_pid : 0;
        }
        uint32_t parent = parent_of(snap.rows, self);
        for (uint32_t pid : player_pids) resolve_program(snap, pid);
        if (window) {
            if (window_pid) {
                resolve_program(snap, window_pid);
                want = choose_window(snap.rows, window_pid, players, self, parent).roots;
            }
        }
        else {
            want = choose_screen(snap.rows, players, self, parent, kDesktopMost).roots;
        }
        for (auto it = workers.begin(); it != workers.end();) {
            bool still = !it->dead && std::find(want.begin(), want.end(), it->root) != want.end();
            if (!still) {
                stop_worker(*it);
                it = workers.erase(it);
            }
            else ++it;
        }
        for (uint32_t root : want) {
            if (std::any_of(workers.begin(), workers.end(), [&](const Worker& w) { return w.root == root; })) continue;
            Worker w;
            if (!open_client(root, w)) {
                if (window && first) return false;
                continue;
            }
            {
                std::lock_guard lock(d->list_mutex);
                d->clients.push_back(w.client);
            }
            workers.push_back(std::move(w));
        }
        return true;
    };
    DesktopWish wish;
    uint64_t generation = 0;
    {
        std::lock_guard lock(d->wish_mutex);
        wish = d->wish;
        generation = d->generation;
    }
    if (!apply(wish, true)) {
        for (auto& w : workers) stop_worker(w);
        return false;
    }
    d->started = true;
    d->ok = true;
    SetEvent(d->ready);
    Handle timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    if (!timer) timer = Handle(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -100000;  // 10 ms from now, then every 10 ms
        if (!SetWaitableTimer(timer.h, &due, 10, nullptr, nullptr, FALSE)) timer = Handle();
    }
    int64_t scan_at = now_ms() + 1000;
    while (true) {
        HANDLE handles[3] = {d->stop, d->wake, timer ? timer.h : nullptr};
        DWORD count = timer ? 3 : 2;
        DWORD r = WaitForMultipleObjects(count, handles, FALSE, timer ? INFINITE : 10);
        if (r == WAIT_OBJECT_0 || r == WAIT_FAILED) break;
        bool scan = r == WAIT_OBJECT_0 + 1;
        bool tick = r == WAIT_TIMEOUT || (timer && r == WAIT_OBJECT_0 + 2);
        if (tick) {
            bool dead = false;
            for (auto& w : workers) {
                if (w.dead) continue;
                if (!drain_client(w.capture.get(), *w.client)) {
                    w.dead = true;
                    dead = true;
                    say("desktop sound: a stream stopped");
                }
            }
            if (dead || now_ms() >= scan_at) scan = true;
        }
        if (!scan) continue;
        scan_at = now_ms() + 1000;
        // Empty the streams before the look: what arrives while it runs is then one ordinary tick's
        // worth at most, not a burst that would push a program's sound over its 120 ms.
        for (auto& w : workers)
            if (!w.dead && !drain_client(w.capture.get(), *w.client)) w.dead = true;
        {
            std::lock_guard lock(d->wish_mutex);
            if (d->generation != generation) {
                generation = d->generation;
                wish = d->wish;
            }
        }
        apply(wish, false);
    }
    if (timer) CancelWaitableTimer(timer.h);
    for (auto& w : workers) stop_worker(w);
    return true;
}

void desktop_thread(std::shared_ptr<Desktop> d)
{
    name_thread("av-dsound");
    try {
        if (run_desktop(d)) return;
    }
    catch (...) {
    }
    d->failed = true;
    if (!d->started.exchange(true)) {
        d->ok = false;
        SetEvent(d->ready);
    }
}

// Reads only: how many programs a screen share would take now, and how many are left out and why. No
// audio is opened, no sound is kept, and no process name is printed.
void count_check()
{
    Mta mta;
    Com<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), en.out_void()))) {
        say("sound count: no sound service");
        return;
    }
    FILETIME c0, e0, k0, u0, c1, e1, k1, u1;
    GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k0, &u0);
    int64_t began = now_us();
    size_t taken = 0, calls = 0, own = 0, other = 0;
    for (int round = 0; round < 10; ++round) {
        if (round) {
            int64_t wait = began + int64_t(round) * 1000000 - now_us();
            if (wait > 0) Sleep(DWORD((wait + 999) / 1000));
        }
        auto heard = heard_endpoints(en.get(), sound::output_device());
        std::set<std::string> heard_ids;
        std::map<uint32_t, bool> players;
        for (auto& ep : heard) {
            heard_ids.insert(ep.id);
            scan_sessions(ep.device.get(), players);
        }
        std::map<uint32_t, bool> elsewhere;
        Com<IMMDeviceCollection> all;
        if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.out())) && all) {
            UINT n = 0;
            if (SUCCEEDED(all->GetCount(&n)))
                for (UINT i = 0; i < n; ++i) {
                    Com<IMMDevice> dev;
                    if (FAILED(all->Item(i, dev.out())) || !dev) continue;
                    if (heard_ids.contains(device_id(dev.get()))) continue;
                    std::map<uint32_t, bool> there;
                    scan_sessions(dev.get(), there);
                    for (auto& [pid, active] : there) {
                        auto [it, added] = elsewhere.try_emplace(pid, false);
                        if (active) it->second = true;
                    }
                }
        }
        ProcSnap snap = take_procs();
        uint32_t self = GetCurrentProcessId(), parent = parent_of(snap.rows, self);
        std::map<uint32_t, Player> everyone;
        for (auto& [pid, active] : players) {
            auto& p = everyone[pid];
            p.pid = pid;
            p.heard = true;
            p.active = active;
        }
        for (auto& [pid, active] : elsewhere) {
            auto& p = everyone[pid];
            p.pid = pid;
            p.other = true;
        }
        std::vector<Player> list;
        for (auto& [pid, p] : everyone) {
            resolve_program(snap, pid);
            list.push_back(p);
        }
        Choice choice = choose_screen(snap.rows, list, self, parent, kDesktopMost);
        taken = choice.roots.size();
        calls = choice.calls;
        own = choice.own;
        std::set<uint32_t> taken_roots(choice.roots.begin(), choice.roots.end());
        std::set<uint32_t> other_roots;
        for (auto& [pid, active] : elsewhere) {
            if (!row_of(snap.rows, pid)) continue;
            uint32_t root = tree_root(snap.rows, pid);
            if (!root) continue;
            bool on_heard = false;
            for (auto& [hp, ha] : players)
                if (tree_root(snap.rows, hp) == root) on_heard = true;
            if (on_heard || taken_roots.contains(root)) continue;
            if (root_rule(snap.rows, root, self, parent) != 0) continue;
            other_roots.insert(root);
        }
        other = other_roots.size();
    }
    if (int64_t left = began + 10000000 - now_us(); left > 0) Sleep(DWORD((left + 999) / 1000));
    GetProcessTimes(GetCurrentProcess(), &c1, &e1, &k1, &u1);
    auto ticks = [](const FILETIME& a, const FILETIME& b) {
        auto val = [](const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        return double(val(a) - val(b)) / 1e7;
    };
    double secs = double(now_us() - began) / 1e6;
    double cpu = ticks(k1, k0) + ticks(u1, u0);
    say("sound count: taken=%zu excluded: calls=%zu own=%zu other-device=%zu", taken, calls, own, other);
    say("sound count: cpu=%.2f%% over %.1fs", cpu * 100.0 / std::max(secs, 0.001), secs);
}

} // namespace

bool open_in(const std::string& device)
{
    std::lock_guard guard(pulse_mutex);
    stop_stream(in_stream);
    auto s = std::make_shared<Stream>();
    s->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s->stop || !s->ready) {
        say("microphone: could not create events");
        if (s->stop) CloseHandle(s->stop);
        if (s->ready) CloseHandle(s->ready);
        return false;
    }
    try {
        s->thread = std::thread(in_thread, s, device);
    }
    catch (...) {
        say("microphone: could not start a thread");
        CloseHandle(s->stop);
        CloseHandle(s->ready);
        return false;
    }
    DWORD wait = WaitForSingleObject(s->ready, 5000);
    if (wait != WAIT_OBJECT_0 || !s->ok.load()) {
        if (wait != WAIT_OBJECT_0) say("microphone: opening timed out");
        SetEvent(s->stop);
        if (s->thread.joinable()) s->thread.join();
        CloseHandle(s->stop);
        CloseHandle(s->ready);
        return false;
    }
    in_stream = std::move(s);
    return true;
}

void close_in()
{
    std::lock_guard guard(pulse_mutex);
    stop_stream(in_stream);
}

bool open_out(const std::string& device)
{
    std::lock_guard guard(pulse_mutex);
    stop_stream(out_stream);
    auto s = std::make_shared<Stream>();
    s->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s->stop || !s->ready) {
        say("speakers: could not create events");
        if (s->stop) CloseHandle(s->stop);
        if (s->ready) CloseHandle(s->ready);
        return false;
    }
    try {
        s->thread = std::thread(out_thread, s, device);
    }
    catch (...) {
        say("speakers: could not start a thread");
        CloseHandle(s->stop);
        CloseHandle(s->ready);
        return false;
    }
    DWORD wait = WaitForSingleObject(s->ready, 5000);
    if (wait != WAIT_OBJECT_0 || !s->ok.load()) {
        if (wait != WAIT_OBJECT_0) say("speakers: opening timed out");
        SetEvent(s->stop);
        if (s->thread.joinable()) s->thread.join();
        CloseHandle(s->stop);
        CloseHandle(s->ready);
        return false;
    }
    out_stream = std::move(s);
    return true;
}

void close_out()
{
    std::lock_guard guard(pulse_mutex);
    stop_stream(out_stream);
}

bool in_good()
{
    std::lock_guard guard(pulse_mutex);
    if (!in_stream || in_stream->failed.load()) return false;
    if (in_stream->uses_default && in_epoch.load(std::memory_order_relaxed) != in_stream->epoch) return false;
    if (in_stream->missed && came_epoch.load(std::memory_order_relaxed) != in_stream->came) return false;
    return true;
}

bool out_good()
{
    std::lock_guard guard(pulse_mutex);
    if (!out_stream || out_stream->failed.load()) return false;
    if (out_stream->uses_default && out_epoch.load(std::memory_order_relaxed) != out_stream->epoch) return false;
    if (out_stream->missed && came_epoch.load(std::memory_order_relaxed) != out_stream->came) return false;
    return true;
}

bool devices(std::vector<Device>& inputs, std::vector<Device>& outputs)
{
    if (getenv("BLUDCORD_AV_SOUND_COUNT")) count_check();
    Mta mta;
    Com<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), enumerator.out_void());
    if (FAILED(hr)) return false;
    bool in_ok = collect(enumerator.get(), eCapture, inputs);
    bool out_ok = collect(enumerator.get(), eRender, outputs);
    return in_ok && out_ok;
}

void close()
{
    // Every stream releases its own COM objects and notification registration on its thread;
    // WASAPI keeps no shared server connection to drop here.
}

bool open_desktop(const DesktopWish& wish)
{
    std::lock_guard guard(pulse_mutex);
    if (testing()) {
        const char* only = getenv("BLUDCORD_AV_TEST_SOUND");
        if (!only || !*only) return false;
    }
    if (desktop_stream) {
        if (!desktop_stream->ok.load() || desktop_stream->failed.load()) return false;
        {
            std::lock_guard lock(desktop_stream->wish_mutex);
            desktop_stream->wish = wish;
            ++desktop_stream->generation;
        }
        SetEvent(desktop_stream->wake);
        return true;
    }
    auto d = std::make_shared<Desktop>();
    d->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d->ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    d->wish = wish;
    d->generation = 1;
    if (!d->stop || !d->ready || !d->wake) {
        say("desktop sound: could not create events");
        if (d->stop) CloseHandle(d->stop);
        if (d->ready) CloseHandle(d->ready);
        if (d->wake) CloseHandle(d->wake);
        return false;
    }
    try {
        d->thread = std::thread(desktop_thread, d);
    }
    catch (...) {
        say("desktop sound: could not start a thread");
        CloseHandle(d->stop);
        CloseHandle(d->ready);
        CloseHandle(d->wake);
        return false;
    }
    DWORD wait = WaitForSingleObject(d->ready, 5000);
    if (wait != WAIT_OBJECT_0 || !d->ok.load()) {
        if (wait != WAIT_OBJECT_0) say("desktop sound: starting timed out");
        SetEvent(d->stop);
        if (d->thread.joinable()) d->thread.join();
        CloseHandle(d->stop);
        CloseHandle(d->ready);
        CloseHandle(d->wake);
        return false;
    }
    desktop_stream = std::move(d);
    return true;
}

void read_desktop(float* pcm, int frames)
{
    std::fill(pcm, pcm + 2 * frames, 0.0f);
    std::shared_ptr<Desktop> d;
    {
        std::lock_guard guard(pulse_mutex);
        d = desktop_stream;
    }
    if (!d) return;
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard lock(d->list_mutex);
        clients = d->clients;
    }
    // Each program gives what it has of the next 20 ms; what it is missing is silence. A program that
    // comes fades in and one that goes fades out over 5 ms, so neither makes a click.
    const float step = 1.0f / float(kRate / 200);
    std::vector<std::shared_ptr<Client>> over;
    for (auto& c : clients) {
        std::lock_guard lock(c->q_mutex);
        bool leaving = c->leaving.load(std::memory_order_relaxed);
        if (!c->primed) {
            if (leaving) {
                over.push_back(c);
                continue;
            }
            if (c->pcm.size() < kDesktopPrimeFloats) continue;
            c->primed = true;
            c->gain = 0;
        }
        size_t have = std::min(c->pcm.size(), size_t(frames) * 2);
        size_t n = have / 2;
        const float* src = c->pcm.data();
        float g = c->gain;
        if (leaving) {
            float was = g;
            for (int i = 0; i < frames && g > 0.0f; ++i) {
                g = std::max(0.0f, g - step);
                if (size_t(i) < n) {
                    pcm[size_t(i) * 2] += src[size_t(i) * 2] * g;
                    pcm[size_t(i) * 2 + 1] += src[size_t(i) * 2 + 1] * g;
                }
            }
            g = std::max(0.0f, was - step * float(frames));
        }
        else if (g >= 1.0f) {
            for (size_t i = 0; i < have; ++i) pcm[i] += src[i];
        }
        else {
            size_t i = 0;
            for (; i < size_t(frames) && g < 1.0f; ++i) {
                g = std::min(1.0f, g + step);
                if (i < n) {
                    pcm[i * 2] += src[i * 2] * g;
                    pcm[i * 2 + 1] += src[i * 2 + 1] * g;
                }
            }
            for (; i < n; ++i) {
                pcm[i * 2] += src[i * 2];
                pcm[i * 2 + 1] += src[i * 2 + 1];
            }
            if (g < 1.0f) g = std::min(1.0f, g + step * float(frames - int(i)));
        }
        c->gain = g;
        c->pcm.erase(c->pcm.begin(), c->pcm.begin() + std::ptrdiff_t(have));
        if (leaving && g <= 0.0f)
            over.push_back(c);
        else if (!leaving && c->pcm.empty()) {
            c->primed = false;  // starved: gather a fresh lead rather than play half frames
            c->gain = 0;
        }
    }
    for (int i = 0; i < 2 * frames; ++i) pcm[i] = std::clamp(pcm[i], -1.0f, 1.0f);
    if (!over.empty()) {
        std::lock_guard lock(d->list_mutex);
        for (auto& c : over) std::erase(d->clients, c);
    }
}

void close_desktop()
{
    std::lock_guard guard(pulse_mutex);
    auto d = std::move(desktop_stream);
    if (!d) return;
    if (d->stop) SetEvent(d->stop);
    if (d->thread.joinable()) d->thread.join();
    if (d->stop) CloseHandle(d->stop);
    if (d->ready) CloseHandle(d->ready);
    if (d->wake) CloseHandle(d->wake);
}

bool choose_test(std::string& why)
{
    why.clear();
    auto fail = [&](const char* text) {
        if (why.empty()) why = text;
    };
    auto same = [](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) { return a == b; };
    std::vector<ProcRow> rows = {
        {10, 0, "c:\\windows\\explorer.exe"},
        {100, 10, "c:\\chrome\\chrome.exe"},
        {101, 100, "c:\\chrome\\chrome.exe"},
        {102, 101, "c:\\chrome\\chrome.exe"},
        {200, 10, "c:\\game\\game.exe"},
        {201, 200, "c:\\game\\game.exe"},
        {202, 201, "c:\\game\\helper.exe"},
        {300, 10, "c:\\discord\\discord.exe"},
        {301, 300, "c:\\discord\\discord.exe"},
        {310, 10, "c:\\discordptb\\discordptb.exe"},
        {320, 10, "c:\\discordcanary\\discordcanary.exe"},
        {400, 10, "c:\\launcher\\launcher.exe"},
        {401, 400, "c:\\discord\\discord.exe"},
        {700, 10, "c:\\python\\python.exe"},
        {800, 10, "c:\\bludcord\\bludcord.exe"},
        {801, 800, "c:\\bludcord\\bludcord.exe"},
        {810, 800, "c:\\windows\\cmd.exe"},
        {900, 800, "c:\\bludcord\\bludcord-av.exe"},
        {901, 900, "c:\\bludcord\\bludcord-av.exe"},
        {1000, 10, "c:\\launcher\\launcher.exe"},
        {1001, 1000, "c:\\tool\\tool.exe"},
        {1010, 10, "c:\\app\\app.exe"},
        {1011, 1010, "c:\\tool\\tool.exe"},
        {1012, 1010, "c:\\app\\app.exe"},
        {1013, 1012, "c:\\tool\\tool.exe"},
        {1020, 10, "c:\\launcher\\launcher.exe"},
        {1021, 1020, "c:\\tool\\tool.exe"},
        {1022, 1021, "c:\\game\\game.exe"},
        {1030, 10, "c:\\mix\\mix.exe"},
        {1031, 1030, "c:\\mix\\mix.exe"},
        {1040, 10, "c:\\runner\\runner.exe"},
        {1041, 1040, "c:\\tool\\tool.exe"},
        {1042, 1040, "c:\\runner\\runner.exe"},
        {1050, 10, "c:\\other\\other.exe"},
        {1051, 1050, "c:\\tool\\tool.exe"},
    };
    const uint32_t self = 900, parent = 800;
    auto H = [](uint32_t pid, bool active = true) { return Player{pid, active, true, false}; };
    auto O = [](uint32_t pid) { return Player{pid, false, false, true}; };
    auto B = [](uint32_t pid) { return Player{pid, true, true, true}; };  // plays on heard and elsewhere
    auto win = [&](uint32_t pid, std::vector<Player> ps = {}) { return choose_window(rows, pid, ps, self, parent).roots; };
    if (tree_root(rows, 102) != 100) fail("a child's root is not the top process of its program");
    if (!same(win(101), {100})) fail("a browser window did not take the whole browser");
    if (!same(win(200), {200})) fail("a window's own program was not taken");
    if (!same(choose_screen(rows, {H(102)}, self, parent).roots, {100}))
        fail("a player below the program's top was not taken once");
    if (!same(choose_screen(rows, {H(200), H(202, false)}, self, parent).roots, {200}))
        fail("a program and a program it started were both taken");
    if (!same(choose_screen(rows, {H(200, false), H(202)}, self, parent).roots, {200}))
        fail("an ancestor was not taken once instead of its child");
    {
        auto c = choose_screen(rows, {H(301), H(310), H(320)}, self, parent);
        if (!c.roots.empty() || c.calls != 3) fail("official Discord was not left out");
    }
    {
        auto c = choose_screen(rows, {H(400)}, self, parent);
        if (!c.roots.empty() || c.calls != 1) fail("a program that holds official Discord was not left out");
    }
    if (!win(301).empty()) fail("a Discord window was taken");
    for (const char* name : {"discorddevelopment", "vesktop", "legcord", "armcord", "webcord", "bludcord", "bludcord-av", "krew", "krew-av"}) {
        // A copy of its own, not of the tree that started us.
        std::vector<ProcRow> with = rows;
        with.push_back({2000, 10, "c:\\elsewhere\\" + std::string(name) + ".exe"});
        with.push_back({2001, 2000, "c:\\elsewhere\\" + std::string(name) + ".exe"});
        auto c = choose_screen(with, {H(2001), H(200)}, self, parent);
        if (!same(c.roots, {200}) || c.calls != 1) fail("another program for calls was taken");
        if (!choose_window(with, 2001, {}, self, parent).roots.empty()) fail("a window of another program for calls was taken");
    }
    if (!same(choose_screen(rows, {H(700)}, self, parent).roots, {700}) || plays_calls("krewel.exe")) fail("a program with a similar name was left out");
    {
        auto c = choose_screen(rows, {H(900), H(800), H(801), H(901), H(810)}, self, parent);
        if (!c.roots.empty() || c.own != 3) fail("our own process or the tree that started us was taken");
    }
    if (!win(801).empty() || !win(901).empty()) fail("a window of our own was taken");
    if (!same(choose_screen(rows, {H(700), H(0)}, self, parent).roots, {700}))
        fail("another program was left out with our own, or system sounds were taken");
    // A tree holding a program that plays only where the person does not listen: the clean smaller
    // trees of the heard players are taken instead, and what cannot be separated is left out.
    if (!choose_screen(rows, {H(1000), O(1001)}, self, parent).roots.empty())
        fail("a tree holding a program playing only elsewhere was taken whole");
    if (!same(choose_screen(rows, {H(1010), O(1011), H(1012)}, self, parent).roots, {1012}))
        fail("a clean player beside a program playing only elsewhere was not taken on its own");
    if (!same(choose_screen(rows, {H(1010), H(1012), O(1011), O(1013)}, self, parent).roots, {}))
        fail("a player whose own tree holds a program playing only elsewhere was taken");
    if (!same(choose_screen(rows, {H(1020), O(1021), H(1022)}, self, parent).roots, {1022}))
        fail("a player below a program playing only elsewhere was not taken on its own");
    if (!same(choose_screen(rows, {B(1030), H(1031)}, self, parent).roots, {1030}))
        fail("a program playing on a heard output as well was left out");
    if (!same(choose_screen(rows, {H(1010), B(1011), H(1012)}, self, parent).roots, {1010}))
        fail("a program playing on a heard output as well made its tree unsafe");
    if (!same(win(1040, {H(1040), O(1041), H(1042)}), {1042}))
        fail("a tainted window did not fall back to its clean player");
    if (!win(1050, {O(1051)}).empty()) fail("a tainted window with no heard player took something");
    {
        std::vector<ProcRow> many = {{10, 0, "c:\\windows\\explorer.exe"}};
        std::vector<Player> players;
        for (uint32_t i = 0; i < 17; ++i) {
            many.push_back({1000 + i, 10, "c:\\apps\\p" + std::to_string(i) + ".exe"});
            players.push_back(H(1000 + i, i != 0));
        }
        auto c = choose_screen(many, players, self, parent);
        if (c.roots.size() != 16) fail("not at most 16 programs were taken");
        else if (std::find(c.roots.begin(), c.roots.end(), 1000) != c.roots.end()) fail("an idle program was taken before active ones");
        for (auto& p : players) p.active = true;
        auto d = choose_screen(many, players, self, parent);
        if (d.roots.size() != 16) fail("more than 16 programs were taken");
    }
    return why.empty();
}

} // namespace pulse
