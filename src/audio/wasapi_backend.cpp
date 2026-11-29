#ifdef _WIN32

#include "wasapi_backend.h"

#include <windows.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <propsys.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace studio::audio {

namespace {

template <typename T>
struct ComPtr {
  T* ptr = nullptr;
  ComPtr() = default;
  ~ComPtr() { reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ComPtr(ComPtr&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
  ComPtr& operator=(ComPtr&& o) noexcept {
    if (this != &o) {
      reset();
      ptr = o.ptr;
      o.ptr = nullptr;
    }
    return *this;
  }
  void reset(T* p = nullptr) {
    if (ptr) ptr->Release();
    ptr = p;
  }
  T** put() {
    reset();
    return &ptr;
  }
  T* operator->() const { return ptr; }
  explicit operator bool() const { return ptr != nullptr; }
};

std::string wide_to_utf8(const wchar_t* ws) {
  if (!ws || !*ws) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string out(static_cast<size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring utf8_to_wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string format_hresult(const char* prefix, HRESULT hr) {
  char buf[160];
  std::snprintf(buf, sizeof(buf), "%s (HRESULT 0x%08lX)", prefix, static_cast<unsigned long>(hr));
  return buf;
}

uint64_t qpc_now_ns() {
  static LARGE_INTEGER freq = []() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER cnt{};
  QueryPerformanceCounter(&cnt);
  if (freq.QuadPart <= 0) return 0;
  // Avoid 64-bit overflow via split integer arithmetic
  uint64_t q = static_cast<uint64_t>(cnt.QuadPart);
  uint64_t f = static_cast<uint64_t>(freq.QuadPart);
  uint64_t sec = q / f;
  uint64_t rem = q % f;
  return sec * 1000000000ULL + (rem * 1000000000ULL) / f;
}

uint64_t hns_qpc_to_ns(uint64_t qpc_100ns) {
  // WASAPI GetBuffer/GetPosition pu64QPCPosition is already in 100-nanosecond units.
  return qpc_100ns * 100ULL;
}

AudioFormat parse_waveformat(const WAVEFORMATEX* wf) {
  AudioFormat fmt;
  if (!wf) return fmt;
  fmt.sample_rate = wf->nSamplesPerSec;
  fmt.channels = wf->nChannels;
  fmt.bits_per_sample = wf->wBitsPerSample;
  fmt.valid_bits_per_sample = wf->wBitsPerSample;
  fmt.channel_mask = (wf->nChannels == 1) ? kSpeakerFrontLeft : kSpeakerStereoMask;

  if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
    fmt.format = SampleFormat::Float32;
  } else if (wf->wFormatTag == WAVE_FORMAT_PCM) {
    if (wf->wBitsPerSample == 16) fmt.format = SampleFormat::Pcm16;
    else if (wf->wBitsPerSample == 24) fmt.format = SampleFormat::Pcm24;
    else if (wf->wBitsPerSample == 32) fmt.format = SampleFormat::Pcm32;
  } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
             wf->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
    const auto* wfe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
    fmt.is_extensible = true;
    fmt.channel_mask = wfe->dwChannelMask;
    if (wfe->Samples.wValidBitsPerSample > 0) {
      fmt.valid_bits_per_sample = wfe->Samples.wValidBitsPerSample;
    }
    if (IsEqualGUID(wfe->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
      fmt.format = SampleFormat::Float32;
    } else if (IsEqualGUID(wfe->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
      if (wf->wBitsPerSample == 16) fmt.format = SampleFormat::Pcm16;
      else if (wf->wBitsPerSample == 24) fmt.format = SampleFormat::Pcm24;
      else if (wf->wBitsPerSample == 32) fmt.format = SampleFormat::Pcm32;
    }
  }
  return fmt;
}

std::string get_device_prop_string(IMMDevice* dev, const PROPERTYKEY& key) {
  ComPtr<IPropertyStore> store;
  if (FAILED(dev->OpenPropertyStore(STGM_READ, store.put())) || !store) return {};
  PROPVARIANT pv;
  PropVariantInit(&pv);
  std::string result;
  if (SUCCEEDED(store->GetValue(key, &pv))) {
    if (pv.vt == VT_LPWSTR && pv.pwszVal) {
      result = wide_to_utf8(pv.pwszVal);
    }
  }
  PropVariantClear(&pv);
  return result;
}

bool contains_ci(const std::string& hay, const char* needle) {
  std::string h = hay;
  std::string n = needle;
  for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return h.find(n) != std::string::npos;
}

bool is_bluetooth_device(IMMDevice* dev, const std::string& name) {
  std::string enum_name = get_device_prop_string(dev, PKEY_Device_EnumeratorName);
  std::string dev_desc = get_device_prop_string(dev, PKEY_Device_DeviceDesc);
  std::string iface_name = get_device_prop_string(dev, PKEY_DeviceInterface_FriendlyName);
  if (contains_ci(enum_name, "BTHENUM") || contains_ci(enum_name, "BTHHFENUM") ||
      contains_ci(enum_name, "BTHLE") || contains_ci(enum_name, "BTH")) {
    return true;
  }
  const std::string combined = name + " " + dev_desc + " " + iface_name;
  static const char* const kBtHints[] = {
      "bluetooth", "a2dp", "avrcp", "hands-free", "airpods", "galaxy buds",
      "pixel buds", "soundcore", "sony wh-", "sony wf-", "jbl ", "bose ",
      "beats", "marshall", "anker", "wireless stereo"
  };
  for (const char* hint : kBtHints) {
    if (contains_ci(combined, hint)) return true;
  }
  return false;
}

}  // namespace

struct WasapiBackend::Impl {
  explicit Impl(AudioEngine& eng) : engine(eng) {}

  AudioEngine& engine;
  std::atomic<bool> running{false};
  std::atomic<bool> reset_requested{false};
  std::atomic<bool> device_list_dirty{true};
  std::atomic<uint64_t> epoch{1};

  std::thread supervisor_thread;
  std::thread capture_thread;
  std::thread mic_thread;

  struct RenderWorker {
    std::string id;
    std::atomic<bool> stop{false};
    std::thread thread;
  };
  std::mutex workers_mu;
  std::map<std::string, std::unique_ptr<RenderWorker>> render_workers;

  class NotificationClient final : public IMMNotificationClient {
   public:
    explicit NotificationClient(Impl* owner) : owner_(owner) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
      ULONG r = InterlockedDecrement(&ref_);
      if (r == 0) delete this;
      return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
      if (!ppv) return E_POINTER;
      if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
        *ppv = static_cast<IMMNotificationClient*>(this);
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
      owner_->device_list_dirty.store(true);
      return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
      owner_->device_list_dirty.store(true);
      return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
      owner_->device_list_dirty.store(true);
      return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
      if (flow == eRender && role == eMultimedia) {
        owner_->device_list_dirty.store(true);
        owner_->epoch.fetch_add(1);
      }
      return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
      return S_OK;
    }

   private:
    Impl* owner_;
    LONG ref_ = 1;
  };

  void stop_all_render_workers() {
    std::map<std::string, std::unique_ptr<RenderWorker>> local;
    {
      std::lock_guard<std::mutex> lock(workers_mu);
      local.swap(render_workers);
    }
    for (auto& kv : local) kv.second->stop.store(true);
    for (auto& kv : local) {
      if (kv.second->thread.joinable()) kv.second->thread.join();
    }
  }

  void sync_render_workers() {
    auto configs = engine.get_endpoint_configs();
    EngineMode mode = engine.mode();
    std::string primary_id = engine.get_diagnostics().primary_device_id;

    std::lock_guard<std::mutex> lock(workers_mu);
    // Stop workers for disabled or removed endpoints (or primary in LoopbackMirror)
    for (auto it = render_workers.begin(); it != render_workers.end();) {
      bool keep = false;
      for (const auto& c : configs) {
        if (c.id == it->first && c.enabled) {
          if (mode == EngineMode::StudioTransport || c.id != primary_id) {
            keep = true;
          }
          break;
        }
      }
      if (!keep) {
        it->second->stop.store(true);
        if (it->second->thread.joinable()) it->second->thread.join();
        it = render_workers.erase(it);
      } else {
        ++it;
      }
    }

    // Start workers for newly enabled endpoints
    for (const auto& c : configs) {
      if (!c.enabled) continue;
      if (mode == EngineMode::LoopbackMirror && c.id == primary_id) continue;
      if (render_workers.find(c.id) != render_workers.end()) continue;

      auto w = std::make_unique<RenderWorker>();
      w->id = c.id;
      RenderWorker* raw = w.get();
      w->thread = std::thread([this, raw]() { run_render_worker(raw); });
      render_workers[c.id] = std::move(w);
    }
  }

  void run_render_worker(RenderWorker* worker) {
    HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const std::string id = worker->id;
    uint64_t seen_epoch = epoch.load();

    while (running.load() && !worker->stop.load()) {
      if (reset_requested.load() || seen_epoch != epoch.load()) {
        seen_epoch = epoch.load();
        Sleep(100);
      }

      ComPtr<IMMDeviceEnumerator> enumerator;
      HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(enumerator.put()));
      if (FAILED(hr) || !enumerator) {
        engine.update_endpoint_runtime(id, EndpointState::Error, {}, 0.0, 0, 0, 0, 0.0,
                                       format_hresult("CoCreateInstance(MMDeviceEnumerator)", hr));
        Sleep(500);
        continue;
      }

      ComPtr<IMMDevice> device;
      std::wstring wid = utf8_to_wide(id);
      hr = enumerator->GetDevice(wid.c_str(), device.put());
      if (FAILED(hr) || !device) {
        engine.update_endpoint_runtime(id, EndpointState::Disconnected, {}, 0.0, 0, 0, 0, 0.0,
                                       format_hresult("GetDevice", hr));
        Sleep(600);
        continue;
      }

      DWORD dev_state = 0;
      if (SUCCEEDED(device->GetState(&dev_state)) && dev_state != DEVICE_STATE_ACTIVE) {
        engine.update_endpoint_runtime(id, EndpointState::Disconnected, {}, 0.0, 0, 0, 0, 0.0,
                                       "Endpoint is not active (disconnected or unplugged)");
        Sleep(700);
        continue;
      }

      ComPtr<IAudioClient> client;
      hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.put()));
      if (FAILED(hr) || !client) {
        engine.update_endpoint_runtime(id, EndpointState::Error, {}, 0.0, 0, 0, 0, 0.0,
                                       format_hresult("Activate(IAudioClient)", hr));
        Sleep(500);
        continue;
      }

      WAVEFORMATEX* pMixFormat = nullptr;
      hr = client->GetMixFormat(&pMixFormat);
      if (FAILED(hr) || !pMixFormat) {
        engine.update_endpoint_runtime(id, EndpointState::Error, {}, 0.0, 0, 0, 0, 0.0,
                                       format_hresult("GetMixFormat", hr));
        Sleep(500);
        continue;
      }

      AudioFormat fmt = parse_waveformat(pMixFormat);
      if (!fmt.is_valid()) {
        CoTaskMemFree(pMixFormat);
        engine.update_endpoint_runtime(id, EndpointState::Error, fmt, 0.0, 0, 0, 0, 0.0,
                                       "Unsupported device mix format");
        Sleep(1000);
        continue;
      }

      // Shared-mode event-driven initialization MUST pass 0 buffer duration and 0 periodicity.
      bool event_driven = true;
      hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                              0, 0, pMixFormat, nullptr);
      if (FAILED(hr)) {
        // Fallback to timer-driven shared mode if driver rejects event callback
        event_driven = false;
        client.reset();
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client.put()));
        if (SUCCEEDED(hr)) {
          hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, pMixFormat, nullptr);
        }
      }
      CoTaskMemFree(pMixFormat);

      if (FAILED(hr)) {
        engine.update_endpoint_runtime(id, EndpointState::Recovering, fmt, 0.0, 0, 0, 0, 0.0,
                                       format_hresult("IAudioClient::Initialize", hr));
        Sleep(600);
        continue;
      }

      HANDLE hEvent = nullptr;
      if (event_driven) {
        hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!hEvent || FAILED(client->SetEventHandle(hEvent))) {
          if (hEvent) CloseHandle(hEvent);
          hEvent = nullptr;
          event_driven = false;
        }
      }

      UINT32 buf_frames = 0;
      client->GetBufferSize(&buf_frames);
      REFERENCE_TIME latency_hns = 0;
      client->GetStreamLatency(&latency_hns);
      double endpoint_latency_ms = static_cast<double>(latency_hns) / 10000.0;

      ComPtr<IAudioRenderClient> render_client;
      hr = client->GetService(__uuidof(IAudioRenderClient),
                              reinterpret_cast<void**>(render_client.put()));
      if (FAILED(hr) || !render_client) {
        if (hEvent) CloseHandle(hEvent);
        engine.update_endpoint_runtime(id, EndpointState::Error, fmt, endpoint_latency_ms, 0, 0, 0, 0.0,
                                       format_hresult("GetService(IAudioRenderClient)", hr));
        Sleep(500);
        continue;
      }

      ComPtr<IAudioClock> audio_clock;
      UINT64 clock_freq = 0;
      if (SUCCEEDED(client->GetService(__uuidof(IAudioClock),
                                       reinterpret_cast<void**>(audio_clock.put()))) &&
          audio_clock) {
        audio_clock->GetFrequency(&clock_freq);
      }

      // Pre-fill silence so stream starts cleanly without initial glitch
      BYTE* prefill = nullptr;
      UINT32 pre_frames = std::min<UINT32>(buf_frames, fmt.sample_rate / 100);
      if (pre_frames > 0 && SUCCEEDED(render_client->GetBuffer(pre_frames, &prefill))) {
        render_client->ReleaseBuffer(pre_frames, AUDCLNT_BUFFERFLAGS_SILENT);
      }

      hr = client->Start();
      if (FAILED(hr)) {
        if (hEvent) CloseHandle(hEvent);
        engine.update_endpoint_runtime(id, EndpointState::Recovering, fmt, endpoint_latency_ms, 0, 0, 0, 0.0,
                                       format_hresult("IAudioClient::Start", hr));
        Sleep(500);
        continue;
      }

      engine.update_endpoint_runtime(id, EndpointState::Active, fmt, endpoint_latency_ms,
                                     0, clock_freq, qpc_now_ns(), 0.0, "");

      uint64_t last_qpc = qpc_now_ns();
      while (running.load() && !worker->stop.load() && !reset_requested.load() &&
             seen_epoch == epoch.load()) {
        if (event_driven && hEvent) {
          DWORD wait_rc = WaitForSingleObject(hEvent, 40);
          if (wait_rc == WAIT_FAILED) break;
        } else {
          Sleep(5);
        }

        UINT32 padding = 0;
        hr = client->GetCurrentPadding(&padding);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hr)) {
          engine.record_endpoint_recovery(id);
          engine.update_endpoint_runtime(id, EndpointState::Recovering, fmt, endpoint_latency_ms,
                                         0, clock_freq, qpc_now_ns(), 0.0,
                                         format_hresult("GetCurrentPadding", hr));
          break;
        }

        UINT64 clock_pos = 0, clock_qpc_hns = 0;
        uint64_t sample_qpc_ns = qpc_now_ns();
        if (audio_clock && clock_freq > 0) {
          if (SUCCEEDED(audio_clock->GetPosition(&clock_pos, &clock_qpc_hns))) {
            sample_qpc_ns = hns_qpc_to_ns(clock_qpc_hns);
          }
        }
        double pad_ms = (static_cast<double>(padding) * 1000.0) / std::max(1u, fmt.sample_rate);
        engine.update_endpoint_runtime(id, EndpointState::Active, fmt, endpoint_latency_ms,
                                       clock_pos, clock_freq, sample_qpc_ns, pad_ms);

        UINT32 avail = (buf_frames > padding) ? (buf_frames - padding) : 0;
        if (avail == 0) continue;

        uint64_t now = qpc_now_ns();
        double dt_s = static_cast<double>(now - last_qpc) * 1e-9;
        last_qpc = now;

        BYTE* pOut = nullptr;
        hr = render_client->GetBuffer(avail, &pOut);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hr)) {
          engine.record_endpoint_recovery(id);
          break;
        }
        bool is_silent = true;
        engine.pull_endpoint_audio(id, avail, dt_s, pOut, fmt, &is_silent);
        render_client->ReleaseBuffer(avail, is_silent ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
      }

      client->Stop();
      if (hEvent) CloseHandle(hEvent);
    }

    if (SUCCEEDED(co_hr)) CoUninitialize();
  }

  void run_capture_loop() {
    HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1);

    while (running.load()) {
      reset_requested.store(false);
      uint64_t seen_epoch = epoch.load();
      EngineMode mode = engine.mode();

      if (mode == EngineMode::StudioTransport) {
        // Master authoritative transport clock (~10 ms ticks)
        uint64_t last_qpc = qpc_now_ns();
        while (running.load() && engine.mode() == EngineMode::StudioTransport && !reset_requested.load()) {
          Sleep(10);
          uint64_t now = qpc_now_ns();
          double dt = std::clamp(static_cast<double>(now - last_qpc) * 1e-9, 0.001, 0.05);
          last_qpc = now;
          uint32_t sr = engine.engine_sample_rate();
          size_t frames = std::max<size_t>(64, static_cast<size_t>(std::llround(dt * sr)));
          engine.step_studio_transport(frames, now);
        }
        continue;
      }

      // LoopbackMirror mode
      ComPtr<IMMDeviceEnumerator> enumerator;
      HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator),
                                    reinterpret_cast<void**>(enumerator.put()));
      if (FAILED(hr) || !enumerator) {
        engine.record_engine_error(format_hresult("MMDeviceEnumerator", hr));
        Sleep(500);
        continue;
      }

      ComPtr<IMMDevice> primary_dev;
      std::string sel_id = engine.selected_primary_device();
      if (!sel_id.empty()) {
        std::wstring wid = utf8_to_wide(sel_id);
        enumerator->GetDevice(wid.c_str(), primary_dev.put());
        if (primary_dev) {
          DWORD st = 0;
          if (FAILED(primary_dev->GetState(&st)) || st != DEVICE_STATE_ACTIVE) {
            primary_dev.reset();
          }
        }
      }
      if (!primary_dev) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, primary_dev.put());
      }
      if (!primary_dev) {
        engine.record_engine_error("No active Windows default render endpoint found");
        Sleep(600);
        continue;
      }

      LPWSTR raw_id = nullptr;
      std::string active_id;
      if (SUCCEEDED(primary_dev->GetId(&raw_id)) && raw_id) {
        active_id = wide_to_utf8(raw_id);
        CoTaskMemFree(raw_id);
      }
      std::string active_name = get_device_prop_string(primary_dev.ptr, PKEY_Device_FriendlyName);

      ComPtr<IAudioClient> cap_client;
      hr = primary_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(cap_client.put()));
      if (FAILED(hr) || !cap_client) {
        engine.record_engine_error(format_hresult("Primary Activate(IAudioClient)", hr));
        Sleep(500);
        continue;
      }

      WAVEFORMATEX* pMix = nullptr;
      hr = cap_client->GetMixFormat(&pMix);
      if (FAILED(hr) || !pMix) {
        engine.record_engine_error(format_hresult("Primary GetMixFormat", hr));
        Sleep(500);
        continue;
      }
      AudioFormat fmt = parse_waveformat(pMix);

      bool use_event = true;
      hr = cap_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                  0, 0, pMix, nullptr);
      if (FAILED(hr)) {
        use_event = false;
        cap_client.reset();
        hr = primary_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                   reinterpret_cast<void**>(cap_client.put()));
        if (SUCCEEDED(hr)) {
          hr = cap_client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                      200000, 0, pMix, nullptr);
        }
      }
      CoTaskMemFree(pMix);

      if (FAILED(hr)) {
        engine.record_engine_error(format_hresult("Loopback Initialize", hr));
        Sleep(500);
        continue;
      }

      HANDLE hCapEvent = nullptr;
      if (use_event) {
        hCapEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!hCapEvent || FAILED(cap_client->SetEventHandle(hCapEvent))) {
          if (hCapEvent) CloseHandle(hCapEvent);
          hCapEvent = nullptr;
          use_event = false;
        }
      }

      REFERENCE_TIME lat_hns = 0;
      cap_client->GetStreamLatency(&lat_hns);
      engine.update_primary_capture_info(active_id, active_name, fmt,
                                         static_cast<double>(lat_hns) / 10000.0);

      ComPtr<IAudioCaptureClient> capture_client;
      hr = cap_client->GetService(__uuidof(IAudioCaptureClient),
                                  reinterpret_cast<void**>(capture_client.put()));
      if (FAILED(hr) || !capture_client) {
        if (hCapEvent) CloseHandle(hCapEvent);
        engine.record_engine_error(format_hresult("GetService(IAudioCaptureClient)", hr));
        Sleep(500);
        continue;
      }

      ComPtr<IAudioClock> cap_clock;
      UINT64 cap_freq = 0;
      if (SUCCEEDED(cap_client->GetService(__uuidof(IAudioClock),
                                           reinterpret_cast<void**>(cap_clock.put()))) &&
          cap_clock) {
        cap_clock->GetFrequency(&cap_freq);
      }

      hr = cap_client->Start();
      if (FAILED(hr)) {
        if (hCapEvent) CloseHandle(hCapEvent);
        engine.record_engine_error(format_hresult("Loopback Start", hr));
        Sleep(500);
        continue;
      }

      while (running.load() && engine.mode() == EngineMode::LoopbackMirror &&
             !reset_requested.load() && seen_epoch == epoch.load() &&
             sel_id == engine.selected_primary_device()) {
        if (use_event && hCapEvent) {
          WaitForSingleObject(hCapEvent, 15);
        } else {
          Sleep(2);
        }

        if (cap_clock && cap_freq > 0) {
          UINT64 pos = 0, qpc_hns = 0;
          if (SUCCEEDED(cap_clock->GetPosition(&pos, &qpc_hns))) {
            engine.push_primary_clock_sample(pos, cap_freq, hns_qpc_to_ns(qpc_hns));
          }
        }

        UINT32 packet_len = 0;
        while (SUCCEEDED(capture_client->GetNextPacketSize(&packet_len)) && packet_len > 0) {
          BYTE* pData = nullptr;
          UINT32 num_frames = 0;
          DWORD flags = 0;
          UINT64 dev_pos = 0, qpc_hns = 0;
          hr = capture_client->GetBuffer(&pData, &num_frames, &flags, &dev_pos, &qpc_hns);
          if (hr == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hr)) {
            packet_len = 0;
            seen_epoch = 0;  // trigger clean primary re-bind
            break;
          }
          bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
          engine.push_loopback_audio(pData, num_frames, fmt, silent, hns_qpc_to_ns(qpc_hns));
          capture_client->ReleaseBuffer(num_frames);
        }
      }

      cap_client->Stop();
      if (hCapEvent) CloseHandle(hCapEvent);
    }

    timeEndPeriod(1);
    if (SUCCEEDED(co_hr)) CoUninitialize();
  }

  void run_mic_loop() {
    HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<float> stereo_tmp;
    std::vector<float> mono_tmp;
    std::vector<float> resamp_tmp;
    stereo_tmp.reserve(4096 * 2);
    mono_tmp.reserve(4096);
    resamp_tmp.reserve(4096);

    while (running.load()) {
      if (!engine.is_mic_enabled() && !engine.is_calibrating()) {
        Sleep(40);
        continue;
      }

      ComPtr<IMMDeviceEnumerator> enumerator;
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(enumerator.put()))) ||
          !enumerator) {
        Sleep(500);
        continue;
      }

      std::string target_mic_id = engine.is_calibrating() ? engine.active_calibration_mic_id() : "";
      ComPtr<IMMDevice> mic_dev;
      if (!target_mic_id.empty()) {
        std::wstring wmic = utf8_to_wide(target_mic_id);
        enumerator->GetDevice(wmic.c_str(), mic_dev.put());
      }
      if (!mic_dev) {
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, mic_dev.put())) ||
            !mic_dev) {
          enumerator->GetDefaultAudioEndpoint(eCapture, eMultimedia, mic_dev.put());
        }
      }
      if (!mic_dev) {
        Sleep(400);
        continue;
      }

      ComPtr<IAudioClient> mic_client;
      if (FAILED(mic_dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                   reinterpret_cast<void**>(mic_client.put()))) ||
          !mic_client) {
        Sleep(400);
        continue;
      }

      WAVEFORMATEX* pMix = nullptr;
      if (FAILED(mic_client->GetMixFormat(&pMix)) || !pMix) {
        Sleep(400);
        continue;
      }
      AudioFormat fmt = parse_waveformat(pMix);
      HRESULT hr = mic_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, pMix, nullptr);
      CoTaskMemFree(pMix);
      if (FAILED(hr)) {
        Sleep(400);
        continue;
      }

      ComPtr<IAudioCaptureClient> cap_client;
      if (FAILED(mic_client->GetService(__uuidof(IAudioCaptureClient),
                                        reinterpret_cast<void**>(cap_client.put()))) ||
          !cap_client) {
        Sleep(400);
        continue;
      }

      if (FAILED(mic_client->Start())) {
        Sleep(400);
        continue;
      }

      while (running.load() && (engine.is_mic_enabled() || engine.is_calibrating()) &&
             !reset_requested.load() &&
             (!engine.is_calibrating() || engine.active_calibration_mic_id() == target_mic_id)) {
        Sleep(5);
        UINT32 pkt = 0;
        while (SUCCEEDED(cap_client->GetNextPacketSize(&pkt)) && pkt > 0) {
          BYTE* pData = nullptr;
          UINT32 num_frames = 0;
          DWORD flags = 0;
          if (FAILED(cap_client->GetBuffer(&pData, &num_frames, &flags, nullptr, nullptr))) break;
          bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
          if (!silent && pData && num_frames > 0) {
            stereo_tmp.resize(num_frames * 2);
            mono_tmp.resize(num_frames);
            if (convert_to_stereo_float(pData, num_frames, fmt, stereo_tmp.data())) {
              for (UINT32 i = 0; i < num_frames; ++i) {
                mono_tmp[i] = 0.5f * (stereo_tmp[i * 2] + stereo_tmp[i * 2 + 1]);
              }
              uint32_t target_sr = engine.engine_sample_rate();
              if (fmt.sample_rate > 0 && target_sr > 0 && fmt.sample_rate != target_sr) {
                double ratio = static_cast<double>(fmt.sample_rate) / static_cast<double>(target_sr);
                size_t out_n = std::max<size_t>(1, static_cast<size_t>(std::llround(num_frames / ratio)));
                resamp_tmp.resize(out_n);
                for (size_t j = 0; j < out_n; ++j) {
                  double src_pos = std::min<double>(static_cast<double>(num_frames - 1), j * ratio);
                  size_t idx0 = static_cast<size_t>(src_pos);
                  size_t idx1 = std::min<size_t>(num_frames - 1, idx0 + 1);
                  float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
                  resamp_tmp[j] = mono_tmp[idx0] * (1.0f - frac) + mono_tmp[idx1] * frac;
                }
                engine.push_mic_audio(resamp_tmp.data(), out_n);
              } else {
                engine.push_mic_audio(mono_tmp.data(), num_frames);
              }
            }
          }
          cap_client->ReleaseBuffer(num_frames);
        }
      }
      mic_client->Stop();
    }
    if (SUCCEEDED(co_hr)) CoUninitialize();
  }

  void sync_discovered_devices(const std::vector<DeviceDescriptor>& devs) {
    auto existing = engine.get_endpoint_configs();
    std::string primary_id = engine.selected_primary_device();

    bool primary_active = false;
    std::string default_active_id;
    for (const auto& d : devs) {
      if (d.is_capture || !d.is_active) continue;
      if (d.is_default_render) default_active_id = d.id;
      if (!primary_id.empty() && d.id == primary_id) primary_active = true;
    }
    if (!primary_active && !default_active_id.empty()) {
      primary_id = default_active_id;
      engine.set_primary_device(primary_id);
    }

    // Update or register all discovered active render devices + paired Bluetooth devices
    for (const auto& d : devs) {
      if (d.is_capture) continue;
      OutputEndpointConfig cfg;
      bool found = false;
      for (const auto& ex : existing) {
        if (ex.id == d.id) {
          cfg = ex;
          found = true;
          break;
        }
      }
      if (!found) {
        cfg.id = d.id;
        cfg.dsp.bypass = true;  // Always natural flat bypass by default!
        cfg.dsp.clarity = ClarityPreset::Off;
        cfg.enabled = d.is_active && (d.id == primary_id);
        // Sensible initial A2DP latency estimate for newly discovered stereo Bluetooth speakers
        cfg.bluetooth_latency_ms = (d.is_bluetooth && !d.is_hands_free) ? 140.0 : 0.0;
      }
      cfg.name = d.name;
      cfg.is_primary = (d.id == primary_id);
      cfg.is_bluetooth = d.is_bluetooth;
      cfg.is_hands_free = d.is_hands_free;
      cfg.is_connected = d.is_active;
      engine.upsert_endpoint_config(cfg);

      if (!d.is_active) {
        engine.update_endpoint_runtime(d.id, EndpointState::Disconnected, d.native_format,
                                       0.0, 0, 0, 0, 0.0,
                                       d.is_bluetooth ? "Bluetooth device paired/offline" : "Device unplugged");
      } else if (d.native_format.is_valid() && !found) {
        engine.update_endpoint_runtime(d.id,
                                       cfg.enabled ? EndpointState::Initializing : EndpointState::Standby,
                                       d.native_format, 0.0, 0, 0, 0, 0.0, "");
      }
    }

    // Mark any previously known endpoints no longer returned as Disconnected
    for (const auto& ex : existing) {
      bool seen = false;
      for (const auto& d : devs) {
        if (d.id == ex.id) { seen = true; break; }
      }
      if (!seen) {
        OutputEndpointConfig cfg = ex;
        cfg.is_connected = false;
        engine.upsert_endpoint_config(cfg);
        engine.update_endpoint_runtime(ex.id, EndpointState::Disconnected, {},
                                       0.0, 0, 0, 0, 0.0, "Device disconnected");
      }
    }
  }

  void run_supervisor() {
    HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    NotificationClient* notifier = nullptr;

    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(enumerator.put()))) &&
        enumerator) {
      notifier = new NotificationClient(this);
      enumerator->RegisterEndpointNotificationCallback(notifier);
    }

    auto last_poll = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    while (running.load()) {
      auto now = std::chrono::steady_clock::now();
      bool periodic = (now - last_poll) >= std::chrono::seconds(5);
      if (device_list_dirty.exchange(false) || periodic) {
        last_poll = now;
        auto devs = enumerate_devices_internal();
        sync_discovered_devices(devs);
      }
      sync_render_workers();
      Sleep(250);
    }

    if (enumerator && notifier) {
      enumerator->UnregisterEndpointNotificationCallback(notifier);
    }
    if (notifier) notifier->Release();
    if (SUCCEEDED(co_hr)) CoUninitialize();
  }

  std::vector<DeviceDescriptor> enumerate_devices_internal() {
    std::vector<DeviceDescriptor> out;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(enumerator.put()))) &&
        enumerator) {
      std::string def_render_id;
      {
        ComPtr<IMMDevice> def_r;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, def_r.put())) && def_r) {
          LPWSTR wid = nullptr;
          if (SUCCEEDED(def_r->GetId(&wid)) && wid) {
            def_render_id = wide_to_utf8(wid);
            CoTaskMemFree(wid);
          }
        }
      }

      ComPtr<IMMDeviceCollection> coll;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED,
                                                   coll.put())) &&
          coll) {
        UINT count = 0;
        coll->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
          ComPtr<IMMDevice> dev;
          if (FAILED(coll->Item(i, dev.put())) || !dev) continue;
          DWORD st = 0;
          if (FAILED(dev->GetState(&st))) continue;
          bool active = (st == DEVICE_STATE_ACTIVE);

          LPWSTR wid = nullptr;
          std::string id;
          if (SUCCEEDED(dev->GetId(&wid)) && wid) {
            id = wide_to_utf8(wid);
            CoTaskMemFree(wid);
          }
          std::string name = get_device_prop_string(dev.ptr, PKEY_Device_FriendlyName);
          if (name.empty()) name = "Audio Output Device";
          bool is_bt = is_bluetooth_device(dev.ptr, name);
          bool is_hf = contains_ci(name, "Hands-Free");

          // Only list unplugged devices if they are Bluetooth (so disconnected paired BT speakers show clearly)
          if (!active && !is_bt) continue;

          DeviceDescriptor dd;
          dd.id = id;
          dd.name = name;
          dd.is_default_render = active && (!def_render_id.empty() && id == def_render_id);
          dd.is_bluetooth = is_bt;
          dd.is_hands_free = is_hf;
          dd.is_active = active;
          dd.state_label = active ? "active" : "unplugged";
          dd.connection_type = is_bt ? (is_hf ? "Bluetooth Hands-Free" : "Bluetooth A2DP") : "Wired / System";

          if (active) {
            ComPtr<IAudioClient> ac;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(ac.put()))) &&
                ac) {
              WAVEFORMATEX* pMix = nullptr;
              if (SUCCEEDED(ac->GetMixFormat(&pMix)) && pMix) {
                dd.native_format = parse_waveformat(pMix);
                CoTaskMemFree(pMix);
              }
            }
          }
          out.push_back(std::move(dd));
        }
      }

      std::string def_cap_id;
      {
        ComPtr<IMMDevice> def_c;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, def_c.put())) && def_c) {
          LPWSTR wid = nullptr;
          if (SUCCEEDED(def_c->GetId(&wid)) && wid) {
            def_cap_id = wide_to_utf8(wid);
            CoTaskMemFree(wid);
          }
        }
      }

      ComPtr<IMMDeviceCollection> cap_coll;
      if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, cap_coll.put())) &&
          cap_coll) {
        UINT count = 0;
        cap_coll->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
          ComPtr<IMMDevice> dev;
          if (FAILED(cap_coll->Item(i, dev.put())) || !dev) continue;
          LPWSTR wid = nullptr;
          std::string id;
          if (SUCCEEDED(dev->GetId(&wid)) && wid) {
            id = wide_to_utf8(wid);
            CoTaskMemFree(wid);
          }
          std::string name = get_device_prop_string(dev.ptr, PKEY_Device_FriendlyName);
          if (name.empty()) name = "Microphone Input";

          DeviceDescriptor dd;
          dd.id = id;
          dd.name = name;
          dd.is_capture = true;
          dd.is_default_capture = (!def_cap_id.empty() && id == def_cap_id);
          dd.is_bluetooth = is_bluetooth_device(dev.ptr, name);
          dd.is_hands_free = contains_ci(name, "Hands-Free");
          dd.is_active = true;
          dd.state_label = "active";
          dd.connection_type = dd.is_bluetooth ? "Bluetooth Mic" : "Microphone / Line-In";

          ComPtr<IAudioClient> ac;
          if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(ac.put()))) &&
              ac) {
            WAVEFORMATEX* pMix = nullptr;
            if (SUCCEEDED(ac->GetMixFormat(&pMix)) && pMix) {
              dd.native_format = parse_waveformat(pMix);
              CoTaskMemFree(pMix);
            }
          }
          out.push_back(std::move(dd));
        }
      }
    }
    return out;
  }
};

