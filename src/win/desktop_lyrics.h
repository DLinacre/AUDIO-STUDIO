#pragma once

#include "../audio/engine.h"
#include "../copilot/copilot.h"
#include "../core/core.h"
#include "../library/library.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace studio::win {

struct LyricDisplaySnapshot {
  bool active = false;
  bool from_studio_transport = false;
  bool playing = false;
  bool synced = false;
  bool stale = false;
  std::string playback_status = "none";  // "playing", "paused", "changing", "stopped", "none"
  int64_t effective_pos_ms = 0;
  int active_index = -1;
  int track_offset_ms = 0;
  int global_offset_ms = 0;
  std::string track_pref_key;
  ytl::Lyrics lyrics;
  studio::copilot::LyricsContextInfo context;
};

// Unified Windows Desktop Lyrics + SMTC Manager.
// On Windows, runs owned & joined Win32 worker threads hosting the Progman/WorkerW
// transparent click-through wallpaper overlay and SMTC PowerShell watcher.
// On non-Windows hosts, exposes deterministic SMTC & transport state tracking for testing.
class DesktopLyricsManager {
 public:
  DesktopLyricsManager(studio::audio::AudioEngine& engine,
                       studio::library::MusicLibrary& library,
                       const std::string& smtc_script_path);
  ~DesktopLyricsManager();

  void start();
  void stop();

  void apply_settings(const studio::library::StudioSettings& s);
  void retry_attach();

  void set_studio_track(const std::string& track_id,
                        const std::string& title,
                        const std::string& artist,
                        const ytl::Lyrics& lyrics,
                        int track_offset_ms = 0);
  void clear_studio_track();

  // Portable SMTC JSON line ingestion (used by Windows smtc_loop and Linux regression tests).
  // Returns true when an external track change requires a lyrics lookup (`*fetch_track_out`).
  bool process_smtc_json(const std::string& json_line,
                         int64_t now_mono_ms,
                         ytl::TrackInfo* fetch_track_out = nullptr);

  // Records externally fetched lyrics only if the active external track still matches `track_key`.
  void set_external_lyrics_result(const std::string& track_key,
                                  const std::string& lyrics_state,
                                  const ytl::Lyrics& lyrics);

  // Updates per-track offset for whichever track (Studio or external SMTC) is currently active.
  int adjust_active_offset_ms(int delta_ms);

  LyricDisplaySnapshot get_display_snapshot(int64_t now_mono_ms) const;
  static int64_t steady_now_ms();

  studio::copilot::LyricsContextInfo get_context() const;
  ytl::Lyrics get_active_lyrics() const;
  int get_active_offset_ms() const;

 private:
#ifdef _WIN32
  void thread_main();
  void smtc_loop();
  void terminate_smtc_child();
#endif

  studio::audio::AudioEngine& engine_;
  studio::library::MusicLibrary& library_;
  std::string smtc_script_path_;

  mutable std::mutex mu_;
  studio::library::StudioSettings settings_;
  studio::copilot::LyricsContextInfo context_;
  ytl::Lyrics active_lyrics_;

  // Studio Transport track state
  std::string studio_track_id_;
  std::string studio_pref_key_;
  int studio_track_offset_ms_ = 0;
  bool studio_track_active_ = false;

  // External Windows SMTC session state
  bool ext_active_ = false;
  bool ext_playing_ = false;
  bool ext_stale_ = false;
  std::string ext_status_ = "none";
  std::string ext_track_key_;
  std::string ext_pref_key_;
  int64_t ext_anchor_pos_ms_ = 0;
  int64_t ext_anchor_at_ms_ = 0;
  int64_t ext_dur_ms_ = 0;
  int ext_track_offset_ms_ = 0;

  std::atomic<bool> running_{false};
  bool retry_requested_ = false;

#ifdef _WIN32
  std::thread render_thread_;
  std::thread smtc_thread_;
  std::mutex proc_mu_;
  void* smtc_process_handle_ = nullptr;
  void* smtc_pipe_handle_ = nullptr;
#endif
};

}  // namespace studio::win
