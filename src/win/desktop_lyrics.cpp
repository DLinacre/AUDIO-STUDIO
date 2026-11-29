#include "desktop_lyrics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objidl.h>
#include <winhttp.h>
#include <gdiplus.h>
#endif

namespace studio::win {

int64_t DesktopLyricsManager::steady_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

DesktopLyricsManager::DesktopLyricsManager(studio::audio::AudioEngine& engine,
                                           studio::library::MusicLibrary& library,
                                           const std::string& smtc_script_path)
    : engine_(engine), library_(library), smtc_script_path_(smtc_script_path) {
  settings_ = library_.get_settings();
  context_.lyrics_state = "idle";
  context_.desktop_phase = "unstarted";
}

DesktopLyricsManager::~DesktopLyricsManager() {
  stop();
}

void DesktopLyricsManager::apply_settings(const studio::library::StudioSettings& s) {
  std::lock_guard<std::mutex> lock(mu_);
  settings_ = s;
}

void DesktopLyricsManager::retry_attach() {
  std::lock_guard<std::mutex> lock(mu_);
  retry_requested_ = true;
}

void DesktopLyricsManager::set_studio_track(const std::string& track_id,
                                            const std::string& title,
                                            const std::string& artist,
                                            const ytl::Lyrics& lyrics,
                                            int track_offset_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  studio_track_active_ = true;
  studio_track_id_ = track_id;
  studio_pref_key_ = ytl::track_preference_key(ytl::TrackInfo{title, artist, "", 0.0, title});
  studio_track_offset_ms_ = track_offset_ms;
  context_.track_title = title;
  context_.track_artist = artist;
  active_lyrics_ = lyrics;
  if (!lyrics.lines.empty()) {
    context_.lyrics_state = "ready";
    context_.lyrics_source = lyrics.synced ? "studio_lrc" : "studio_plain";
    context_.lyrics_synced = lyrics.synced;
  } else {
    context_.lyrics_state = "not_found";
    context_.lyrics_source = "none";
    context_.lyrics_synced = false;
  }
}

void DesktopLyricsManager::clear_studio_track() {
  std::lock_guard<std::mutex> lock(mu_);
  studio_track_active_ = false;
  studio_track_id_.clear();
  studio_pref_key_.clear();
  studio_track_offset_ms_ = 0;
  if (!ext_active_) {
    active_lyrics_ = ytl::Lyrics{};
    context_.track_title.clear();
    context_.track_artist.clear();
    context_.lyrics_state = "idle";
    context_.lyrics_source = "none";
    context_.lyrics_synced = false;
  }
}

bool DesktopLyricsManager::process_smtc_json(const std::string& json_line,
                                             int64_t now_mono_ms,
                                             ytl::TrackInfo* fetch_track_out) {
  ytl::JValue j;
  std::string trimmed = ytl::trim(json_line);
  if (trimmed.empty() || !ytl::json_parse(trimmed, j) || !j.is_object()) {
    return false;
  }

  std::string status = ytl::to_lower_ascii(j.get_str("status", "none"));
  std::string title = j.get_str("title");
  std::string artist = j.get_str("artist");
  std::string album = j.get_str("album");
  double pos_s = j.get_num("pos", 0.0);
  double dur_s = j.get_num("dur", 0.0);
  int64_t upd_ms = static_cast<int64_t>(j.get_num("upd", 0.0));
  bool stale = j.get_num("stale", 0.0) >= 0.5;

  // Missing session / stopped / empty track: clear stale external track & lyrics cleanly.
  if (status == "none" || status == "stopped" || status == "closed" || title.empty()) {
    std::lock_guard<std::mutex> lock(mu_);
    ext_active_ = false;
    ext_playing_ = false;
    ext_stale_ = false;
    ext_status_ = status.empty() ? "none" : status;
    ext_track_key_.clear();
    ext_pref_key_.clear();
    ext_anchor_pos_ms_ = 0;
    ext_anchor_at_ms_ = now_mono_ms;
    ext_dur_ms_ = 0;
    ext_track_offset_ms_ = 0;
    if (!studio_track_active_) {
      active_lyrics_ = ytl::Lyrics{};
      context_.track_title.clear();
      context_.track_artist.clear();
      context_.lyrics_state = "idle";
      context_.lyrics_source = "none";
      context_.lyrics_synced = false;
    }
    return false;
  }

  auto tr = ytl::clean_track(ytl::TrackInfo{title, artist, album, dur_s, title}, false);
  std::string key = ytl::track_key(tr);
  std::string pref_key = ytl::track_preference_key(tr);

  bool need_fetch = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (settings_.media_follow_mode == "studio_player") {
      return false;
    }
    if (settings_.media_follow_mode == "auto" && studio_track_active_ &&
        engine_.mode() == studio::audio::EngineMode::StudioTransport &&
        engine_.get_diagnostics().transport_playing) {
      return false;
    }

    bool track_changed = (!ext_active_ || key != ext_track_key_);
    if (track_changed) {
      // Immediately clear previous track's lyrics so old words never linger on track change.
      studio_track_active_ = false;
      studio_track_id_.clear();
      studio_pref_key_.clear();
      ext_active_ = true;
      ext_track_key_ = key;
      ext_pref_key_ = pref_key;
      ext_track_offset_ms_ = library_.get_track_offset_ms(pref_key);
      active_lyrics_ = ytl::Lyrics{};
      context_.track_title = tr.title;
      context_.track_artist = tr.artist;
      context_.lyrics_state = "searching";
      context_.lyrics_source = "none";
      context_.lyrics_synced = false;
      need_fetch = true;
    }

    ext_status_ = status;
    ext_stale_ = stale;
    ext_dur_ms_ = dur_s > 0.0 ? static_cast<int64_t>(std::llround(dur_s * 1000.0)) : 0;
    ext_anchor_pos_ms_ = pos_s >= 0.0 ? static_cast<int64_t>(std::llround(pos_s * 1000.0)) : 0;
    ext_anchor_at_ms_ = now_mono_ms;
    // Never invent forward playback when paused, buffering ("changing"), stale, or missing timeline LastUpdatedTime (`upd == 0`).
    ext_playing_ = (status == "playing") && !stale && (upd_ms > 0);
  }

