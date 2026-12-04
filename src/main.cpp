#include "audio/engine.h"
#include "audio/wasapi_backend.h"
#include "core/updater.h"
#include "library/library.h"
#include "server/studio_server.h"
#include "win/desktop_lyrics.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbt.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

namespace {
std::atomic<bool> g_quit{false};

void signal_handler(int) {
  g_quit.store(true);
}

std::string resolve_exe_dir(const char* argv0) {
#ifdef _WIN32
  wchar_t buf[MAX_PATH]{};
  DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (len > 0) {
    return fs::path(buf).parent_path().string();
  }
#endif
  if (argv0 && *argv0) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(argv0), ec);
    if (!ec && p.has_parent_path()) return p.parent_path().string();
  }
  return fs::current_path().string();
}

std::string default_data_dir() {
#ifdef _WIN32
  const char* appdata = std::getenv("LOCALAPPDATA");
  if (appdata && *appdata) {
    return (fs::path(appdata) / "LIN4CRE" / "AudioStudio").string();
  }
#else
  const char* home = std::getenv("HOME");
  if (home && *home) {
    return (fs::path(home) / ".local" / "share" / "lin4cre-audio-studio").string();
  }
#endif
  return (fs::current_path() / "studio_data").string();
}

std::string find_asset_path(const std::string& exe_dir, const std::string& rel) {
  std::error_code ec;
  fs::path p1 = fs::path(exe_dir) / rel;
  if (fs::exists(p1, ec)) return p1.string();
  fs::path p2 = fs::current_path() / rel;
  if (fs::exists(p2, ec)) return p2.string();
  return p1.string();
}

std::string read_trimmed_file_or(const std::string& path, const std::string& fallback) {
  std::ifstream in(path);
  if (!in) return fallback;
  std::string line;
  std::getline(in, line);
  std::string v = ytl::trim(line);
  return v.empty() ? fallback : v;
}

#ifdef _WIN32
constexpr UINT WM_TRAYICON = WM_APP + 42;
constexpr UINT ID_TRAY_OPEN = 1001;
constexpr UINT ID_TRAY_PAUSE = 1002;
constexpr UINT ID_TRAY_TEST_TONE = 1003;
constexpr UINT ID_TRAY_REATTACH = 1004;
constexpr UINT ID_TRAY_CHECK_UPDATE = 1006;
constexpr UINT ID_TRAY_SUPPORT = 1007;
constexpr UINT ID_TRAY_QUIT = 1005;

std::atomic<HWND> g_tray_hwnd{nullptr};

struct TrayState {
  studio::audio::AudioEngine* engine = nullptr;
  studio::audio::WasapiBackend* wasapi = nullptr;
  studio::win::DesktopLyricsManager* desktop = nullptr;
  studio::updater::UpdateManager* updater = nullptr;
  std::string ui_url;
  NOTIFYICONDATAW nid{};
};

