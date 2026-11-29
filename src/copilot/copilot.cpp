#include "copilot.h"

#include "../core/core.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#include <sapi.h>
#endif

namespace studio::copilot {

namespace {

std::string lower(const std::string& s) {
  return ytl::to_lower_ascii(s);
}

bool has_any(const std::string& q, std::initializer_list<const char*> words) {
  for (const char* w : words) {
    if (q.find(w) != std::string::npos) return true;
  }
  return false;
}

std::string build_diagnostic_summary(const studio::audio::EngineDiagnostics& diag,
                                     const LyricsContextInfo& lyr) {
  std::ostringstream os;
  os << "Mode: " << (diag.mode == studio::audio::EngineMode::LoopbackMirror ? "Loopback Mirror" : "Studio Transport")
     << " | Sample Rate: " << diag.sample_rate << " Hz"
     << " | Paused: " << (diag.paused ? "Yes" : "No")
     << " | Primary: " << (diag.primary_device_name.empty() ? "None" : diag.primary_device_name)
     << " (" << studio::audio::sample_format_name(diag.primary_format.format)
     << ", " << diag.primary_format.channels << " ch, drift " << diag.primary_drift_ppm << " ppm)"
     << " | Errors: " << diag.engine_errors;
  if (!diag.last_engine_error.empty()) os << " [" << diag.last_engine_error << "]";
  for (const auto& ep : diag.endpoints) {
    os << "\nEndpoint [" << ep.name << "]: state=" << studio::audio::endpoint_state_name(ep.state)
       << ", enabled=" << (ep.enabled ? "yes" : "no")
       << ", bt=" << (ep.is_bluetooth ? "yes" : "no")
       << ", sr=" << ep.format.sample_rate
       << ", fmt=" << studio::audio::sample_format_name(ep.format.format)
       << ", drift=" << ep.drift_ppm << " ppm"
       << ", buf=" << ep.buffer_depth_ms << " ms"
       << ", underruns=" << ep.underruns
       << ", recoveries=" << ep.recovery_events
       << ", ratio=" << ep.resampling_ratio
       << ", ep_lat=" << ep.latency.endpoint_latency_ms << " ms"
       << ", bt_lat=" << ep.latency.bluetooth_latency_ms << " ms"
       << ", offset=" << ep.latency.user_offset_ms << " ms";
    if (!ep.last_error.empty()) os << ", err=" << ep.last_error;
  }
  if (!lyr.track_title.empty() || !lyr.desktop_phase.empty()) {
    os << "\nLyrics: state=" << lyr.lyrics_state
       << ", track=\"" << lyr.track_artist << " - " << lyr.track_title << "\""
       << ", synced=" << (lyr.lyrics_synced ? "yes" : "no")
       << ", desktop=" << lyr.desktop_phase;
    if (!lyr.desktop_detail.empty()) os << " (" << lyr.desktop_detail << ")";
  }
  return os.str();
}

}  // namespace

CopilotResponse analyze_deterministic(const std::string& question,
                                      const studio::audio::EngineDiagnostics& diag,
                                      const LyricsContextInfo& lyr) {
  CopilotResponse resp;
  resp.used_local_llm = false;
  resp.model_used = "deterministic-diagnostics";
  resp.diagnostic_summary = build_diagnostic_summary(diag, lyr);

  const std::string q = lower(question);
  std::ostringstream ans;

  bool asked_bt = has_any(q, {"bluetooth", "behind", "lag", "delay", "echo", "late", "ahead"});
  bool asked_distort = has_any(q, {"distort", "crackle", "clip", "static", "harsh", "buzz", "robotic", "sound"});
  bool asked_lost = has_any(q, {"lost", "no audio", "silent", "quiet", "stopped", "dead", "hear nothing", "disconnect"});
  bool asked_balance = has_any(q, {"left", "right", "quieter", "louder", "balance", "mono", "channel", "pan"});
  bool asked_karaoke = has_any(q, {"karaoke", "vocal", "instrumental", "out of sync", "mic"});
  bool asked_lyrics = has_any(q, {"lyric", "wrong song", "words", "desktop", "wallpaper"});

  // 1. Bluetooth / speaker timing analysis
  if (asked_bt) {
    bool found_bt = false;
    for (const auto& ep : diag.endpoints) {
      if (!ep.enabled) continue;
      if (ep.is_bluetooth || ep.latency.bluetooth_latency_ms > 0.0 || ep.latency.endpoint_latency_ms > 25.0) {
        found_bt = true;
        ans << "Endpoint \"" << ep.name << "\" has fixed WASAPI latency of "
            << ep.latency.endpoint_latency_ms << " ms, Bluetooth buffering of "
            << ep.latency.bluetooth_latency_ms << " ms, user offset "
            << ep.latency.user_offset_ms << " ms, and measured hardware clock drift of "
            << ep.drift_ppm << " ppm (ASRC ratio " << ep.resampling_ratio << ").\n";
      }
    }
    if (!found_bt) {
      ans << "No active Bluetooth endpoint currently reports extra buffering latency. ";
    }
    if (diag.mode == studio::audio::EngineMode::LoopbackMirror) {
      ans << "In System Loopback Mirror mode, Windows already outputs to the primary wired speaker before Bluetooth A2DP encoding finishes (typically 40-180 ms later). "
          << "To align wired + Bluetooth together: either switch to Studio Transport mode (which automatically delays faster wired speakers to match the slowest Bluetooth speaker), "
          << "or select the Bluetooth speaker as Primary and add matching Timing Offset on the wired secondary speaker, or run Acoustic Calibration.\n";
    } else {
      ans << "In Studio Transport mode, faster speakers are automatically delayed to match the slowest active Bluetooth pipeline latency. Adjust the speaker's Bluetooth Latency or User Offset if A2DP codec delay differs.\n";
    }
    resp.suggested_actions.push_back({
        "trigger_sync_tone",
        "Play Stereo Sync Test Chime",
        "Plays L/R/Center reference pulses through the unified engine to verify speaker alignment.",
        "",
        false
    });
  }

  // 2. Distortion / clipping / format / underrun analysis
  if (asked_distort) {
    uint64_t total_underruns = 0;
    bool eq_active = false;
    for (const auto& ep : diag.endpoints) {
      total_underruns += ep.underruns;
    }
    ans << "Primary format is " << studio::audio::sample_format_name(diag.primary_format.format)
        << " at " << diag.primary_format.sample_rate << " Hz (" << diag.primary_format.channels << " ch). ";
    if (total_underruns > 0) {
      ans << "Detected " << total_underruns << " buffer underrun(s), which can cause clicks or crackles. ";
    } else {
      ans << "Buffer underruns are 0 across all active endpoints. ";
    }
    if (diag.master_volume > 1.0f) {
      ans << "Master volume is boosted above 100% (" << (diag.master_volume * 100.0f) << "%), which can drive peaks into clipping. ";
    }
    ans << "For pure transparent sound, ensure Bypass DSP (Flat Studio Pass-Through) is enabled with Unity Gain (100%) and Hearing Clarity / Mono Blend turned OFF.\n";
    (void)eq_active;
    resp.suggested_actions.push_back({
        "reset_bypass_dsp",
        "Enable True Bypass (Unity Gain, EQ Off)",
        "Sets all output DSP to flat stereo bypass at 100% unity gain with Clarity EQ and Mono Blend OFF.",
        "",
        true
    });
  }

  // 3. Lost audio / disconnected endpoints
  if (asked_lost) {
    if (diag.paused) {
      ans << "Audio Engine is currently PAUSED. Resume playback to restore output.\n";
      resp.suggested_actions.push_back({
          "resume_engine",
          "Resume Audio Engine",
          "Unpauses the audio engine immediately.",
          "",
          false
      });
    }
    if (diag.master_muted) {
      ans << "Master output is MUTED.\n";
    }
    int active_count = 0;
    for (const auto& ep : diag.endpoints) {
      if (!ep.enabled) continue;
      if (ep.state == studio::audio::EndpointState::Active) {
        ++active_count;
      } else {
        ans << "Enabled speaker \"" << ep.name << "\" is in state ["
            << studio::audio::endpoint_state_name(ep.state) << "]";
        if (!ep.last_error.empty()) ans << " (" << ep.last_error << ")";
        ans << ".\n";
      }
    }
    if (active_count == 0 && !diag.endpoints.empty()) {
      ans << "No enabled output endpoint is currently Active. Check Windows default device or Bluetooth connection.\n";
    }
    if (!diag.last_engine_error.empty()) {
      ans << "Last engine error: " << diag.last_engine_error << "\n";
    }
    resp.suggested_actions.push_back({
        "reinit_endpoints",
        "Reinitialize Audio Endpoints",
        "Requests clean WASAPI re-enumeration and clock recalibration for all active speakers.",
        "",
        true
    });
  }

  // 4. Left / Right channel balance
  if (asked_balance) {
    ans << "Current live signal peak: Left=" << diag.peak_left << ", Right=" << diag.peak_right << ". "
        << "Check whether any speaker has Channel Mode set to Left Only / Right Only / Mono Sum instead of Stereo (L+R), "
        << "or whether speaker volumes differ.\n";
    resp.suggested_actions.push_back({
        "reset_channel_balance",
        "Reset All Speakers to Stereo 100%",
        "Sets every speaker channel mode to Stereo (L+R), unmuted, at 100% unity volume.",
        "",
        true
    });
  }

  // 5. Karaoke sync / vocal mix
  if (asked_karaoke) {
    ans << "Karaoke Studio uses ONE authoritative transport clock (current pos=" << diag.transport_pos_ms
        << " ms, speed=" << diag.playback_speed << "x, pitch=" << diag.pitch_semitones << " st). "
        << "Original and Centre-Vocal-Reduced stems are mixed sample-synchronously on the exact same sample frame, so they cannot drift apart. "
        << "If lyrics feel early/late against the audio, adjust the per-track Sync Offset (+/- ms) rather than restarting playback.\n";
  }

  // 6. Lyrics / Desktop attachment
  if (asked_lyrics) {
    ans << "Lyrics state: " << lyr.lyrics_state
        << " (synced=" << (lyr.lyrics_synced ? "yes" : "no")
        << ", source=" << (lyr.lyrics_source.empty() ? "none" : lyr.lyrics_source) << "). "
        << "Desktop wallpaper layer state: " << (lyr.desktop_phase.empty() ? "unknown" : lyr.desktop_phase);
    if (!lyr.desktop_detail.empty()) ans << " (" << lyr.desktop_detail << ")";
    ans << ".\nIf the lyrics belong to a live/remix cut instead of studio, or timestamps are absent, open Lyrics Search or drop a local .lrc file.\n";
    resp.suggested_actions.push_back({
        "reattach_desktop_lyrics",
        "Retry Desktop Lyrics Attachment",
        "Re-attaches the transparent click-through layer beneath Windows desktop icons.",
        "",
        true
    });
  }

  // Generic summary if question didn't match a specific category
  if (ans.str().empty()) {
    ans << "Audio Studio Diagnostics Summary:\n" << resp.diagnostic_summary
        << "\nAsk specifically about Bluetooth delay, distortion, lost audio, channel balance, karaoke sync, or desktop lyrics for targeted repairs.";
  }

  resp.answer = ans.str();
  return resp;
}

bool apply_safe_repair_action(const SuggestedRepairAction& action,
                              studio::audio::AudioEngine& engine,
                              studio::library::MusicLibrary& library,
                              std::string& result_message) {
  if (action.id == "trigger_sync_tone") {
    engine.trigger_sync_test_tone();
    result_message = "Played stereo sync test chime through the unified audio engine.";
    return true;
  }
  if (action.id == "resume_engine") {
    engine.set_paused(false);
    result_message = "Audio engine resumed.";
    return true;
  }
  if (action.id == "reset_bypass_dsp") {
    auto eps = engine.get_endpoint_configs();
    for (auto& ep : eps) {
      ep.dsp.bypass = true;
      ep.dsp.clarity = studio::audio::ClarityPreset::Off;
      ep.dsp.clarity_mono_blend = 0.0f;
      ep.dsp.soft_limiter = false;
      ep.dsp.volume = 1.0f;
      ep.dsp.channel_mode = studio::audio::ChannelMode::Stereo;
      engine.upsert_endpoint_config(ep);
    }
    engine.set_master_volume(1.0f, false);
    auto s = library.get_settings();
    s.global_bypass_dsp = true;
    s.clarity_preset = 0;
    s.master_volume = 1.0f;
    for (auto& sep : s.endpoints) {
      sep.bypass = true;
      sep.clarity_preset = 0;
      sep.volume = 1.0f;
      sep.channel_mode = 0;
    }
    library.update_settings(s);
    result_message = "Reset all endpoints to True Stereo Bypass (100% unity gain, EQ OFF, Mono Blend OFF).";
    return true;
  }
  if (action.id == "reset_channel_balance") {
    auto eps = engine.get_endpoint_configs();
    for (auto& ep : eps) {
      ep.dsp.volume = 1.0f;
      ep.dsp.muted = false;
      ep.dsp.channel_mode = studio::audio::ChannelMode::Stereo;
      engine.upsert_endpoint_config(ep);
    }
    auto s = library.get_settings();
    for (auto& sep : s.endpoints) {
      sep.volume = 1.0f;
      sep.muted = false;
      sep.channel_mode = 0;
    }
    library.update_settings(s);
    result_message = "Reset all speakers to Stereo (L+R), unmuted, 100% level.";
    return true;
  }
  if (action.id == "reinit_endpoints") {
    auto eps = engine.get_endpoint_configs();
    for (const auto& ep : eps) {
      engine.record_endpoint_recovery(ep.id);
    }
    result_message = "Marked all active endpoints for clean clock recalibration and recovery.";
    return true;
  }

  result_message = "Unknown or unsupported repair action.";
  return false;
}

#ifdef _WIN32
namespace {

std::string winhttp_local_request(const std::wstring& host,
                                  INTERNET_PORT port,
                                  const std::wstring& method,
                                  const std::wstring& path,
                                  const std::string& body,
                                  int timeout_ms,
                                  int* status_out) {
  if (status_out) *status_out = 0;
  HINTERNET sess = WinHttpOpen(L"LIN4CRE-AudioStudio/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!sess) return {};
  WinHttpSetTimeouts(sess, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  HINTERNET conn = WinHttpConnect(sess, host.c_str(), port, 0);
  if (!conn) { WinHttpCloseHandle(sess); return {}; }
  HINTERNET req = WinHttpOpenRequest(conn, method.c_str(), path.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
  if (!req) { WinHttpCloseHandle(conn); WinHttpCloseHandle(sess); return {}; }

  const wchar_t* hdrs = L"Content-Type: application/json\r\n";
  BOOL ok = WinHttpSendRequest(req, hdrs, static_cast<DWORD>(-1),
                               body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                               static_cast<DWORD>(body.size()),
                               static_cast<DWORD>(body.size()), 0);
  std::string out;
  if (ok && WinHttpReceiveResponse(req, nullptr)) {
    DWORD st = 0, st_len = sizeof(st);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &st, &st_len, WINHTTP_NO_HEADER_INDEX)) {
      if (status_out) *status_out = static_cast<int>(st);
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

LocalAiDiscovery probe_local_ai(const studio::library::StudioSettings& settings) {
  LocalAiDiscovery d;
  d.ollama_endpoint = settings.copilot_endpoint.empty() ? "http://127.0.0.1:11434" : settings.copilot_endpoint;
  d.whisper_configured = !settings.whisper_exe_path.empty() && !settings.whisper_model_path.empty();
  d.speech_available = true;  // Windows SAPI 5 built-in

  int st = 0;
  std::string tags = winhttp_local_request(L"127.0.0.1", 11434, L"GET", L"/api/tags", "", 1200, &st);
  if (st == 200 && !tags.empty()) {
    d.ollama_reachable = true;
    ytl::JValue j;
    if (ytl::json_parse(tags, j) && j.is_object()) {
      if (const auto* models = j.find("models")) {
        if (models->is_array()) {
          for (const auto& m : models->arr) {
            std::string name = m.get_str("name");
            if (!name.empty()) d.installed_models.push_back(name);
          }
        }
      }
    }
  }

  int lst = 0;
  std::string lhealth = winhttp_local_request(L"127.0.0.1", 8080, L"GET", L"/health", "", 800, &lst);
  if (lst == 200 && !lhealth.empty()) d.llama_cpp_reachable = true;
  return d;
}

CopilotResponse ask_copilot(const std::string& question,
                            const studio::audio::EngineDiagnostics& diag,
                            const LyricsContextInfo& lyr,
                            const studio::library::StudioSettings& settings) {
  CopilotResponse det = analyze_deterministic(question, diag, lyr);
  if (!settings.copilot_enabled || settings.copilot_backend == "diagnostic_only") {
    return det;
  }

  std::string model = settings.copilot_model;
  if (model.empty()) {
    LocalAiDiscovery disc = probe_local_ai(settings);
    if (!disc.installed_models.empty()) model = disc.installed_models.front();
  }
  if (model.empty()) {
    det.answer += "\n[Local LLM not detected/configured on 127.0.0.1:11434; answered using offline deterministic diagnostics.]";
    return det;
  }

  std::ostringstream prompt;
  prompt << "You are LIN4CRE Audio Studio Copilot. Answer concisely using ONLY these real diagnostic measurements. "
         << "Never invent measurements or suggest unsafe commands.\n"
         << "DIAGNOSTICS:\n" << det.diagnostic_summary << "\n"
         << "USER QUESTION: " << question;

  std::ostringstream req_json;
  req_json << "{"
           << "\"model\":\"" << studio::library::json_escape(model) << "\","
           << "\"stream\":false,"
           << "\"keep_alive\":\"2m\","
           << "\"options\":{\"num_gpu\":" << (settings.copilot_use_gpu ? 99 : 0) << "},"
           << "\"messages\":[{\"role\":\"user\",\"content\":\"" << studio::library::json_escape(prompt.str()) << "\"}]"
           << "}";

  int st = 0;
  std::string body = winhttp_local_request(L"127.0.0.1", 11434, L"POST", L"/api/chat",
                                           req_json.str(), 15000, &st);
  ytl::JValue j;
  if (st == 200 && ytl::json_parse(body, j) && j.is_object()) {
    if (const auto* msg = j.find("message")) {
      std::string content = msg->get_str("content");
      if (!content.empty()) {
        det.used_local_llm = true;
        det.model_used = model;
        det.answer = content;
      }
    }
  }
  return det;
}

bool speak_text_windows(const std::string& text, bool async) {
  if (text.empty()) return false;
  HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ISpVoice* voice = nullptr;
  HRESULT hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                reinterpret_cast<void**>(&voice));
  bool ok = false;
  if (SUCCEEDED(hr) && voice) {
    std::wstring w = ytl::utf8_to_wide(text);
    DWORD flags = SPF_IS_NOT_XML | (async ? SPF_ASYNC : 0);
    ok = SUCCEEDED(voice->Speak(w.c_str(), flags, nullptr));
    voice->Release();
  }
  if (SUCCEEDED(co)) CoUninitialize();
  return ok;
}

bool transcribe_local_audio_whisper(const std::string& whisper_exe,
                                    const std::string& model_path,
                                    const std::string& audio_wav_path,
                                    std::string& out_lrc,
                                    std::string& err_out) {
  out_lrc.clear();
  if (whisper_exe.empty() || model_path.empty() || audio_wav_path.empty()) {
    err_out = "whisper.cpp executable, model path, and audio file path are required.";
    return false;
  }
  std::wstring cmd = L"\"" + ytl::utf8_to_wide(whisper_exe) + L"\" -m \"" +
                     ytl::utf8_to_wide(model_path) + L"\" -f \"" +
                     ytl::utf8_to_wide(audio_wav_path) + L"\" -olrc -nt";

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE r_pipe = nullptr, w_pipe = nullptr;
  if (!CreatePipe(&r_pipe, &w_pipe, &sa, 0)) {
    err_out = "CreatePipe failed";
    return false;
  }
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
  BOOL started = CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(w_pipe);
  if (!started) {
    CloseHandle(r_pipe);
    err_out = "Could not start whisper.cpp process.";
    return false;
  }

  std::string stdout_text;
  char buf[4096];
  DWORD got = 0;
  while (ReadFile(r_pipe, buf, sizeof(buf), &got, nullptr) && got > 0) {
    stdout_text.append(buf, got);
    if (stdout_text.size() > 512 * 1024) break;
  }
  CloseHandle(r_pipe);
  WaitForSingleObject(pi.hProcess, 120000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  if (code != 0) {
    err_out = "whisper.cpp exited with error code " + std::to_string(code);
    return false;
  }
  out_lrc = "[ti:Unverified AI Transcript]\n" + stdout_text;
  return true;
}

#else

LocalAiDiscovery probe_local_ai(const studio::library::StudioSettings& settings) {
  LocalAiDiscovery d;
  d.ollama_endpoint = settings.copilot_endpoint;
  d.whisper_configured = !settings.whisper_exe_path.empty() && !settings.whisper_model_path.empty();
  d.speech_available = false;
  return d;
}

CopilotResponse ask_copilot(const std::string& question,
                            const studio::audio::EngineDiagnostics& diag,
                            const LyricsContextInfo& lyr,
                            const studio::library::StudioSettings& settings) {
  (void)settings;
  return analyze_deterministic(question, diag, lyr);
}

#endif

}  // namespace studio::copilot