  if (need_fetch && fetch_track_out) {
    *fetch_track_out = tr;
  }
  return need_fetch;
}

void DesktopLyricsManager::set_external_lyrics_result(const std::string& track_key,
                                                      const std::string& lyrics_state,
                                                      const ytl::Lyrics& lyrics) {
  std::lock_guard<std::mutex> lock(mu_);
  if (studio_track_active_ || !ext_active_ || ext_track_key_ != track_key) {
    return;  // Track changed while network request was in flight; discard stale result.
  }
  if (lyrics_state == "ready" && !lyrics.empty()) {
    active_lyrics_ = lyrics;
    context_.lyrics_state = "ready";
    context_.lyrics_source = lyrics.source.empty() ? "lrclib" : lyrics.source;
    context_.lyrics_synced = lyrics.synced;
  } else {
    active_lyrics_ = ytl::Lyrics{};
    context_.lyrics_state = lyrics_state;
    context_.lyrics_source = "none";
    context_.lyrics_synced = false;
  }
}

int DesktopLyricsManager::adjust_active_offset_ms(int delta_ms) {
  std::string pref_key;
  int next_off = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    pref_key = studio_track_active_ ? studio_pref_key_ : ext_pref_key_;
    int cur = pref_key.empty()
                  ? (studio_track_active_ ? studio_track_offset_ms_ : ext_track_offset_ms_)
                  : library_.get_track_offset_ms(pref_key);
    next_off = std::clamp(cur + delta_ms, -60000, 60000);
    if (studio_track_active_) studio_track_offset_ms_ = next_off;
    if (ext_active_) ext_track_offset_ms_ = next_off;
  }
  if (!pref_key.empty()) {
    library_.set_track_offset_ms(pref_key, next_off);
  }
  return next_off;
}

