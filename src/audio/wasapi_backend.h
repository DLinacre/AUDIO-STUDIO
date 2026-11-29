#pragma once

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
  std::string connection_type;  // "Bluetooth A2DP", "Bluetooth Hands-Free", "Wired / System"
  std::string state_label;      // "active", "unplugged", "disabled"
};

#ifdef _WIN32

// Real Windows WASAPI multi-endpoint audio backend driving AudioEngine.
// Handles event-driven shared-mode streams, IAudioClock hardware tracking,
// IMMNotificationClient hotplug/Bluetooth recovery, and optional mic capture.
class WasapiBackend {
 public:
  explicit WasapiBackend(AudioEngine& engine);
  ~WasapiBackend();

  bool start();
  void stop();
  void notify_power_resume();
  void refresh_devices_async();

  std::vector<DeviceDescriptor> enumerate_devices();

 private:
  struct Impl;
  Impl* impl_ = nullptr;
};

#endif  // _WIN32

}  // namespace studio::audio
