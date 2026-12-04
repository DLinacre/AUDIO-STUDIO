#pragma once

#include "../core/core.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace studio::library {

struct TrackEntry {
  std::string id;
  std::string title;
  std::string artist;
  std::string album;
  std::string genre;
  double duration_s = 0.0;
  std::string duration_str;
  std::string source_type = "local_file";  // "local_file" or "online_catalog"
  std::string original_path;
  std::string instrumental_path;
  std::string karaoke_status = "none";     // "none", "processing", "ready", "failed"
  std::string karaoke_method;
  std::string karaoke_error;
  std::string lyrics_status = "none";      // "none", "synced", "untimed", "ai_unverified"
  std::string lyrics_source;
  std::string lrc_text;
  std::string plain_lyrics;
  std::string thumbnail;
  std::string external_url;
  int sync_offset_ms = 0;
  bool media_available = false;
  int64_t created_at_ms = 0;
  int64_t last_played_ms = 0;
  int play_count = 0;
};

struct FolderImportResult {
  std::string folder_path;
  int scanned_files = 0;
  int imported_count = 0;
  int skipped_existing = 0;
  int failed_count = 0;
  std::vector<TrackEntry> imported_tracks;
  std::vector<std::string> errors;
};

struct EndpointSavedConfig {
  std::string id;
  std::string name;
  bool enabled = false;
  bool is_bluetooth = false;
  double bluetooth_latency_ms = 0.0;
  double user_offset_ms = 0.0;
  float volume = 1.0f;
  bool muted = false;
  int channel_mode = 0;    // 0=Stereo, 1=MonoSum, 2=LeftOnly, 3=RightOnly
  int clarity_preset = 0;  // 0=Off (natural default)
  bool bypass = true;
  bool soft_limiter = true;
};

struct SpeakerScene {
  std::string id;
  std::string name;
  bool follow_windows_default = true;
  std::string primary_device_id;
  std::vector<EndpointSavedConfig> endpoints;
};

struct BluetoothLatencyProfile {
  std::string key;       // cid:{GUID}, aep:{id}, or name:{normalized}
  std::string name;
  double bluetooth_latency_ms = 0.0;
  double user_offset_ms = 0.0;
  int64_t updated_at_ms = 0;
};

struct StudioSettings {
  int version = 1;
  bool start_with_windows = false;
  bool close_to_tray = true;
  bool follow_windows_default = true;
  bool hfp_auto_guard = true;
  std::string primary_device_id;
  bool global_bypass_dsp = true;
  int clarity_preset = 0;  // 0=Off by default!

  // Desktop lyrics settings
  bool desktop_lyrics_enabled = true;
  std::string desktop_mode = "desktop";  // "desktop", "fullscreen", "window", "hidden"
  std::string desktop_monitors = "all";
  std::string media_follow_mode = "auto";  // "auto", "system_smtc", "studio_player"
  double font_scale = 1.0;
  int theme_index = 0;
  int fade_ms = 600;
  int shadow = 1;
  bool dim_paused = true;
  bool show_track_line = true;
  int global_sync_offset_ms = 0;

  // Karaoke & UI settings
  std::string ui_theme = "dark";
  float master_volume = 1.0f;
  float mic_gain = 1.0f;
  float mic_reverb = 0.25f;
  int mic_fx_mode = 1;  // Studio

  // Optional Local AI Troubleshooter settings (not required — built-in offline troubleshooter runs by default)
  bool copilot_enabled = false;
  std::string copilot_backend = "diagnostic_only";  // "diagnostic_only", "ollama", "llama_cpp"
  std::string copilot_endpoint = "http://127.0.0.1:11434";
  std::string copilot_model = "";
  bool copilot_use_gpu = true;
  bool copilot_speech_enabled = false;
  std::string whisper_exe_path;
  std::string whisper_model_path;

  // Auto-updater settings
  bool auto_check_updates = true;
  bool auto_install_updates = true;
  bool include_prerelease_updates = true;

  std::vector<EndpointSavedConfig> endpoints;
  std::vector<SpeakerScene> scenes;
  std::vector<BluetoothLatencyProfile> bt_latency_profiles;
};