LyricDisplaySnapshot DesktopLyricsManager::get_display_snapshot(int64_t now_mono_ms) const {
  LyricDisplaySnapshot snap;
  auto diag = engine_.get_diagnostics();

  std::lock_guard<std::mutex> lock(mu_);
  snap.lyrics = active_lyrics_;
  snap.context = context_;
  snap.global_offset_ms = settings_.global_sync_offset_ms;
  snap.synced = active_lyrics_.synced;

  bool use_studio = studio_track_active_ ||
                    settings_.media_follow_mode == "studio_player" ||
                    (diag.mode == studio::audio::EngineMode::StudioTransport && diag.transport_loaded);

  if (use_studio && studio_track_active_) {
    snap.active = true;
    snap.from_studio_transport = true;
    snap.playing = diag.transport_playing;
    snap.playback_status = diag.transport_playing ? "playing" : "paused";
    snap.track_offset_ms = studio_track_offset_ms_;
    snap.track_pref_key = studio_pref_key_;
    snap.effective_pos_ms = static_cast<int64_t>(std::llround(diag.transport_pos_ms)) +
                            settings_.global_sync_offset_ms + studio_track_offset_ms_;
  } else if (ext_active_) {
    snap.active = true;
    snap.from_studio_transport = false;
    snap.playing = ext_playing_;
    snap.stale = ext_stale_;
    snap.playback_status = ext_status_;
    snap.track_offset_ms = ext_track_offset_ms_;
    snap.track_pref_key = ext_pref_key_;
    int64_t base_pos_ms = ytl::interpolate_pos(ext_anchor_pos_ms_, ext_anchor_at_ms_, now_mono_ms,
                                               ext_playing_, ext_dur_ms_);
    snap.effective_pos_ms = base_pos_ms + settings_.global_sync_offset_ms + ext_track_offset_ms_;
  } else {
    snap.active = false;
    snap.effective_pos_ms = 0;
  }

  // Only advance active_index for genuinely synced lyrics! Untimed lyrics keep active_index = -1.
  if (snap.active && snap.synced && !snap.lyrics.lines.empty()) {
    int idx = -1;
    for (int i = 0; i < static_cast<int>(snap.lyrics.lines.size()); ++i) {
      if (snap.lyrics.lines[static_cast<size_t>(i)].t_ms <= snap.effective_pos_ms) idx = i;
      else break;
    }
    snap.active_index = idx;
  } else {
    snap.active_index = -1;
  }
  return snap;
}

studio::copilot::LyricsContextInfo DesktopLyricsManager::get_context() const {
  std::lock_guard<std::mutex> lock(mu_);
  return context_;
}

ytl::Lyrics DesktopLyricsManager::get_active_lyrics() const {
  std::lock_guard<std::mutex> lock(mu_);
  return active_lyrics_;
}

int DesktopLyricsManager::get_active_offset_ms() const {
  std::lock_guard<std::mutex> lock(mu_);
  return studio_track_active_ ? studio_track_offset_ms_ : ext_track_offset_ms_;
}

#ifndef _WIN32

void DesktopLyricsManager::start() {
  std::lock_guard<std::mutex> lock(mu_);
  running_.store(true);
  context_.desktop_phase = "unavailable";
  context_.desktop_detail = "Windows desktop wallpaper overlay requires Windows DWM/Progman.";
}

void DesktopLyricsManager::stop() {
  running_.store(false);
}

#else

namespace {

struct DesktopTarget {
  HWND parent = nullptr;
  bool is_desktop = false;
  std::string phase;
  std::string detail;
};

struct ShellSearch {
  HWND progman = nullptr;
  HWND defview = nullptr;
  HWND workerw = nullptr;
};

BOOL CALLBACK find_shell_cb(HWND hw, LPARAM lp) {
  auto* s = reinterpret_cast<ShellSearch*>(lp);
  if (FindWindowExW(hw, nullptr, L"SHELLDLL_DefView", nullptr)) {
    s->defview = FindWindowExW(hw, nullptr, L"SHELLDLL_DefView", nullptr);
    s->workerw = FindWindowExW(nullptr, hw, L"WorkerW", nullptr);
    return FALSE;
  }
  return TRUE;
}

DesktopTarget discover_desktop_parent() {
  DesktopTarget t;
  HWND progman = FindWindowW(L"Progman", nullptr);
  if (!progman) {
    t.phase = "unavailable";
    t.detail = "Progman window not found (headless/non-interactive session or Explorer shell inactive).";
    return t;
  }
  // Trigger Windows 10/11 WorkerW behind icons
  DWORD_PTR res = 0;
  SendMessageTimeoutW(progman, 0x052C, 0xD, 0, SMTO_NORMAL, 800, &res);

  ShellSearch s{};
  s.progman = progman;
  s.defview = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
  if (!s.defview) {
    EnumWindows(find_shell_cb, reinterpret_cast<LPARAM>(&s));
  } else {
    // Win11 24H2+ places WorkerW as a child of Progman behind SHELLDLL_DefView
    HWND child = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
    if (child) s.workerw = child;
  }

  if (s.workerw && IsWindow(s.workerw)) {
    t.parent = s.workerw;
    t.is_desktop = true;
    t.phase = "attached";
    t.detail = "Attached cleanly to WorkerW wallpaper layer behind desktop icons.";
    return t;
  }

  // Honest failure — NEVER silently substitute a normal app window!
  t.phase = "failed";
  t.detail = "WorkerW wallpaper host layer unavailable on this Windows build/theme; refusing opaque fallback.";
  return t;
}

struct ThemeColors {
  Gdiplus::Color primary;
  Gdiplus::Color next;
  Gdiplus::Color track;
};

ThemeColors theme_palette(int idx) {
  switch (idx) {
    case 1:  // Cool Ice
      return {Gdiplus::Color(255, 224, 247, 255), Gdiplus::Color(165, 160, 210, 235), Gdiplus::Color(150, 120, 200, 230)};
    case 2:  // Sunset Gold
      return {Gdiplus::Color(255, 255, 232, 180), Gdiplus::Color(165, 240, 180, 120), Gdiplus::Color(150, 220, 160, 100)};
    default: // Warm White
      return {Gdiplus::Color(255, 255, 252, 245), Gdiplus::Color(160, 215, 215, 225), Gdiplus::Color(140, 190, 200, 215)};
  }
}

std::string url_encode_win(const std::string& s) {
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out += "%20";
    } else {
      out.push_back('%');
      out.push_back(hex[(c >> 4) & 0xF]);
      out.push_back(hex[c & 0xF]);
    }
  }
  return out;
}

