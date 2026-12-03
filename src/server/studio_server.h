#pragma once

#include "../audio/engine.h"
#include "../audio/wasapi_backend.h"
#include "../copilot/copilot.h"
#include "../karaoke/vocal_processor.h"
#include "../library/library.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace studio::server {

struct DesktopLyricsBridge {
  std::function<studio::copilot::LyricsContextInfo()> get_context;
  std::function<ytl::Lyrics()> get_active_lyrics;
  std::function<int()> get_active_offset_ms;
  std::function<int64_t()> get_effective_pos_ms;
  std::function<int(int)> adjust_active_offset_ms;
  std::function<void(const std::string&, const std::string&, const std::string&, const ytl::Lyrics&, int)> set_studio_track;
  std::function<void(const studio::library::StudioSettings&)> apply_settings;
  std::function<void()> retry_desktop_attach;
  std::function<void()> refresh_audio_endpoints;
  std::function<std::vector<studio::audio::DeviceDescriptor>()> enumerate_devices;
  std::function<studio::audio::BluetoothSnapshot()> get_bluetooth_snapshot;
  std::function<std::string()> get_update_status_json;
  std::function<bool()> trigger_update_check;
  std::function<bool()> trigger_update_install;
  std::function<void()> trigger_update_cancel;
  // Optional CSPRNG hook for deterministic failure testing; defaults to OS CSPRNG.
  std::function<bool(uint8_t*, size_t, std::string*)> os_random_bytes;
};

struct HttpRequest {
  std::string method;
  std::string path;       // path without query string
  std::string query;      // raw query string
  std::map<std::string, std::string> headers;  // lower-cased keys
  std::string body;
};

struct HttpResponse {
  int status = 200;
  std::string content_type = "application/json; charset=utf-8";
  std::string body;
  std::map<std::string, std::string> extra_headers;
};

// Embedded security-hardened localhost HTTP server (127.0.0.1 only).
class StudioServer {
 public:
  StudioServer(studio::audio::AudioEngine& engine,
               studio::library::MusicLibrary& library,
               const std::string& ui_dir,
               DesktopLyricsBridge bridge = {});
  ~StudioServer();

  bool start(uint16_t preferred_port = 0);  // 0 = ephemeral 127.0.0.1 port
  void stop();

  uint16_t port() const { return port_; }
  std::string token() const { return session_token_; }
  std::string last_error() const { return startup_error_; }
  std::string base_url() const;
  std::string authorized_ui_url() const;

  // Exposed for direct unit/security testing without network sockets
  HttpResponse handle_http_request(const HttpRequest& req);

 private:
  void accept_loop();
  void handle_client(intptr_t sock_fd);
  bool validate_security(const HttpRequest& req, std::string& reject_reason) const;
  HttpResponse route_api(const HttpRequest& req);
  HttpResponse serve_static(const HttpRequest& req);

  studio::audio::AudioEngine& engine_;
  studio::library::MusicLibrary& library_;
  std::string ui_dir_;
  DesktopLyricsBridge bridge_;
  std::string session_token_;
  bool token_ok_ = false;
  std::string startup_error_;
  uint16_t port_ = 0;

  std::atomic<bool> running_{false};
  intptr_t listen_fd_ = -1;
  std::thread accept_thread_;
  std::atomic<int> active_clients_{0};
  static constexpr int kMaxConcurrentClients = 64;

  std::mutex process_mu_;
  std::atomic<int> active_jobs_{0};
  static constexpr int kMaxConcurrentJobs = 2;

  ytl::LrclibRateLimiter lrclib_rl_;
  std::mutex rl_mu_;
  std::string active_track_id_;
  std::string active_pref_key_;
  ytl::Lyrics fallback_lyrics_;
  studio::copilot::LyricsContextInfo fallback_ctx_;
};

}  // namespace studio::server
