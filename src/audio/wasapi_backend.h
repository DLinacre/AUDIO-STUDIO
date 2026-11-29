#pragma once

#include "bluetooth_discovery.h"
#include "engine.h"

#include <atomic>
#include <string>
#include <vector>

namespace studio::audio {

struct DeviceDescriptor {
  std::string id;
  std::string name;
  bool is_default_render = false;
  bool is_default_capture = false;
  bool is_capture = false;
  bool is_bluetooth = false;
  bool is_hands_free = false;
  bool is_active = true;
  AudioFormat native_format;
  BluetoothProfile bt_profile = BluetoothProfile::Unknown;
  std::string bt_profile_label;
  std::string container_id;
  std::string aep_id;
  std::string connection_type;  // "Bluetooth Stereo (A2DP)", "Bluetooth Hands-Free (HFP)", etc.
  std::string state_label;      // "active", "unplugged", "disabled"
};

#ifdef _WIN32

// Real Windows WASAPI multi-endpoint audio backend driving AudioEngine.
// Handles event-driven shared-mode streams, IAudioClock hardware tracking,
// IMMNotificationClient hotplug/Bluetooth recovery, AEP Bluetooth discovery, and mic capture.
class WasapiBackend {
 public:
  explicit WasapiBackend(AudioEngine& engine, std::string bt_watcher_script_path = "");
  ~WasapiBackend();

  bool start();
  void stop();
  void notify_power_resume();
  void refresh_devices_async();

  std::vector<DeviceDescriptor> enumerate_devices();
  bool enumeration_ok() const;
  BluetoothSnapshot bluetooth_snapshot() const;

 private:
  struct Impl;
  Impl* impl_ = nullptr;
};

#endif  // _WIN32

}  // namespace studio::audio