std::string winhttp_get_https(const std::string& host,
                              const std::string& path_query,
                              int* status_out,
                              std::string* retry_after_out) {
  if (status_out) *status_out = 0;
  if (retry_after_out) retry_after_out->clear();
  HINTERNET sess = WinHttpOpen(L"LIN4CRE-AudioStudio/1.0 (https://github.com/LIN4CRE)",
                               WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!sess) return {};
  WinHttpSetTimeouts(sess, 6000, 6000, 6000, 10000);
  HINTERNET conn = WinHttpConnect(sess, ytl::utf8_to_wide(host).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
  if (!conn) { WinHttpCloseHandle(sess); return {}; }
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", ytl::utf8_to_wide(path_query).c_str(),
                                     nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     WINHTTP_FLAG_SECURE);
  if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(sess); return {}; }
  std::string out;
  if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(req, nullptr)) {
    DWORD st = 0, st_len = sizeof(st);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &st, &st_len, WINHTTP_NO_HEADER_INDEX)) {
      if (status_out) *status_out = static_cast<int>(st);
    }
    wchar_t ra[64]{};
    DWORD ra_len = sizeof(ra);
    if (retry_after_out && WinHttpQueryHeaders(req, WINHTTP_QUERY_RETRY_AFTER,
                                               WINHTTP_HEADER_NAME_BY_INDEX, ra, &ra_len, WINHTTP_NO_HEADER_INDEX)) {
      *retry_after_out = ytl::wide_to_utf8(ra);
    }
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0 && out.size() < (1u << 20)) {
      std::string chunk(avail, '\0');
      DWORD got = 0;
      if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0) break;
      chunk.resize(got);
      out += chunk;
    }
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  WinHttpCloseHandle(sess);
  return out;
}

}  // namespace

void DesktopLyricsManager::start() {
  bool expected = false;
  if (!running_.compare_exchange_strong(expected, true)) return;
  render_thread_ = std::thread(&DesktopLyricsManager::thread_main, this);
  smtc_thread_ = std::thread(&DesktopLyricsManager::smtc_loop, this);
}

void DesktopLyricsManager::terminate_smtc_child() {
  std::lock_guard<std::mutex> lock(proc_mu_);
  if (smtc_process_handle_) {
    TerminateProcess(static_cast<HANDLE>(smtc_process_handle_), 0);
  }
  if (smtc_pipe_handle_) {
    CloseHandle(static_cast<HANDLE>(smtc_pipe_handle_));
    smtc_pipe_handle_ = nullptr;
  }
}

void DesktopLyricsManager::stop() {
  if (!running_.exchange(false)) return;
  terminate_smtc_child();
  if (render_thread_.joinable()) render_thread_.join();
  if (smtc_thread_.joinable()) smtc_thread_.join();
}