void launch_studio_window(const std::string& url) {
  std::wstring wurl = ytl::utf8_to_wide(url);
  const wchar_t* edge_paths[] = {
      L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
      L"C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
  };
  for (const wchar_t* edge : edge_paths) {
    if (GetFileAttributesW(edge) != INVALID_FILE_ATTRIBUTES) {
      std::wstring args = L"--app=\"" + wurl + L"\" --window-size=1280,840";
      HINSTANCE r = ShellExecuteW(nullptr, L"open", edge, args.c_str(), nullptr, SW_SHOWNORMAL);
      if (reinterpret_cast<INT_PTR>(r) > 32) return;
    }
  }
  ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<TrayState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_TRAYICON:
      if (lp == WM_LBUTTONDBLCLK && st) {
        launch_studio_window(st->ui_url);
      } else if (lp == WM_RBUTTONUP && st) {
        POINT pt{};
        GetCursorPos(&pt);
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"Open LIN4CRE Audio Studio");
        AppendMenuW(menu, MF_STRING, ID_TRAY_PAUSE,
                    (st->engine && st->engine->is_paused()) ? L"Resume Audio Engine" : L"Pause Audio Engine");
        AppendMenuW(menu, MF_STRING, ID_TRAY_TEST_TONE, L"Play Sync Test Chime");
        AppendMenuW(menu, MF_STRING, ID_TRAY_REATTACH, L"Retry Desktop Lyrics Attach");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_TRAY_CHECK_UPDATE, L"Check for Updates");
        AppendMenuW(menu, MF_STRING, ID_TRAY_SUPPORT, L"Show Support (PayPal)");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"Quit Audio Studio");
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
      }
      return 0;
    case WM_COMMAND:
      if (st) {
        switch (LOWORD(wp)) {
          case ID_TRAY_OPEN:
            launch_studio_window(st->ui_url);
            break;
          case ID_TRAY_PAUSE:
            if (st->engine) st->engine->set_paused(!st->engine->is_paused());
            break;
          case ID_TRAY_TEST_TONE:
            if (st->engine) st->engine->trigger_sync_test_tone();
            break;
          case ID_TRAY_REATTACH:
            if (st->desktop) st->desktop->retry_attach();
            break;
          case ID_TRAY_CHECK_UPDATE:
            if (st->updater) st->updater->check_now(false);
            launch_studio_window(st->ui_url);
            break;
          case ID_TRAY_SUPPORT:
            ShellExecuteW(nullptr, L"open", L"https://www.paypal.me/dlinacre16",
                          nullptr, nullptr, SW_SHOWNORMAL);
            break;
          case ID_TRAY_QUIT:
            g_quit.store(true);
            PostQuitMessage(0);
            break;
          default: break;
        }
      }
      return 0;
    case WM_POWERBROADCAST:
      if (st && st->wasapi && (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)) {
        st->wasapi->notify_power_resume();
      }
      return TRUE;
    case WM_DEVICECHANGE:
      if (st && st->wasapi) {
        st->wasapi->refresh_devices_async();
      }
      return TRUE;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (wp) {
        g_quit.store(true);
        PostQuitMessage(0);
      }
      return 0;
    case WM_DESTROY:
      g_quit.store(true);
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wp, lp);
  }
}
#endif

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGINT, signal_handler);
  std::signal(SIGTERM, signal_handler);

#ifdef _WIN32
  HANDLE single_instance = CreateMutexW(nullptr, TRUE, L"Local\\LIN4CRE_AudioStudio_SingleInstance");
  if (single_instance && GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(single_instance);
    return 0;
  }
#endif

  bool headless = false;
  bool verify_windows = false;
  bool with_chime = false;
  std::string report_path;
  uint16_t preferred_port = 0;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--headless") headless = true;
    else if (a == "--verify-windows") { verify_windows = true; headless = true; }
    else if (a == "--with-chime") with_chime = true;
    else if (a == "--report" && i + 1 < argc) report_path = argv[++i];
    else if (a == "--port" && i + 1 < argc) {
      preferred_port = static_cast<uint16_t>(std::atoi(argv[++i]));
    }
  }

#ifdef _WIN32
  if (headless || verify_windows) {
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ftype = (h_out && h_out != INVALID_HANDLE_VALUE) ? GetFileType(h_out) : FILE_TYPE_UNKNOWN;
    if (ftype == FILE_TYPE_UNKNOWN && AttachConsole(ATTACH_PARENT_PROCESS)) {
      std::freopen("CONOUT$", "w", stdout);
      std::freopen("CONOUT$", "w", stderr);
    }
  }
#endif

  std::string exe_dir = resolve_exe_dir(argc > 0 ? argv[0] : nullptr);
  std::string data_dir = default_data_dir();
  std::string ui_dir = find_asset_path(exe_dir, "ui");
  std::string catalog_path = find_asset_path(exe_dir, "data/catalog.json");
  std::string smtc_path = find_asset_path(exe_dir, "src/win/smtc.ps1");
  std::string bt_watcher_path = find_asset_path(exe_dir, "src/win/bt_watcher.ps1");

#ifdef _WIN32
  {
    std::error_code ec;
    if (!fs::exists(fs::path(ui_dir) / "index.html", ec)) {
      std::string msg =
          "LIN4CRE Audio Studio could not find its UI assets folder ('ui\\index.html').\n\n"
          "If you opened AudioStudio.exe directly inside a ZIP archive, Windows only unpacked the .exe.\n"
          "Please run the Windows Installer (LIN4CRE-AudioStudio-Setup.exe) or extract the entire ZIP folder before launching.";
      if (!headless && !verify_windows) {
        std::wstring wmsg = ytl::utf8_to_wide(msg);
        MessageBoxW(nullptr, wmsg.c_str(), L"LIN4CRE Audio Studio - Missing Assets", MB_ICONERROR | MB_OK);
      } else {
        std::cerr << msg << "\n";
      }
      if (single_instance) CloseHandle(single_instance);
      return 1;
    }
  }
