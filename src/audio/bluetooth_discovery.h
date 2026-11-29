#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace studio::audio {

enum class BluetoothAdapterState {
  Unknown = 0,
  NoAdapter = 1,
  Disabled = 2,
  Enabled = 3
};

enum class BluetoothProfile {
  Unknown = 0,
  A2dpStereo = 1,
  HandsFree = 2,
  UnifiedA2dpHfp = 3,
  NonAudioPeripheral = 4
};

enum class BluetoothLinkState {
  Unknown = 0,
  Connected = 1,
  PairedDisconnected = 2,
  PresentUnpaired = 3,
  NotPresent = 4
};

enum class BluetoothDeviceKind {
  Unknown = 0,
  AudioOutput = 1,
  AudioCapture = 2,
  AudioDuplex = 3,
  NonAudioPeripheral = 4
};

// Pure OS/PnP/WASAPI property hint extracted from IMMDevice / SetupAPI.
// Never uses brand names as a primary classifier.
struct BluetoothEndpointHint {
  std::string id;
  std::string name;
  std::string container_id;        // PKEY_Device_ContainerId
  std::string enumerator_name;     // PKEY_Device_EnumeratorName (e.g. "BTHENUM", "BTHHFENUM", "BTHLE")
  std::string device_desc;         // PKEY_Device_DeviceDesc
  std::string hardware_ids;        // PnP hardware IDs / service UUID hints
  std::string interface_friendly;  // PKEY_DeviceInterface_FriendlyName
  uint32_t form_factor = 0;        // PKEY_AudioEndpoint_FormFactor (EndpointFormFactor)
  bool is_capture = false;
  bool is_active = false;
  bool capture_stream_open = false;
};

struct BluetoothPeripheral {
  std::string aep_id;
  std::string name;
  std::string container_id;
  std::string address;
  std::string category;
  bool known_connected = false;
  bool is_connected = false;
  bool known_paired = false;
  bool is_paired = false;
  bool known_present = false;
  bool is_present = false;
  BluetoothLinkState link_state = BluetoothLinkState::Unknown;
  BluetoothDeviceKind kind = BluetoothDeviceKind::Unknown;
  BluetoothProfile profile = BluetoothProfile::Unknown;
  std::vector<std::string> render_endpoint_ids;
  std::vector<std::string> capture_endpoint_ids;
};

struct EndpointBluetoothClassification {
  bool is_bluetooth = false;
  bool is_hands_free = false;
  BluetoothProfile profile = BluetoothProfile::Unknown;
  std::string profile_label;
  std::string container_id;
  std::string aep_id;
};

struct BluetoothSnapshot {
  BluetoothAdapterState adapter_state = BluetoothAdapterState::Unknown;
  std::string adapter_detail;
  bool watcher_running = false;
  bool initial_enumeration_complete = false;
  std::vector<BluetoothPeripheral> peripherals;
};

std::string normalize_guid_braced(const std::string& raw);
std::string adapter_state_name(BluetoothAdapterState s);
std::string bt_profile_name(BluetoothProfile p);
std::string bt_profile_label(BluetoothProfile p);
std::string bt_link_state_name(BluetoothLinkState s);
std::string bt_device_kind_name(BluetoothDeviceKind k);

class BluetoothDiscoveryManager {
 public:
  BluetoothDiscoveryManager() = default;
  ~BluetoothDiscoveryManager();

  BluetoothDiscoveryManager(const BluetoothDiscoveryManager&) = delete;
  BluetoothDiscoveryManager& operator=(const BluetoothDiscoveryManager&) = delete;

  void set_on_change(std::function<void()> cb);

  bool start(const std::string& watcher_script_path);
  void stop();

  void set_adapter_status(BluetoothAdapterState state, const std::string& detail);
  void probe_windows_radios();

  // Portable AEP JSON ingestion (for bt_watcher.ps1 output and unit tests).
  bool process_aep_event_json(const std::string& json_line);

  // Reconciles known Windows AEP peripherals against real WASAPI endpoints via ContainerId
  // and OS enumerator properties (no endpoint fabrication, no brand-name matching).
  std::map<std::string, EndpointBluetoothClassification> reconcile_endpoints(
      const std::vector<BluetoothEndpointHint>& endpoints);

  BluetoothSnapshot snapshot() const;

 private:
  void watcher_loop();
  void terminate_watcher_child();

  mutable std::mutex mu_;
  std::map<std::string, BluetoothPeripheral> peripherals_;  // keyed by aep_id
  BluetoothAdapterState adapter_state_ = BluetoothAdapterState::Unknown;
  std::string adapter_detail_ = "Bluetooth adapter probe not yet run";
  bool initial_enum_complete_ = false;

  std::function<void()> on_change_;
  std::string script_path_;
  std::atomic<bool> running_{false};
  std::thread watcher_thread_;
  std::mutex proc_mu_;
  void* process_handle_ = nullptr;
  void* pipe_handle_ = nullptr;
};

}  // namespace studio::audio
