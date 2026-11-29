#pragma once

#include "../audio/engine.h"
#include "../copilot/copilot.h"
#include "../core/core.h"
#include "../library/library.h"

#include <mutex>
#include <string>
#include <vector>

namespace studio::win {

// Unified Windows Desktop Lyrics + SMTC Manager.
// On Windows, runs a Win32 worker thread hosting the Progman/WorkerW
// transparent click-through wallpaper overlay and SMTC PowerShell watcher.
// On non-Windows hosts, exposes deterministic state tracking for testing.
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

  studio::copilot::LyricsContextInfo get_context() const;
  ytl::Lyrics get_active_lyrics() const;

 private:
#ifdef _WIN32
  void thread_main();
  void smtc_loop();
  void render_tick();
#endif

  studio::audio::AudioEngine& engine_;
  studio::library::MusicLibrary& library_;
  std::string smtc_script_path_;

  mutable std::mutex mu_;
  studio::library::StudioSettings settings_;
  studio::copilot::LyricsContextInfo context_;
  ytl::Lyrics active_lyrics_;
  bool running_ = false;
  bool retry_requested_ = false;
};

}  // namespace studio::win