#endif

  studio::library::MusicLibrary library(data_dir, catalog_path);
  library.load();

#ifdef _WIN32
  const char* appdata = std::getenv("LOCALAPPDATA");
  if (appdata && *appdata) {
    library.migrate_legacy_data_if_needed(
        (fs::path(appdata) / "YoutubeLyrics").string(),
        (fs::path(appdata) / "LIN4CRE" / "DualAudioSynchronizer" / "settings.ini").string());
  }
#endif

  auto settings = library.get_settings();

  studio::audio::AudioEngine engine;
  engine.set_master_volume(settings.master_volume, false);
  engine.set_follow_windows_default(settings.follow_windows_default);

#ifdef _WIN32
  studio::audio::WasapiBackend wasapi(engine, bt_watcher_path);
  auto devs = wasapi.enumerate_devices();
  std::string primary_id;
  if (settings.follow_windows_default) {
    for (const auto& d : devs) {
      if (d.is_default_render && !d.is_capture) { primary_id = d.id; break; }
    }
  } else {
    primary_id = settings.primary_device_id;
  }
  if (primary_id.empty()) {
    for (const auto& d : devs) {
      if (d.is_default_render && !d.is_capture) { primary_id = d.id; break; }
    }
  }
  for (const auto& d : devs) {
    if (d.is_capture) continue;
    studio::audio::OutputEndpointConfig cfg;
    cfg.id = d.id;
    cfg.name = d.name;
    cfg.is_primary = (d.id == primary_id);
    cfg.enabled = d.is_active && (d.id == primary_id);
    cfg.is_bluetooth = d.is_bluetooth;
    cfg.is_hands_free = d.is_hands_free;
    cfg.bt_profile_label = d.bt_profile_label;
    cfg.container_id = d.container_id;
    cfg.aep_id = d.aep_id;
    cfg.is_connected = d.is_active;
    cfg.bluetooth_latency_ms = 0.0;
    cfg.bt_latency_source = "none";
    cfg.dsp.bypass = true;  // Natural sound default!
    cfg.dsp.clarity = studio::audio::ClarityPreset::Off;
    for (const auto& saved : settings.endpoints) {
      if (saved.id == d.id) {
        cfg.enabled = saved.enabled;
        cfg.bluetooth_latency_ms = saved.bluetooth_latency_ms;
        cfg.bt_latency_source = (saved.bluetooth_latency_ms > 0.0) ? "user" : "none";
        cfg.user_offset_ms = saved.user_offset_ms;
        cfg.dsp.volume = saved.volume;
        cfg.dsp.muted = saved.muted;
        cfg.dsp.channel_mode = static_cast<studio::audio::ChannelMode>(std::clamp(saved.channel_mode, 0, 3));
        cfg.dsp.clarity = static_cast<studio::audio::ClarityPreset>(std::clamp(saved.clarity_preset, 0, 2));
        cfg.dsp.bypass = saved.bypass;
        cfg.dsp.soft_limiter = saved.soft_limiter;
        break;
      }
    }
    if (cfg.is_bluetooth) {
      studio::library::restore_bt_latency(settings, cfg.container_id, cfg.aep_id, cfg.name,
                                          cfg.bluetooth_latency_ms, cfg.user_offset_ms,
                                          cfg.bt_latency_source);
    }
    if (settings.hfp_auto_guard && cfg.is_hands_free && cfg.enabled && !cfg.is_primary) {
      bool has_stereo_sibling = false;
      for (const auto& other : devs) {
        if (!other.is_capture && !other.is_hands_free && other.is_active &&
            !other.container_id.empty() && other.container_id == cfg.container_id) {
          has_stereo_sibling = true;
          break;
        }
      }
      if (has_stereo_sibling) cfg.enabled = false;
    }
    engine.upsert_endpoint_config(cfg);
  }
  if (!primary_id.empty()) engine.set_primary_device(primary_id);
  wasapi.start();