WasapiBackend::WasapiBackend(AudioEngine& engine) : impl_(new Impl(engine)) {}

WasapiBackend::~WasapiBackend() {
  stop();
  delete impl_;
}

bool WasapiBackend::start() {
  if (impl_->running.exchange(true)) return true;
  impl_->supervisor_thread = std::thread([this]() { impl_->run_supervisor(); });
  impl_->capture_thread = std::thread([this]() { impl_->run_capture_loop(); });
  impl_->mic_thread = std::thread([this]() { impl_->run_mic_loop(); });
  return true;
}

void WasapiBackend::stop() {
  if (!impl_->running.exchange(false)) return;
  impl_->stop_all_render_workers();
  if (impl_->capture_thread.joinable()) impl_->capture_thread.join();
  if (impl_->mic_thread.joinable()) impl_->mic_thread.join();
  if (impl_->supervisor_thread.joinable()) impl_->supervisor_thread.join();
}

void WasapiBackend::notify_power_resume() {
  impl_->reset_requested.store(true);
  impl_->epoch.fetch_add(1);
  impl_->device_list_dirty.store(true);
}

void WasapiBackend::refresh_devices_async() {
  impl_->device_list_dirty.store(true);
}

std::vector<DeviceDescriptor> WasapiBackend::enumerate_devices() {
  HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  auto out = impl_->enumerate_devices_internal();
  if (SUCCEEDED(co_hr)) CoUninitialize();
  return out;
}

}  // namespace studio::audio

#endif  // _WIN32