std::string make_bt_memory_key(const std::string& container_id,
                               const std::string& aep_id,
                               const std::string& name);

void remember_bt_latency(StudioSettings& settings,
                         const std::string& container_id,
                         const std::string& aep_id,
                         const std::string& name,
                         double bluetooth_latency_ms,
                         double user_offset_ms);

bool restore_bt_latency(const StudioSettings& settings,
                        const std::string& container_id,
                        const std::string& aep_id,
                        const std::string& name,
                        double& bluetooth_latency_ms,
                        double& user_offset_ms,
                        std::string& bt_latency_source);

// Validates that `id` is strictly [a-zA-Z0-9_-]{1,64} (blocks path traversal).
bool is_safe_id(const std::string& id);

// Resolves `filename` strictly inside `base_dir`, rejecting "..", slashes, or escapes.
bool resolve_safe_child_path(const std::string& base_dir,
                             const std::string& filename,
                             std::string& out_path);

// JSON serialization helpers (strict escaping)
std::string json_escape(const std::string& s);

class MusicLibrary {
 public:
  explicit MusicLibrary(const std::string& data_dir, const std::string& catalog_path = "");

  bool load();
  bool save();

  std::string data_dir() const { return data_dir_; }
  std::string media_dir() const { return media_dir_; }
  std::string lyrics_dir() const { return lyrics_dir_; }
  std::string recordings_dir() const { return recordings_dir_; }

  // Curated catalog (read-only reference entries; media_available=false until imported)
  std::vector<TrackEntry> get_catalog(const std::string& genre = "") const;

  // Saved library
  std::vector<TrackEntry> list_tracks(const std::string& query = "") const;
  bool get_track(const std::string& id, TrackEntry& out) const;
  bool upsert_track(const TrackEntry& track);
  bool delete_track(const std::string& id, bool delete_local_files = false);

  // Local audio file & folder import (validates file existence & decodability)
  bool import_local_audio(const std::string& file_path,
                          const std::string& title,
                          const std::string& artist,
                          TrackEntry& out_track,
                          std::string* err_out = nullptr);

  bool import_local_folder(const std::string& folder_path,
                           bool recursive,
                           FolderImportResult& out_result,
                           std::string* err_out = nullptr);

  // Custom lyrics & per-track offsets
  bool save_track_lyrics(const std::string& id,
                         const std::string& lrc_or_plain,
                         bool is_synced,
                         const std::string& source,
                         bool ai_unverified = false);
  int get_track_offset_ms(const std::string& pref_key) const;
  void set_track_offset_ms(const std::string& pref_key, int offset_ms);

  // Party Queue
  std::vector<TrackEntry> get_queue() const;
  void enqueue(const TrackEntry& track);
  bool remove_from_queue(size_t index);
  void clear_queue();
  bool pop_next_from_queue(TrackEntry& out);

  // Search & Playback history
  void record_search(const std::string& query);
  void record_playback(const std::string& track_id, const std::string& title, const std::string& artist);
  std::vector<std::string> get_search_history() const;
  std::vector<TrackEntry> get_playback_history() const;

  // Persistent settings
  StudioSettings get_settings() const;
  bool update_settings(const StudioSettings& s);

  // Non-destructive import from legacy Youtube-Lyrics / DualAudio configs if present
  void migrate_legacy_data_if_needed(const std::string& legacy_ytl_dir,
                                     const std::string& legacy_dual_ini);

 private:
  void refresh_availability_locked();
  bool save_library_locked();
  bool save_queue_locked();
  bool save_history_locked();
  bool save_settings_locked();
  bool save_offsets_locked();

  mutable std::mutex mu_;
  std::string data_dir_;
  std::string media_dir_;
  std::string lyrics_dir_;
  std::string recordings_dir_;
  std::string catalog_path_;

  std::vector<TrackEntry> catalog_;
  std::vector<TrackEntry> tracks_;
  std::vector<TrackEntry> queue_;
  std::vector<std::string> search_history_;
  std::vector<TrackEntry> playback_history_;
  ytl::OffsetStore offsets_;
  StudioSettings settings_;
};

}  // namespace studio::library