#endif

  studio::win::DesktopLyricsManager desktop(engine, library, smtc_path);
  desktop.start();

  std::string app_version = read_trimmed_file_or(find_asset_path(exe_dir, "VERSION"), "1.0.0-dev");
  std::string app_channel = read_trimmed_file_or(find_asset_path(exe_dir, "RELEASE_CHANNEL"), "development");
  studio::updater::UpdateManager updater(app_version, app_channel, exe_dir);
  updater.set_preferences(settings.auto_check_updates, settings.auto_install_updates,
                          settings.include_prerelease_updates);
  updater.set_shutdown_callback([]() {
    g_quit.store(true);
#ifdef _WIN32
    HWND h = g_tray_hwnd.load();
    if (h) PostMessageW(h, WM_CLOSE, 0, 0);
#endif
  });

  studio::server::DesktopLyricsBridge bridge;
  bridge.get_context = [&desktop]() { return desktop.get_context(); };
  bridge.get_active_lyrics = [&desktop]() { return desktop.get_active_lyrics(); };
  bridge.get_active_offset_ms = [&desktop]() { return desktop.get_active_offset_ms(); };
  bridge.get_effective_pos_ms = [&desktop]() {
    return desktop.get_display_snapshot(studio::win::DesktopLyricsManager::steady_now_ms()).effective_pos_ms;
  };
  bridge.adjust_active_offset_ms = [&desktop](int delta_ms) {
    return desktop.adjust_active_offset_ms(delta_ms);
  };
  bridge.set_studio_track = [&desktop](const std::string& id, const std::string& title,
                                       const std::string& artist, const ytl::Lyrics& lyr, int off) {
    desktop.set_studio_track(id, title, artist, lyr, off);
  };
  bridge.apply_settings = [&desktop, &updater](const studio::library::StudioSettings& s) {
    desktop.apply_settings(s);
    updater.set_preferences(s.auto_check_updates, s.auto_install_updates, s.include_prerelease_updates);
  };
  bridge.retry_desktop_attach = [&desktop]() { desktop.retry_attach(); };
  bridge.get_update_status_json = [&updater]() { return updater.status_json(); };
  bridge.trigger_update_check = [&updater, &library]() {
    return updater.check_now(library.get_settings().auto_install_updates);
  };
  bridge.trigger_update_install = [&updater]() { return updater.download_and_install(); };
  bridge.trigger_update_cancel = [&updater]() { updater.cancel(); };
#ifdef _WIN32
  bridge.refresh_audio_endpoints = [&wasapi]() { wasapi.refresh_devices_async(); };
  bridge.enumerate_devices = [&wasapi]() { return wasapi.enumerate_devices(); };
  bridge.get_bluetooth_snapshot = [&wasapi]() { return wasapi.bluetooth_snapshot(); };
#endif

  studio::server::StudioServer server(engine, library, ui_dir, bridge);
  if (!server.start(preferred_port)) {
    std::string err = "Failed to start local StudioServer on 127.0.0.1: " + server.last_error();
    std::cerr << err << "\n";
#ifdef _WIN32
    if (!headless && !verify_windows) {
      std::wstring werr = ytl::utf8_to_wide(err);
      MessageBoxW(nullptr, werr.c_str(), L"LIN4CRE Audio Studio - Startup Error", MB_ICONERROR | MB_OK);
    }
    wasapi.stop();
    if (single_instance) CloseHandle(single_instance);
#endif
    desktop.stop();
    return 1;
  }

  std::cout << "LIN4CRE Audio Studio running at " << server.authorized_ui_url() << std::endl;