void DesktopLyricsManager::smtc_loop() {
  ytl::LrclibRateLimiter rl;
  while (running_.load()) {
    if (smtc_script_path_.empty()) {
      for (int i = 0; i < 10 && running_.load(); ++i) Sleep(100);
      continue;
    }
    DWORD self_pid = GetCurrentProcessId();
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" +
                       ytl::utf8_to_wide(smtc_script_path_) + L"\" -ParentPid " +
                       std::to_wstring(self_pid);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE r_pipe = nullptr, w_pipe = nullptr;
    if (!CreatePipe(&r_pipe, &w_pipe, &sa, 0)) { Sleep(1000); continue; }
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
      for (int i = 0; i < 15 && running_.load(); ++i) Sleep(100);
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(proc_mu_);
      smtc_process_handle_ = pi.hProcess;
      smtc_pipe_handle_ = r_pipe;
    }

    std::string buf_acc;
    char buf[4096];
    DWORD got = 0;
    while (running_.load()) {
      HANDLE cur_pipe = nullptr;
      {
        std::lock_guard<std::mutex> lock(proc_mu_);
        cur_pipe = static_cast<HANDLE>(smtc_pipe_handle_);
      }
      if (!cur_pipe || !ReadFile(cur_pipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
      if (!running_.load()) break;
      buf_acc.append(buf, got);
      size_t nl = std::string::npos;
      while ((nl = buf_acc.find('\n')) != std::string::npos) {
        std::string line = ytl::trim(buf_acc.substr(0, nl));
        buf_acc.erase(0, nl + 1);
        ytl::TrackInfo fetch_tr;
        if (process_smtc_json(line, steady_now_ms(), &fetch_tr)) {
          std::string key = ytl::track_key(fetch_tr);
          int64_t now_ms = steady_now_ms();
          if (!rl.allow_request(now_ms)) continue;
          rl.record_request(now_ms);
          std::string q = "/api/search?track_name=" + url_encode_win(fetch_tr.title);
          if (!fetch_tr.artist.empty()) q += "&artist_name=" + url_encode_win(fetch_tr.artist);
          int st = 0;
          std::string ra;
          std::string body = winhttp_get_https("lrclib.net", q, &st, &ra);
          if (st == 429 || st == 503) {
            rl.record_rate_limit(now_ms, ytl::parse_retry_after_seconds(ra));
            set_external_lyrics_result(key, "rate_limited", ytl::Lyrics{});
            continue;
          }
          ytl::Lyrics best;
          if (st == 200 && ytl::parse_lrclib_payload(body, fetch_tr, best)) {
            best.source = "lrclib";
            set_external_lyrics_result(key, "ready", best);
          } else {
            set_external_lyrics_result(key, "not_found", ytl::Lyrics{});
          }
        }
      }
    }

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 1500);
    {
      std::lock_guard<std::mutex> lock(proc_mu_);
      smtc_process_handle_ = nullptr;
      if (smtc_pipe_handle_) {
        CloseHandle(static_cast<HANDLE>(smtc_pipe_handle_));
        smtc_pipe_handle_ = nullptr;
      }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (running_.load()) Sleep(800);
  }
}

void DesktopLyricsManager::thread_main() {
  Gdiplus::GdiplusStartupInput gsi;
  ULONG_PTR gdip_token = 0;
  Gdiplus::GdiplusStartup(&gdip_token, &gsi, nullptr);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"LIN4CRE_AudioStudio_DesktopLyrics";
  RegisterClassExW(&wc);

  HWND hwnd = nullptr;
  auto try_attach = [&]() {
    if (hwnd) { DestroyWindow(hwnd); hwnd = nullptr; }
    DesktopTarget dt = discover_desktop_parent();
    {
      std::lock_guard<std::mutex> lock(mu_);
      context_.desktop_phase = dt.phase;
      context_.desktop_detail = dt.detail;
    }
    if (!dt.is_desktop || !dt.parent) return;

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"AudioStudioDesktopLyrics", WS_POPUP | WS_VISIBLE,
        0, 0, sw, sh, nullptr, nullptr, wc.hInstance, nullptr);
    if (hwnd) {
      SetParent(hwnd, dt.parent);
      SetWindowPos(hwnd, HWND_TOP, 0, 0, sw, sh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
  };

  try_attach();

  while (running_.load()) {
    bool should_retry = false;
    studio::library::StudioSettings cfg;
    {
      std::lock_guard<std::mutex> lock(mu_);
      should_retry = retry_requested_;
      retry_requested_ = false;
      cfg = settings_;
    }
    if (should_retry) try_attach();

    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    if (hwnd && cfg.desktop_lyrics_enabled && cfg.desktop_mode != "hidden") {
      int sw = GetSystemMetrics(SM_CXSCREEN);
      int sh = GetSystemMetrics(SM_CYSCREEN);
      HDC scr = GetDC(nullptr);
      HDC mem = CreateCompatibleDC(scr);
      BITMAPINFO bi{};
      bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bi.bmiHeader.biWidth = sw;
      bi.bmiHeader.biHeight = -sh;
      bi.bmiHeader.biPlanes = 1;
      bi.bmiHeader.biBitCount = 32;
      bi.bmiHeader.biCompression = BI_RGB;
      void* bits = nullptr;
      HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
      HGDIOBJ old = SelectObject(mem, bmp);

      {
        Gdiplus::Graphics g(mem);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        auto pal = theme_palette(cfg.theme_index);
        std::wstring main_line = L"LIN4CRE Audio Studio";
        std::wstring sub_line;

        LyricDisplaySnapshot snap = get_display_snapshot(steady_now_ms());
        if (snap.active && snap.synced && snap.active_index >= 0 &&
            snap.active_index < static_cast<int>(snap.lyrics.lines.size())) {
          main_line = ytl::utf8_to_wide(snap.lyrics.lines[static_cast<size_t>(snap.active_index)].text);
          if (snap.active_index + 1 < static_cast<int>(snap.lyrics.lines.size())) {
            sub_line = ytl::utf8_to_wide(snap.lyrics.lines[static_cast<size_t>(snap.active_index + 1)].text);
          }
        } else if (snap.active && !snap.synced && !snap.lyrics.lines.empty()) {
          // Untimed lyrics: display track title + first lyric line without false timestamp scrolling.
          main_line = ytl::utf8_to_wide(snap.context.track_title.empty()
                                            ? snap.lyrics.lines.front().text
                                            : snap.context.track_title + " (Untimed)");
          sub_line = ytl::utf8_to_wide(snap.lyrics.lines.front().text);
        } else if (!snap.context.track_title.empty()) {
          main_line = ytl::utf8_to_wide(snap.context.track_title);
          sub_line = ytl::utf8_to_wide(snap.context.track_artist);
        }

        Gdiplus::FontFamily ff(L"Segoe UI");
        float fs1 = static_cast<float>(34.0 * cfg.font_scale);
        float fs2 = static_cast<float>(20.0 * cfg.font_scale);
        Gdiplus::Font f1(&ff, fs1, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font f2(&ff, fs2, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentCenter);

        Gdiplus::RectF r1(0.0f, static_cast<float>(sh) * 0.72f, static_cast<float>(sw), 80.0f);
        Gdiplus::RectF r2(0.0f, static_cast<float>(sh) * 0.72f + fs1 + 18.0f, static_cast<float>(sw), 50.0f);
        Gdiplus::SolidBrush b_sh(Gdiplus::Color(150, 0, 0, 0));
        Gdiplus::SolidBrush b1(pal.primary);
        Gdiplus::SolidBrush b2(pal.next);

        if (cfg.shadow > 0) {
          Gdiplus::RectF rs1 = r1; rs1.X += 2.0f; rs1.Y += 2.0f;
          g.DrawString(main_line.c_str(), -1, &f1, rs1, &sf, &b_sh);
        }
        g.DrawString(main_line.c_str(), -1, &f1, r1, &sf, &b1);
        if (!sub_line.empty()) {
          g.DrawString(sub_line.c_str(), -1, &f2, r2, &sf, &b2);
        }
      }

      POINT pt_src{0, 0}, pt_dst{0, 0};
      SIZE sz{sw, sh};
      BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
      UpdateLayeredWindow(hwnd, scr, &pt_dst, &sz, mem, &pt_src, 0, &bf, ULW_ALPHA);

      SelectObject(mem, old);
      DeleteObject(bmp);
      DeleteDC(mem);
      ReleaseDC(nullptr, scr);
    }

    Sleep(33);
  }

  if (hwnd) DestroyWindow(hwnd);
  Gdiplus::GdiplusShutdown(gdip_token);
}

#endif

}  // namespace studio::win
