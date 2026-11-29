#include "bluetooth_discovery.h"
#include "../core/core.h"

#include <algorithm>
#include <cctype>
#include <set>

#ifdef _WIN32
#include <windows.h>
#include <bluetoothapis.h>
#endif

namespace studio::audio {

namespace {

std::string to_lower_ascii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool icontains(const std::string& hay, const char* needle) {
  return to_lower_ascii(hay).find(to_lower_ascii(needle)) != std::string::npos;
}

bool is_os_bluetooth_enumerator(const std::string& enum_name) {
  std::string e = to_lower_ascii(enum_name);
  return e == "bthenum" || e == "bthhfenum" || e == "bthle" || e == "bth" ||
         e.rfind("bthenum", 0) == 0 || e.rfind("bthhfenum", 0) == 0 ||
         e.rfind("bthle", 0) == 0 || e.rfind("bth\\", 0) == 0;
}

bool has_hfp_os_marker(const BluetoothEndpointHint& h) {
  std::string e = to_lower_ascii(h.enumerator_name);
  if (e == "bthhfenum" || e.rfind("bthhfenum", 0) == 0) return true;
  // Standard Bluetooth HFP / HSP / Hands-Free PnP UUIDs or OS-assigned Windows service descriptors
  if (icontains(h.hardware_ids, "0000111e") || icontains(h.hardware_ids, "00001108") ||
      icontains(h.hardware_ids, "bthhfenum") || icontains(h.hardware_ids, "hfp")) {
    return true;
  }
  // Windows EndpointFormFactor: Headset = 5, Handset = 6
  if (h.form_factor == 5 && is_os_bluetooth_enumerator(h.enumerator_name) && h.is_capture) {
    return true;
  }
  return false;
}

bool has_a2dp_os_marker(const BluetoothEndpointHint& h) {
  // Standard Bluetooth A2DP Sink / Source / AVRCP UUIDs or BthA2dp PnP markers
  if (icontains(h.hardware_ids, "0000110b") || icontains(h.hardware_ids, "0000110a") ||
      icontains(h.hardware_ids, "btha2dp") || icontains(h.hardware_ids, "a2dp")) {
    return true;
  }
  // Windows BTHENUM non-HFP stereo render endpoints with Speakers(1) or Headphones(3) form factor
  std::string e = to_lower_ascii(h.enumerator_name);
  if (!h.is_capture && (e == "bthenum" || e == "bthle") &&
      (h.form_factor == 1 || h.form_factor == 3)) {
    return true;
  }
  return false;
}

BluetoothLinkState compute_link_state(const BluetoothPeripheral& p) {
  if (!p.known_connected && !p.known_paired && !p.known_present) {
    return BluetoothLinkState::Unknown;
  }
  if (p.known_connected && p.is_connected) return BluetoothLinkState::Connected;
  if (p.known_paired && p.is_paired) return BluetoothLinkState::PairedDisconnected;
  if (p.known_present && p.is_present) return BluetoothLinkState::PresentUnpaired;
  return BluetoothLinkState::NotPresent;
}

bool category_is_audio_render(const std::string& cat) {
  return icontains(cat, "audio.speaker") || icontains(cat, "audio.headphone") ||
         icontains(cat, "multimedia.audio");
}

bool category_is_audio_duplex(const std::string& cat) {
  return icontains(cat, "audio.headset") || icontains(cat, "communications.headset");
}

bool category_is_audio_capture(const std::string& cat) {
  return icontains(cat, "audio.microphone");
}

bool category_is_explicit_non_audio(const std::string& cat) {
  if (cat.empty()) return false;
  if (icontains(cat, "audio") || icontains(cat, "multimedia")) return false;
  return icontains(cat, "input.") || icontains(cat, "mouse") || icontains(cat, "keyboard") ||
         icontains(cat, "hid") || icontains(cat, "gaming") || icontains(cat, "phone") ||
         icontains(cat, "display") || icontains(cat, "imaging") || icontains(cat, "computer") ||
         icontains(cat, "network") || icontains(cat, "printer") || icontains(cat, "peripheral") ||
         icontains(cat, "storage") || icontains(cat, "wearable");
}

}  // namespace

std::string normalize_guid_braced(const std::string& raw) {
  std::string hex;
  hex.reserve(32);
  for (char c : raw) {
    if (std::isxdigit(static_cast<unsigned char>(c))) {
      hex.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  if (hex.size() != 32) return to_lower_ascii(ytl::trim(raw));
  return "{" + hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" +
         hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20, 12) + "}";
}

std::string adapter_state_name(BluetoothAdapterState s) {
  switch (s) {
    case BluetoothAdapterState::NoAdapter: return "no_adapter";
    case BluetoothAdapterState::Disabled: return "disabled";
    case BluetoothAdapterState::Enabled: return "enabled";
    case BluetoothAdapterState::Unknown:
    default: return "unknown";
  }
}

std::string bt_profile_name(BluetoothProfile p) {
  switch (p) {
    case BluetoothProfile::A2dpStereo: return "a2dp_stereo";
    case BluetoothProfile::HandsFree: return "hands_free";
    case BluetoothProfile::UnifiedA2dpHfp: return "unified_a2dp_hfp";
    case BluetoothProfile::NonAudioPeripheral: return "non_audio_peripheral";
    case BluetoothProfile::Unknown:
    default: return "unknown";
  }
}

std::string bt_profile_label(BluetoothProfile p) {
  switch (p) {
    case BluetoothProfile::A2dpStereo: return "Bluetooth Stereo (A2DP)";
    case BluetoothProfile::HandsFree: return "Bluetooth Hands-Free (HFP)";
    case BluetoothProfile::UnifiedA2dpHfp: return "Bluetooth Audio (Win11 Unified A2DP/HFP)";
    case BluetoothProfile::NonAudioPeripheral: return "Non-Audio Bluetooth Peripheral";
    case BluetoothProfile::Unknown:
    default: return "Bluetooth Audio — Profile Unknown";
  }
}

std::string bt_link_state_name(BluetoothLinkState s) {
  switch (s) {
    case BluetoothLinkState::Connected: return "connected";
    case BluetoothLinkState::PairedDisconnected: return "paired_disconnected";
    case BluetoothLinkState::PresentUnpaired: return "present_unpaired";
    case BluetoothLinkState::NotPresent: return "not_present";
    case BluetoothLinkState::Unknown:
    default: return "unknown";
  }
}

std::string bt_device_kind_name(BluetoothDeviceKind k) {
  switch (k) {
    case BluetoothDeviceKind::AudioOutput: return "audio_output";
    case BluetoothDeviceKind::AudioCapture: return "audio_capture";
    case BluetoothDeviceKind::AudioDuplex: return "audio_duplex";
    case BluetoothDeviceKind::NonAudioPeripheral: return "other_peripheral";
    case BluetoothDeviceKind::Unknown:
    default: return "unknown";
  }
}

BluetoothDiscoveryManager::~BluetoothDiscoveryManager() {
  stop();
}

void BluetoothDiscoveryManager::set_on_change(std::function<void()> cb) {
  std::lock_guard<std::mutex> lock(mu_);
  on_change_ = std::move(cb);
}

void BluetoothDiscoveryManager::set_adapter_status(BluetoothAdapterState state,
                                                   const std::string& detail) {
  std::lock_guard<std::mutex> lock(mu_);
  adapter_state_ = state;
  adapter_detail_ = detail;
}

void BluetoothDiscoveryManager::probe_windows_radios() {
#ifdef _WIN32
  BLUETOOTH_FIND_RADIO_PARAMS params{sizeof(params)};
  HANDLE hRadio = nullptr;
  HBLUETOOTH_RADIO_FIND hFind = BluetoothFindFirstRadio(&params, &hRadio);
  if (!hFind) {
    DWORD err = GetLastError();
    if (err == ERROR_NO_MORE_ITEMS) {
      set_adapter_status(BluetoothAdapterState::NoAdapter,
                         "No Windows Bluetooth radio adapter detected");
    } else {
      set_adapter_status(BluetoothAdapterState::Disabled,
                         "Bluetooth radio unavailable or disabled (Win32 error " +
                             std::to_string(err) + ")");
    }
    return;
  }

  bool any_enabled = false;
  bool any_radio = false;
  do {
    any_radio = true;
    if (hRadio) {
      BLUETOOTH_RADIO_INFO rinfo{};
      rinfo.dwSize = sizeof(rinfo);
      bool info_ok = (BluetoothGetRadioInfo(hRadio, &rinfo) == ERROR_SUCCESS);
      bool connectable = (BluetoothIsConnectable(hRadio) == TRUE);
      if (info_ok && connectable) {
        any_enabled = true;
      } else if (info_ok) {
        // Radio exists; check if discoverable or connectable
        if (BluetoothIsDiscoverable(hRadio) == TRUE) any_enabled = true;
      }
      CloseHandle(hRadio);
      hRadio = nullptr;
    }
  } while (BluetoothFindNextRadio(hFind, &hRadio));
  BluetoothFindRadioClose(hFind);

  if (!any_radio) {
    set_adapter_status(BluetoothAdapterState::NoAdapter, "No Windows Bluetooth radio found");
  } else if (any_enabled) {
    set_adapter_status(BluetoothAdapterState::Enabled, "Windows Bluetooth radio enabled");
  } else {
    set_adapter_status(BluetoothAdapterState::Disabled,
                       "Bluetooth radio present but turned off or non-connectable");
  }
#else
  set_adapter_status(BluetoothAdapterState::Unknown,
                     "Bluetooth hardware radio probe requires Windows");
#endif
}

bool BluetoothDiscoveryManager::process_aep_event_json(const std::string& json_line) {
  if (json_line.empty()) return false;
  ytl::JValue root;
  if (!ytl::json_parse(json_line, root) || !root.is_object()) return false;
  const std::string ev = root.get_str("event", "");
  if (ev.empty()) return false;

  std::function<void()> cb;
  bool changed = false;

  {
    std::lock_guard<std::mutex> lock(mu_);
    cb = on_change_;
    if (ev == "enumeration_completed") {
      initial_enum_complete_ = true;
      changed = true;
    } else if (ev == "removed") {
      std::string aep_id = root.get_str("aep_id", "");
      if (!aep_id.empty()) {
        changed = (peripherals_.erase(aep_id) > 0);
      }
    } else if (ev == "added" || ev == "updated") {
      std::string aep_id = root.get_str("aep_id", "");
      if (aep_id.empty()) return false;
      BluetoothPeripheral& p = peripherals_[aep_id];
      p.aep_id = aep_id;
      const std::string nm = root.get_str("name", "");
      if (!nm.empty()) p.name = nm;
      const std::string cid = root.get_str("container_id", "");
      if (!cid.empty()) {
        p.container_id = normalize_guid_braced(cid);
      }
      const std::string addr = root.get_str("address", "");
      if (!addr.empty()) p.address = addr;
      const std::string cat = root.get_str("category", "");
      if (!cat.empty()) p.category = cat;

      if (const ytl::JValue* conn = root.find("is_connected")) {
        if (conn->type == ytl::JType::Bool) {
          p.known_connected = true;
          p.is_connected = conn->b;
        }
      }
      if (const ytl::JValue* paired = root.find("is_paired")) {
        if (paired->type == ytl::JType::Bool) {
          p.known_paired = true;
          p.is_paired = paired->b;
        }
      }
      if (const ytl::JValue* pres = root.find("is_present")) {
        if (pres->type == ytl::JType::Bool) {
          p.known_present = true;
          p.is_present = pres->b;
        }
      }
      p.link_state = compute_link_state(p);
      changed = true;
    }
  }

  if (changed && cb) cb();
  return changed;
}

std::map<std::string, EndpointBluetoothClassification>
BluetoothDiscoveryManager::reconcile_endpoints(
    const std::vector<BluetoothEndpointHint>& endpoints) {
  std::map<std::string, EndpointBluetoothClassification> out;
  std::lock_guard<std::mutex> lock(mu_);

  // Reset endpoint mappings on every AEP peripheral before recomputing from live endpoints.
  for (auto& kv : peripherals_) {
    kv.second.render_endpoint_ids.clear();
    kv.second.capture_endpoint_ids.clear();
  }

  // Index peripherals by normalized ContainerId
  std::map<std::string, BluetoothPeripheral*> by_container;
  for (auto& kv : peripherals_) {
    if (!kv.second.container_id.empty()) {
      by_container[kv.second.container_id] = &kv.second;
    }
  }

  // Group endpoints by ContainerId so Win10 split A2DP+HFP vs Win11 unified A2DP/HFP
  // can be distinguished purely from OS endpoints & active capture streams.
  struct ContainerGroup {
    std::vector<const BluetoothEndpointHint*> renders;
    std::vector<const BluetoothEndpointHint*> captures;
    bool has_hfp_marker = false;
    bool has_a2dp_marker = false;
    bool has_active_capture = false;
  };
  std::map<std::string, ContainerGroup> groups;
  for (const auto& ep : endpoints) {
    std::string cid = normalize_guid_braced(ep.container_id);
    if (cid.empty()) continue;
    auto& g = groups[cid];
    if (ep.is_capture) {
      g.captures.push_back(&ep);
      if (ep.capture_stream_open) g.has_active_capture = true;
    } else {
      g.renders.push_back(&ep);
    }
    if (has_hfp_os_marker(ep)) g.has_hfp_marker = true;
    if (has_a2dp_os_marker(ep)) g.has_a2dp_marker = true;
  }

  for (const auto& ep : endpoints) {
    EndpointBluetoothClassification cls;
    std::string cid = normalize_guid_braced(ep.container_id);
    cls.container_id = cid;

    BluetoothPeripheral* matched_aep = nullptr;
    if (!cid.empty()) {
      auto it = by_container.find(cid);
      if (it != by_container.end()) matched_aep = it->second;
    }

    const bool os_bt_enum = is_os_bluetooth_enumerator(ep.enumerator_name) ||
                            icontains(ep.hardware_ids, "bthenum") ||
                            icontains(ep.hardware_ids, "bthhfenum");
    if (!os_bt_enum && !matched_aep) {
      out[ep.id] = cls;
      continue;
    }

    cls.is_bluetooth = true;
    if (matched_aep) {
      cls.aep_id = matched_aep->aep_id;
      if (ep.is_capture) {
        matched_aep->capture_endpoint_ids.push_back(ep.id);
      } else {
        matched_aep->render_endpoint_ids.push_back(ep.id);
      }
    }

    const bool ep_hfp = has_hfp_os_marker(ep);
    const bool ep_a2dp = has_a2dp_os_marker(ep);
    const ContainerGroup* grp = (!cid.empty() && groups.count(cid)) ? &groups[cid] : nullptr;

    // Distinguish Windows 10 separate A2DP + HFP vs Windows 11 unified A2DP/HFP vs Unknown:
    if (grp && !grp->renders.empty() && !grp->captures.empty()) {
      // Container exposes both render and capture under the Bluetooth stack:
      // On Windows 10, if there are SEPARATE render endpoints (one A2DP + one HFP), classify each per endpoint;
      // On Windows 11, a single unified render endpoint shares ContainerId with the capture endpoint.
      if (grp->renders.size() == 1 && (grp->has_active_capture || ep_hfp || ep_a2dp)) {
        cls.profile = BluetoothProfile::UnifiedA2dpHfp;
        cls.is_hands_free = grp->has_active_capture || ep.is_capture;
      } else if (ep_hfp) {
        cls.profile = BluetoothProfile::HandsFree;
        cls.is_hands_free = true;
      } else if (ep_a2dp) {
        cls.profile = BluetoothProfile::A2dpStereo;
        cls.is_hands_free = false;
      } else {
        cls.profile = BluetoothProfile::Unknown;
        cls.is_hands_free = false;
      }
    } else if (ep_hfp) {
      cls.profile = BluetoothProfile::HandsFree;
      cls.is_hands_free = true;
    } else if (ep_a2dp) {
      cls.profile = BluetoothProfile::A2dpStereo;
      cls.is_hands_free = false;
    } else {
      cls.profile = BluetoothProfile::Unknown;
      cls.is_hands_free = false;
    }

    cls.profile_label = bt_profile_label(cls.profile);
    out[ep.id] = cls;
  }

  // Classify every discovered AEP Bluetooth peripheral honestly without fabricating endpoints
  for (auto& kv : peripherals_) {
    BluetoothPeripheral& p = kv.second;
    p.link_state = compute_link_state(p);

    const bool has_r = !p.render_endpoint_ids.empty();
    const bool has_c = !p.capture_endpoint_ids.empty();
    if (has_r && has_c) {
      p.kind = BluetoothDeviceKind::AudioDuplex;
      // Check mapped render endpoints for profile
      p.profile = BluetoothProfile::Unknown;
      for (const auto& rid : p.render_endpoint_ids) {
        auto it = out.find(rid);
        if (it != out.end() && it->second.profile != BluetoothProfile::Unknown) {
          p.profile = it->second.profile;
          break;
        }
      }
    } else if (has_r) {
      p.kind = BluetoothDeviceKind::AudioOutput;
      auto it = out.find(p.render_endpoint_ids.front());
      p.profile = (it != out.end()) ? it->second.profile : BluetoothProfile::Unknown;
    } else if (has_c) {
      p.kind = BluetoothDeviceKind::AudioCapture;
      auto it = out.find(p.capture_endpoint_ids.front());
      p.profile = (it != out.end()) ? it->second.profile : BluetoothProfile::Unknown;
    } else if (category_is_audio_duplex(p.category)) {
      p.kind = BluetoothDeviceKind::AudioDuplex;
      p.profile = BluetoothProfile::Unknown;
    } else if (category_is_audio_render(p.category)) {
      p.kind = BluetoothDeviceKind::AudioOutput;
      p.profile = BluetoothProfile::Unknown;
    } else if (category_is_audio_capture(p.category)) {
      p.kind = BluetoothDeviceKind::AudioCapture;
      p.profile = BluetoothProfile::Unknown;
    } else if (category_is_explicit_non_audio(p.category)) {
      p.kind = BluetoothDeviceKind::NonAudioPeripheral;
      p.profile = BluetoothProfile::NonAudioPeripheral;
    } else {
      p.kind = BluetoothDeviceKind::Unknown;
      p.profile = BluetoothProfile::Unknown;
    }
  }

  return out;
}

BluetoothSnapshot BluetoothDiscoveryManager::snapshot() const {
  std::lock_guard<std::mutex> lock(mu_);
  BluetoothSnapshot s;
  s.adapter_state = adapter_state_;
  s.adapter_detail = adapter_detail_;
  s.watcher_running = running_.load();
  s.initial_enumeration_complete = initial_enum_complete_;
  s.peripherals.reserve(peripherals_.size());
  for (const auto& kv : peripherals_) {
    s.peripherals.push_back(kv.second);
  }
  return s;
}

bool BluetoothDiscoveryManager::start(const std::string& watcher_script_path) {
  if (running_.exchange(true)) return true;
  script_path_ = watcher_script_path;
#ifdef _WIN32
  probe_windows_radios();
  watcher_thread_ = std::thread(&BluetoothDiscoveryManager::watcher_loop, this);
#endif
  return true;
}

void BluetoothDiscoveryManager::terminate_watcher_child() {
#ifdef _WIN32
  std::lock_guard<std::mutex> lock(proc_mu_);
  if (process_handle_) {
    TerminateProcess(static_cast<HANDLE>(process_handle_), 0);
  }
  if (pipe_handle_) {
    CloseHandle(static_cast<HANDLE>(pipe_handle_));
    pipe_handle_ = nullptr;
  }
#endif
}

void BluetoothDiscoveryManager::stop() {
  if (!running_.exchange(false)) return;
  terminate_watcher_child();
  if (watcher_thread_.joinable()) watcher_thread_.join();
}

void BluetoothDiscoveryManager::watcher_loop() {
#ifdef _WIN32
  while (running_.load()) {
    if (script_path_.empty()) {
      for (int i = 0; i < 10 && running_.load(); ++i) Sleep(100);
      continue;
    }
    DWORD self_pid = GetCurrentProcessId();
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                       ytl::utf8_to_wide(script_path_) + L"\" -ParentPid " +
                       std::to_wstring(self_pid);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE r_pipe = nullptr, w_pipe = nullptr;
    if (!CreatePipe(&r_pipe, &w_pipe, &sa, 0)) {
      Sleep(1000);
      continue;
    }
    SetHandleInformation(r_pipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = w_pipe;
    si.hStdError = w_pipe;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');
    BOOL ok = CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(w_pipe);
    if (!ok) {
      CloseHandle(r_pipe);
      for (int i = 0; i < 20 && running_.load(); ++i) Sleep(100);
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(proc_mu_);
      process_handle_ = pi.hProcess;
      pipe_handle_ = r_pipe;
    }

    std::string buf_acc;
    char buf[4096];
    DWORD got = 0;
    while (running_.load()) {
      HANDLE cur_pipe = nullptr;
      {
        std::lock_guard<std::mutex> lock(proc_mu_);
        cur_pipe = static_cast<HANDLE>(pipe_handle_);
      }
      if (!cur_pipe || !ReadFile(cur_pipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
      if (!running_.load()) break;
      buf_acc.append(buf, got);
      size_t nl = std::string::npos;
      while ((nl = buf_acc.find('\n')) != std::string::npos) {
        std::string line = ytl::trim(buf_acc.substr(0, nl));
        buf_acc.erase(0, nl + 1);
        process_aep_event_json(line);
      }
    }

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 1500);
    {
      std::lock_guard<std::mutex> lock(proc_mu_);
      process_handle_ = nullptr;
      if (pipe_handle_) {
        CloseHandle(static_cast<HANDLE>(pipe_handle_));
        pipe_handle_ = nullptr;
      }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (running_.load()) Sleep(1500);
  }
#endif
}

}  // namespace studio::audio