#ifdef _WIN32
  if (verify_windows) {
    // Allow WASAPI threads, DesktopLyrics Progman/WorkerW, and bt_watcher initial enumeration to settle
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    for (int wait_i = 0; wait_i < 30; ++wait_i) {
      if (wasapi.bluetooth_snapshot().initial_enumeration_complete) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    if (with_chime) {
      engine.trigger_sync_test_tone();
      std::this_thread::sleep_for(std::chrono::milliseconds(1800));
    }

    auto diag = engine.get_diagnostics();
    auto bt_snap = wasapi.bluetooth_snapshot();
    bool wasapi_com_ok = wasapi.enumeration_ok();
    auto lyr = desktop.get_context();
    auto ai = studio::copilot::probe_local_ai(library.get_settings());

    int active_render_count = 0;
    int inactive_render_count = 0;
    int active_capture_count = 0;
    int active_bt_render_count = 0;
    for (const auto& d : devs) {
      if (d.is_capture) {
        if (d.is_active) ++active_capture_count;
      } else {
        if (d.is_active) {
          ++active_render_count;
          if (d.is_bluetooth) ++active_bt_render_count;
        } else {
          ++inactive_render_count;
        }
      }
    }

    int bt_connected_count = 0;
    int bt_paired_disconnected_count = 0;
    for (const auto& p : bt_snap.peripherals) {
      if (p.kind == studio::audio::BluetoothDeviceKind::NonAudioPeripheral) continue;
      if (p.link_state == studio::audio::BluetoothLinkState::Connected) ++bt_connected_count;
      else if (p.link_state == studio::audio::BluetoothLinkState::PairedDisconnected) ++bt_paired_disconnected_count;
    }

    const char* server_st = (server.port() > 0) ? "PASS" : "FAIL";
    const char* wasapi_com_st = wasapi_com_ok ? "PASS" : "FAIL";
    const char* enum_st = !wasapi_com_ok ? "FAIL" : (active_render_count > 0 ? "PASS" : "UNAVAILABLE");
    const char* cap_enum_st = !wasapi_com_ok ? "FAIL" : (active_capture_count > 0 ? "PASS" : "UNAVAILABLE");
    const char* bt_radio_st = (bt_snap.adapter_state == studio::audio::BluetoothAdapterState::Enabled)
                                ? "PASS"
                                : "UNAVAILABLE";
    const char* bt_watcher_st = bt_snap.watcher_running
                                  ? "PASS"
                                  : (bt_watcher_path.empty() ? "UNAVAILABLE" : "FAIL");
    const char* desktop_st = (lyr.desktop_phase == "attached") ? "PASS"
                           : ((lyr.desktop_phase == "unavailable" || lyr.desktop_phase == "failed")
                                  ? "UNAVAILABLE"
                                  : "FAIL");
    const char* ollama_st = ai.ollama_reachable ? "PASS" : "UNAVAILABLE";
    const char* llama_st = ai.llama_cpp_reachable ? "PASS" : "UNAVAILABLE";
    const char* sapi_st = ai.speech_available ? "PASS" : "UNAVAILABLE";

    std::ostringstream rep;
    rep << "LIN4CRE Audio Studio - Windows Hardware Probe Snapshot\n"
        << "=======================================================\n"
        << "[Automated Probes - NOT a substitute for audible human/acoustic W1-W7 tests]\n"
        << "  localhost_http_server       : " << server_st << " (" << server.base_url() << ")\n"
        << "  wasapi_enumeration_com      : " << wasapi_com_st << "\n"
        << "  wasapi_render_availability  : " << enum_st << " (" << active_render_count
        << " active render, " << inactive_render_count << " inactive render, "
        << active_bt_render_count << " active Bluetooth)\n"
        << "  wasapi_capture_availability : " << cap_enum_st << " (" << active_capture_count << " active microphones)\n"
        << "  bluetooth_radio_availability: " << bt_radio_st << " ("
        << studio::audio::adapter_state_name(bt_snap.adapter_state) << "; "
        << bt_connected_count << " connected, " << bt_paired_disconnected_count << " paired-disconnected audio AEP)\n"
        << "  bt_watcher_service          : " << bt_watcher_st << " (running="
        << (bt_snap.watcher_running ? "true" : "false") << ", initial_enum_complete="
        << (bt_snap.initial_enumeration_complete ? "true" : "false") << ")\n"
        << "  desktop_wallpaper_workerw   : " << desktop_st << " (" << lyr.desktop_phase << ": " << lyr.desktop_detail << ")\n"
        << "  local_ollama_probe          : " << ollama_st << " (" << ai.ollama_endpoint << ")\n"
        << "  local_llama_cpp_probe       : " << llama_st << " (" << ai.llama_cpp_endpoint << ")\n"
        << "  windows_sapi_probe          : " << sapi_st << "\n"
        << "[Audio & Interactive Checks W1-W7]\n"
        << "  W1_multi_speaker_sync     : NOT TESTED (requires physical listening/mic test)\n"
        << "  W2_mixed_sample_rates     : NOT TESTED\n"
        << "  W3_bt_sleep_recovery      : NOT TESTED\n"
        << "  W4_smtc_media_detection   : NOT TESTED\n"
        << "  W5_desktop_lyrics_visual  : NOT TESTED\n"
        << "  W6_karaoke_mic_recording  : NOT TESTED\n"
        << "  W7_local_ai_copilot       : NOT TESTED\n"
        << "Primary Device: " << (diag.primary_device_name.empty() ? "None" : diag.primary_device_name)
        << " (" << diag.primary_format.sample_rate << " Hz, "
        << studio::audio::sample_format_name(diag.primary_format.format) << ", "
        << diag.primary_format.channels << " ch, drift=" << diag.primary_drift_ppm << " ppm)\n"
        << "Engine Errors: " << diag.engine_errors;
    if (!diag.last_engine_error.empty()) rep << " [" << diag.last_engine_error << "]";
    rep << "\n";
    for (const auto& ep : diag.endpoints) {
      rep << "  - Endpoint [" << ep.name << "]: state=" << studio::audio::endpoint_state_name(ep.state)
          << ", enabled=" << (ep.enabled ? "yes" : "no")
          << ", bt=" << (ep.is_bluetooth ? "yes" : "no")
          << ", sr=" << ep.format.sample_rate
          << ", fmt=" << studio::audio::sample_format_name(ep.format.format)
          << ", underruns=" << ep.underruns
          << ", lat=" << ep.latency.endpoint_latency_ms << " ms\n";
    }

    std::ostringstream jrep;
    jrep << "{\n"
         << "  \"tool\": \"AudioStudio --verify-windows\",\n"
         << "  \"note\": \"Device enumeration and server startup do NOT verify audible audio output or manual W1-W7 acceptance. Missing runner hardware is reported as UNAVAILABLE, not PASS.\",\n"
         << "  \"chime_triggered\": " << (with_chime ? "true" : "false") << ",\n"
         << "  \"counts\": {\n"
         << "    \"active_render\": " << active_render_count << ",\n"
         << "    \"inactive_render\": " << inactive_render_count << ",\n"
         << "    \"active_capture\": " << active_capture_count << ",\n"
         << "    \"active_bluetooth_render\": " << active_bt_render_count << ",\n"
         << "    \"bt_connected_peripherals\": " << bt_connected_count << ",\n"
         << "    \"bt_paired_disconnected_peripherals\": " << bt_paired_disconnected_count << ",\n"
         << "    \"engine_errors\": " << diag.engine_errors << "\n"
         << "  },\n"
         << "  \"bluetooth\": {\n"
         << "    \"adapter_state\": \"" << studio::audio::adapter_state_name(bt_snap.adapter_state) << "\",\n"
         << "    \"watcher_running\": " << (bt_snap.watcher_running ? "true" : "false") << ",\n"
         << "    \"initial_enumeration_complete\": " << (bt_snap.initial_enumeration_complete ? "true" : "false") << "\n"
         << "  },\n"
         << "  \"probes\": {\n"
         << "    \"localhost_http_server\": \"" << server_st << "\",\n"
         << "    \"wasapi_enumeration_com\": \"" << wasapi_com_st << "\",\n"
         << "    \"wasapi_render_availability\": \"" << enum_st << "\",\n"
         << "    \"wasapi_capture_availability\": \"" << cap_enum_st << "\",\n"
         << "    \"bluetooth_radio_availability\": \"" << bt_radio_st << "\",\n"
         << "    \"bt_watcher_service\": \"" << bt_watcher_st << "\",\n"
         << "    \"desktop_wallpaper_workerw\": \"" << desktop_st << "\",\n"
         << "    \"local_ollama_probe\": \"" << ollama_st << "\",\n"
         << "    \"local_llama_cpp_probe\": \"" << llama_st << "\",\n"
         << "    \"windows_sapi_probe\": \"" << sapi_st << "\"\n"
         << "  },\n"
         << "  \"manual_checks\": {\n"
         << "    \"W1_multi_speaker_sync\": \"NOT TESTED\",\n"
         << "    \"W2_mixed_sample_rates\": \"NOT TESTED\",\n"
         << "    \"W3_bt_sleep_recovery\": \"NOT TESTED\",\n"
         << "    \"W4_smtc_media_detection\": \"NOT TESTED\",\n"
         << "    \"W5_desktop_lyrics_visual\": \"NOT TESTED\",\n"
         << "    \"W6_karaoke_mic_recording\": \"NOT TESTED\",\n"
         << "    \"W7_local_ai_copilot\": \"NOT TESTED\"\n"
         << "  }\n"
         << "}\n";

    std::cout << rep.str() << std::endl;
    if (!report_path.empty()) {
      std::ofstream rf(report_path, std::ios::binary | std::ios::trunc);
      if (rf) rf << rep.str();
      std::ofstream jf(report_path + ".json", std::ios::binary | std::ios::trunc);
      if (jf) jf << jrep.str();
    }

    int exit_code = (server.port() > 0 && wasapi_com_ok && diag.engine_errors == 0) ? 0 : 1;
    server.stop();
    desktop.stop();
    wasapi.stop();
    if (single_instance) CloseHandle(single_instance);
    library.save();
    return exit_code;
  }

  if (!headless) {
    TrayState tray{};
    tray.engine = &engine;
    tray.wasapi = &wasapi;
    tray.desktop = &desktop;
    tray.updater = &updater;
    tray.ui_url = server.authorized_ui_url();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = tray_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LIN4CRE_AudioStudio_TrayHost";
    RegisterClassExW(&wc);

    // Must be a hidden top-level window (NOT HWND_MESSAGE) so top-level broadcasts
    // WM_DEVICECHANGE and WM_POWERBROADCAST deliver reliably on Windows 10/11!
    HWND tray_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     wc.lpszClassName, L"LIN4CRE Audio Studio",
                                     WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    g_tray_hwnd.store(tray_hwnd);
    HDEVNOTIFY dev_notify_audio = nullptr;
    HDEVNOTIFY dev_notify_bth = nullptr;
    if (tray_hwnd) {
      SetWindowLongPtrW(tray_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&tray));
      tray.nid.cbSize = sizeof(tray.nid);
      tray.nid.hWnd = tray_hwnd;
      tray.nid.uID = 1;
      tray.nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
      tray.nid.uCallbackMessage = WM_TRAYICON;
      tray.nid.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
      if (!tray.nid.hIcon) tray.nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
      lstrcpynW(tray.nid.szTip, L"LIN4CRE Audio Studio", ARRAYSIZE(tray.nid.szTip));
      Shell_NotifyIconW(NIM_ADD, &tray.nid);

      static const GUID kAudioIface = {0x6994ad04, 0x93ef, 0x11d0, {0xa3, 0xcc, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}};
      static const GUID kBthPortIface = {0x0850302a, 0xb344, 0x4fda, {0x9b, 0xe9, 0x90, 0x57, 0x6b, 0x8d, 0x46, 0xf0}};
      DEV_BROADCAST_DEVICEINTERFACE_W dbi{};
      dbi.dbcc_size = sizeof(dbi);
      dbi.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
      dbi.dbcc_classguid = kAudioIface;
      dev_notify_audio = RegisterDeviceNotificationW(tray_hwnd, &dbi, DEVICE_NOTIFY_WINDOW_HANDLE);
      dbi.dbcc_classguid = kBthPortIface;
      dev_notify_bth = RegisterDeviceNotificationW(tray_hwnd, &dbi, DEVICE_NOTIFY_WINDOW_HANDLE);
    }

    launch_studio_window(server.authorized_ui_url());

    if (settings.auto_check_updates) {
      updater.check_now(settings.auto_install_updates);
    }

    MSG msg;
    while (!g_quit.load() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    updater.cancel();
    g_tray_hwnd.store(nullptr);
    if (dev_notify_audio) UnregisterDeviceNotification(dev_notify_audio);
    if (dev_notify_bth) UnregisterDeviceNotification(dev_notify_bth);
    if (tray_hwnd) {
      Shell_NotifyIconW(NIM_DELETE, &tray.nid);
      DestroyWindow(tray_hwnd);
    }
  } else {
    while (!g_quit.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
#else
  while (!g_quit.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
#endif

  server.stop();
  desktop.stop();
#ifdef _WIN32
  wasapi.stop();
  if (single_instance) CloseHandle(single_instance);
#endif
  library.save();
  return 0;
}
