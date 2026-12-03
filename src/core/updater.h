#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace studio::updater {

struct StudioVersion {
  uint64_t major = 0;
  uint64_t minor = 0;
  uint64_t patch = 0;
  std::string prerelease;
};

// Parses "1.0.0", "v1.0.0", "1.0.0-dev", "v1.2.3-rc.1".
bool parse_studio_version(const std::string& text, StudioVersion& out);

// SemVer precedence: returns -1 (a < b), 0 (a == b), or 1 (a > b).
// Stable (empty prerelease) > prerelease for equal major.minor.patch.
int compare_studio_versions(const StudioVersion& a, const StudioVersion& b);

// Pure C++17 FIPS 180-4 SHA-256 helpers (lowercase 64-char hex).
std::string sha256_bytes_hex(const uint8_t* data, size_t len);
bool sha256_file_hex(const std::string& path,
                     std::string& hex_out,
                     uint64_t* bytes_out = nullptr);

struct StudioReleaseManifest {
  std::string repository;
  std::string tag;
  std::string version;
  std::string channel;
  std::string architecture;
  std::string installer_asset;
  std::string installer_url;
  std::string installer_sha256;
  uint64_t installer_size_bytes = 0;
  std::string release_notes_url;
  std::string published_at_utc;
};

// Parses and validates version.json against expected repository/asset/URL/checksum rules.
bool parse_studio_release_manifest(const std::string& json,
                                   StudioReleaseManifest& out,
                                   std::string* err_out = nullptr);

// Inspects GitHub /repos/DLinacre/AUDIO-STUDIO/releases JSON array and picks the
// highest semantic version whose assets include a valid version.json URL.
bool pick_latest_release_version_json_url(const std::string& releases_json,
                                          bool include_prereleases,
                                          std::string& url_out,
                                          std::string& tag_out,
                                          std::string* version_out = nullptr);

struct UpdateStatus {
  std::string current_version;
  std::string current_channel;
  std::string state = "idle";  // idle, checking, up_to_date, update_available,
                               // downloading, verifying, installing, cancelled, error
  bool update_available = false;
  bool busy = false;
  bool auto_check_enabled = true;
  bool auto_install_enabled = true;
  bool include_prereleases = true;
  int progress_percent = 0;
  uint64_t downloaded_bytes = 0;
  uint64_t total_bytes = 0;
  std::string latest_version;
  std::string latest_tag;
  std::string latest_channel;
  std::string latest_sha256;
  std::string release_notes_url;
  std::string message;
  std::string last_error;
  std::string last_checked_utc;
};

class UpdateManager {
 public:
  UpdateManager(std::string current_version,
                std::string current_channel,
                std::string exe_dir,
                std::function<void()> request_shutdown = {});
  ~UpdateManager();

  UpdateManager(const UpdateManager&) = delete;
  UpdateManager& operator=(const UpdateManager&) = delete;

  void set_preferences(bool auto_check, bool auto_install, bool include_prereleases);
  void set_shutdown_callback(std::function<void()> cb);

  // Asynchronous triggers; return false only if already busy.
  bool check_now(bool allow_auto_install = false);
  bool download_and_install();
  void cancel();

  UpdateStatus status() const;
  std::string status_json() const;

  static constexpr const char* kRepository = "DLinacre/AUDIO-STUDIO";
  static constexpr const char* kSupportUrl = "https://www.paypal.me/dlinacre16";
  static constexpr const char* kReleasesUrl = "https://github.com/DLinacre/AUDIO-STUDIO/releases";
  static constexpr const char* kSiteUrl = "https://lin4cre-audio-studio.vercel.app";

 private:
  void join_worker();
  void run_check(bool allow_auto_install);
  void run_download_and_install();

  std::string current_version_;
  std::string current_channel_;
  std::string exe_dir_;

  mutable std::mutex mu_;
  std::function<void()> request_shutdown_;
  UpdateStatus status_;
  StudioReleaseManifest pending_manifest_;
  bool has_manifest_ = false;
  std::atomic<bool> cancel_requested_{false};
  std::thread worker_;
};

}  // namespace studio::updater
