#include "copilot.h"

#include "../core/core.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

ParsedLocalEndpoint parse_local_endpoint(const std::string& url, uint16_t default_port) {
  ParsedLocalEndpoint res;
  std::string s = ytl::trim(url);
  if (s.empty()) {
    res.valid = true;
    res.host = "127.0.0.1";
    res.port = default_port;
    res.normalized_url = "http://127.0.0.1:" + std::to_string(default_port);
    return res;
  }

  std::string sl = lower(s);
  if (!ytl::starts_with(sl, "http://")) {
    res.error = "Local AI endpoint must use plain http:// on loopback (127.0.0.1 or localhost).";
    return res;
  }
  std::string rest = s.substr(7);
  size_t slash = rest.find('/');
  std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
  std::string path = (slash == std::string::npos) ? "" : rest.substr(slash);
  while (!path.empty() && path.back() == '/') path.pop_back();

  // Strip query/fragment if present
  size_t qpos = path.find_first_of("?#");
  if (qpos != std::string::npos) path.resize(qpos);

  std::string host;
  uint16_t port = default_port;
  if (!authority.empty() && authority.front() == '[') {
    size_t rb = authority.find(']');
    if (rb == std::string::npos) {
      res.error = "Malformed IPv6 authority in endpoint URL.";
      return res;
    }
    host = lower(authority.substr(1, rb - 1));
    if (rb + 1 < authority.size()) {
      if (authority[rb + 1] != ':') {
        res.error = "Malformed port after IPv6 address.";
        return res;
      }
      int p = std::atoi(authority.substr(rb + 2).c_str());
      if (p <= 0 || p > 65535) {
        res.error = "Endpoint port must be 1..65535.";
        return res;
      }
      port = static_cast<uint16_t>(p);
    }
  } else {
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
      host = lower(authority.substr(0, colon));
      std::string pstr = authority.substr(colon + 1);
      if (pstr.empty() || !std::all_of(pstr.begin(), pstr.end(), ::isdigit)) {
        res.error = "Invalid endpoint port.";
        return res;
      }
      int p = std::atoi(pstr.c_str());
      if (p <= 0 || p > 65535) {
        res.error = "Endpoint port must be 1..65535.";
        return res;
      }
      port = static_cast<uint16_t>(p);
    } else {
      host = lower(authority);
    }
  }

  if (host != "127.0.0.1" && host != "localhost" && host != "::1") {
    res.error = "Non-loopback endpoints are blocked to keep diagnostics strictly local.";
    return res;
  }

  res.valid = true;
  res.host = (host == "::1") ? "::1" : host;
  res.port = port;
  res.base_path = path;
  res.normalized_url = "http://" + (res.host == "::1" ? "[::1]" : res.host) + ":" +
                       std::to_string(res.port) + res.base_path;
  return res;
}

std::string build_grounded_prompt(const std::string& question,
                                  const std::string& diagnostic_summary) {
  std::ostringstream prompt;
  prompt << "You are LIN4CRE Audio Studio Copilot. Answer concisely using ONLY these real diagnostic measurements. "
         << "Never invent measurements, never claim unverified hardware tests passed, and never suggest unsafe shell commands.\n"
         << "DIAGNOSTICS:\n" << diagnostic_summary << "\n"
         << "USER QUESTION: " << question;
  return prompt.str();
}

std::string build_ollama_chat_payload(const std::string& model,
                                      const std::string& prompt,
                                      bool use_gpu) {
  std::ostringstream req_json;
  req_json << "{"
           << "\"model\":\"" << studio::library::json_escape(model) << "\","
           << "\"stream\":false,"
           << "\"keep_alive\":\"2m\","
           << "\"options\":{\"num_gpu\":" << (use_gpu ? 99 : 0) << "},"
           << "\"messages\":[{\"role\":\"user\",\"content\":\"" << studio::library::json_escape(prompt) << "\"}]"
           << "}";
  return req_json.str();
}

std::string build_llama_cpp_chat_payload(const std::string& model,
                                         const std::string& prompt) {
  std::ostringstream req_json;
  req_json << "{";
  if (!model.empty()) {
    req_json << "\"model\":\"" << studio::library::json_escape(model) << "\",";
  }
  req_json << "\"stream\":false,"
           << "\"temperature\":0.2,"
           << "\"messages\":[{\"role\":\"user\",\"content\":\"" << studio::library::json_escape(prompt) << "\"}]"
           << "}";
  return req_json.str();
}

bool parse_ollama_tags_response(const std::string& body,
                                std::vector<std::string>& models_out) {
  models_out.clear();
  ytl::JValue j;
  if (!ytl::json_parse(body, j) || !j.is_object()) return false;
  const auto* models = j.find("models");
  if (!models || !models->is_array()) return false;
  for (const auto& m : models->arr) {
    std::string name = m.get_str("name");
    if (!name.empty()) models_out.push_back(name);
  }
  return true;
}

bool parse_ollama_chat_response(const std::string& body, std::string& content_out) {
  content_out.clear();
  ytl::JValue j;
  if (!ytl::json_parse(body, j) || !j.is_object()) return false;
  const auto* msg = j.find("message");
  if (!msg || !msg->is_object()) return false;
  std::string content = ytl::trim(msg->get_str("content"));
  if (content.empty()) return false;
  content_out = content;
  return true;
}

bool parse_llama_cpp_models_response(const std::string& body,
                                     std::vector<std::string>& models_out) {
  models_out.clear();
  ytl::JValue j;
  if (!ytl::json_parse(body, j) || !j.is_object()) return false;
  const auto* data = j.find("data");
  if (data && data->is_array()) {
    for (const auto& item : data->arr) {
      std::string id = item.get_str("id");
      if (!id.empty()) models_out.push_back(id);
    }
    return true;
  }
  const auto* models = j.find("models");
  if (models && models->is_array()) {
    for (const auto& item : models->arr) {
      std::string id = item.get_str("name");
      if (id.empty()) id = item.get_str("model");
      if (!id.empty()) models_out.push_back(id);
    }
    return true;
  }
  return false;
}

bool parse_llama_cpp_chat_response(const std::string& body, std::string& content_out) {
  content_out.clear();
  ytl::JValue j;
  if (!ytl::json_parse(body, j) || !j.is_object()) return false;
  const auto* choices = j.find("choices");
  if (choices && choices->is_array() && !choices->arr.empty()) {
    const auto* msg = choices->arr[0].find("message");
    if (msg && msg->is_object()) {
      std::string content = ytl::trim(msg->get_str("content"));
      if (!content.empty()) {
        content_out = content;
        return true;
      }
    }
    std::string text = ytl::trim(choices->arr[0].get_str("text"));
    if (!text.empty()) {
      content_out = text;
      return true;
    }
  }
  // Legacy llama.cpp /completion response fallback
  std::string content = ytl::trim(j.get_str("content"));
  if (!content.empty()) {
    content_out = content;
    return true;
  }
  return false;
}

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
  bool asked_setup = has_any(q, {"setup", "set up", "properly", "help", "how", "start", "guide",
                                  "both", "same one", "one speaker", "two speaker", "second speaker",
                                  "not playing", "mirror", "working", "two"});

  // 0. Setup & multi-speaker troubleshooting (plain-English guidance, zero Ollama required)
  if (asked_setup || (!asked_bt && !asked_distort && !asked_lost && !asked_balance && !asked_karaoke && !asked_lyrics)) {
    int enabled_count = 0;
    int secondary_enabled = 0;
    int active_enabled = 0;
    std::vector<std::string> enabled_bt_names;
    std::vector<std::string> underrun_notes;
    std::vector<std::string> offline_notes;
    std::vector<std::string> handsfree_notes;

    for (const auto& ep : diag.endpoints) {
      if (!ep.enabled) continue;
      ++enabled_count;
      const bool is_primary = (!diag.primary_device_id.empty() && ep.id == diag.primary_device_id);
      if (!is_primary) ++secondary_enabled;
      if (ep.state == studio::audio::EndpointState::Active) {
        ++active_enabled;
      } else {
        offline_notes.push_back("\"" + ep.name + "\" (" +
                                studio::audio::endpoint_state_name(ep.state) +
                                (ep.last_error.empty() ? "" : (": " + ep.last_error)) + ")");
      }
      if (ep.is_bluetooth) enabled_bt_names.push_back(ep.name);
      if (ep.is_hands_free) handsfree_notes.push_back(ep.name);
      if (ep.underruns > 20) {
        underrun_notes.push_back("\"" + ep.name + "\" has " + std::to_string(ep.underruns) + " buffer underruns");
      }
    }

    ans << "Here is what I found on your PC right now (using the built-in offline troubleshooter):\n\n";
    if (!diag.primary_device_name.empty()) {
      ans << "• Current main Windows speaker: " << diag.primary_device_name << "\n";
    }
    ans << "• Speakers turned ON: " << enabled_count << " (" << active_enabled << " active)\n";
    ans << "• Audio mode: "
        << (diag.mode == studio::audio::EngineMode::LoopbackMirror ? "Windows Audio Mirror (captures Spotify/YouTube/browser)" : "Studio Player")
        << "\n\n";

    bool found_issue = false;
    if (diag.paused) {
      found_issue = true;
      ans << "Issue found: The audio engine is currently PAUSED. Click \"Resume Audio Engine\" below.\n";
      resp.suggested_actions.push_back({
          "resume_engine",
          "Resume Audio Engine",
          "Unpauses the audio engine immediately.",
          "",
          false
      });
    }
    if (diag.master_muted || diag.master_volume < 0.05f) {
      found_issue = true;
      ans << "Issue found: Master volume is muted or near 0%. Click \"Reset Speakers to 100%\" below.\n";
      resp.suggested_actions.push_back({
          "reset_channel_balance",
          "Unmute & Reset Speakers to 100%",
          "Unmutes speakers and restores 100% stereo volume.",
          "",
          true
      });
    }
    if (!underrun_notes.empty()) {
      found_issue = true;
      ans << "Issue found: ";
      for (size_t i = 0; i < underrun_notes.size(); ++i) {
        if (i > 0) ans << "; ";
        ans << underrun_notes[i];
      }
      ans << ". This means audio packets are running dry before reaching that speaker, which causes dropouts or silence.\n";
    }
    if (enabled_bt_names.size() >= 2) {
      found_issue = true;
      ans << "Important Bluetooth tip: You have " << enabled_bt_names.size()
          << " Bluetooth speakers enabled at the same time (";
      for (size_t i = 0; i < enabled_bt_names.size(); ++i) {
        if (i > 0) ans << " + ";
        ans << "\"" << enabled_bt_names[i] << "\"";
      }
      ans << "). Most Windows PCs share a single Bluetooth radio and cannot stream full stereo audio to two Bluetooth devices simultaneously — one speaker often starves or stays quiet.\n"
          << "-> Best fix: Use one wired/USB speaker (3.5mm, HDMI, or USB) together with one Bluetooth speaker, or click \"Re-Sync Audio Speakers\" below to re-buffer.\n";
    }
    if (!handsfree_notes.empty()) {
      found_issue = true;
      ans << "Heads-up: \"" << handsfree_notes.front()
          << "\" is using the low-quality Hands-Free headset profile (16 kHz mono). Click \"Switch to Stereo (Disable Hands-Free)\" below to switch to its stereo A2DP output.\n";
      resp.suggested_actions.push_back({
          "fix_hfp_guard",
          "Switch to Stereo (Disable Hands-Free)",
          "Disables low-bandwidth Hands-Free (HFP) speakers and enables their matching Bluetooth Stereo (A2DP) output.",
          "",
          false
      });
    }
    if (!offline_notes.empty()) {
      found_issue = true;
      ans << "Offline speaker(s): ";
      for (size_t i = 0; i < offline_notes.size(); ++i) {
        if (i > 0) ans << ", ";
        ans << offline_notes[i];
      }
      ans << ". Make sure the speaker is powered on and connected to Windows, then click \"Re-Sync Audio Speakers\".\n";
    }
    if (!found_issue && diag.mode == studio::audio::EngineMode::LoopbackMirror && secondary_enabled == 0) {
      found_issue = true;
      ans << "Why only one speaker is playing: Only your main Windows speaker is currently enabled. "
          << "Open the Speakers tab and turn ON the switch for a second speaker.\n";
    }
    if (!found_issue && diag.mode == studio::audio::EngineMode::LoopbackMirror && !diag.receiving_audio) {
      ans << "No music is currently playing on Windows — start Spotify, YouTube, or any app, or click \"Play Test Chime\" below to verify both speakers.\n";
    } else if (!found_issue) {
      ans << "Everything looks connected! If you still only hear one speaker, click \"Re-Sync Audio Speakers\" and then \"Play Test Chime\" below.\n";
    }

    ans << "\nQuick 3-step setup:\n"
        << "1. Play music on Windows (Spotify, YouTube, browser) or load a track in Karaoke.\n"
        << "2. In the Speakers panel on the right, turn ON the extra speaker(s) you want to hear.\n"
        << "3. Click \"Play Test Chime\" to confirm sound comes out of every selected speaker.\n";

    resp.suggested_actions.push_back({
        "reinit_endpoints",
        "Re-Sync Audio Speakers",
        "Rebuilds speaker buffers and re-checks Windows audio devices cleanly.",
        "",
        false
    });
    resp.suggested_actions.push_back({
        "trigger_sync_tone",
        "Play Test Chime",
        "Plays a short left/right test chime through all enabled speakers.",
        "",
        false
    });
  }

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
          << "To align wired + Bluetooth together: switch to Studio Transport mode (which automatically delays faster wired speakers to match the slowest Bluetooth speaker), "
          << "or run Acoustic Mic Calibration on the Bluetooth speaker.\n";
    } else {
      ans << "In Studio Transport mode, faster speakers are automatically delayed to match the slowest active Bluetooth pipeline latency. Adjust the speaker's Bluetooth Latency or run Acoustic Mic Calibration if A2DP codec delay differs.\n";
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
        "Re-Sync Audio Speakers",
        "Rebuilds speaker buffers and re-checks Windows audio devices cleanly.",
        "",
        false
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

  // Deduplicate suggested actions by id while preserving order
  {
    std::vector<SuggestedRepairAction> dedup;
    for (const auto& a : resp.suggested_actions) {
      bool seen = false;
      for (const auto& d : dedup) {
        if (d.id == a.id) { seen = true; break; }
      }
      if (!seen) dedup.push_back(a);
    }
    resp.suggested_actions = std::move(dedup);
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
  if (action.id == "fix_hfp_guard") {
    auto eps = engine.get_endpoint_configs();
    int disabled_hfp = 0;
    int enabled_stereo = 0;
    std::vector<std::string> hfp_containers;
    std::vector<std::string> hfp_names;

    for (auto& ep : eps) {
      if (ep.is_hands_free && ep.enabled) {
        ep.enabled = false;
        ++disabled_hfp;
        if (!ep.container_id.empty()) hfp_containers.push_back(ep.container_id);
        hfp_names.push_back(studio::library::make_bt_memory_key("", "", ep.name));
        engine.upsert_endpoint_config(ep);
      }
    }
    for (auto& ep : eps) {
      if (ep.is_hands_free || !ep.is_connected || ep.enabled) continue;
      bool same_dev = false;
      if (!ep.container_id.empty()) {
        for (const auto& cid : hfp_containers) {
          if (cid == ep.container_id) { same_dev = true; break; }
        }
      }
      if (!same_dev) {
        std::string k = studio::library::make_bt_memory_key("", "", ep.name);
        for (const auto& hn : hfp_names) {
          if (!k.empty() && k == hn) { same_dev = true; break; }
        }
      }
      if (same_dev) {
        ep.enabled = true;
        ++enabled_stereo;
        engine.upsert_endpoint_config(ep);
      }
    }
    auto s = library.get_settings();
    for (const auto& ep : eps) {
      bool found = false;
      for (auto& sep : s.endpoints) {
        if (sep.id == ep.id) {
          sep.enabled = ep.enabled;
          found = true;
          break;
        }
      }
      if (!found && ep.enabled) {
        studio::library::EndpointSavedConfig sep;
        sep.id = ep.id; sep.name = ep.name; sep.enabled = ep.enabled;
        sep.is_bluetooth = ep.is_bluetooth;
        sep.bluetooth_latency_ms = ep.bluetooth_latency_ms;
        sep.user_offset_ms = ep.user_offset_ms;
        sep.volume = ep.dsp.volume; sep.muted = ep.dsp.muted;
        sep.bypass = ep.dsp.bypass; sep.soft_limiter = ep.dsp.soft_limiter;
        sep.clarity_preset = static_cast<int>(ep.dsp.clarity);
        sep.channel_mode = static_cast<int>(ep.dsp.channel_mode);
        s.endpoints.push_back(std::move(sep));
      }
    }
    library.update_settings(s);
    if (disabled_hfp == 0) {
      result_message = "No active Hands-Free (HFP) speakers needed switching.";
    } else if (enabled_stereo > 0) {
      result_message = "Disabled " + std::to_string(disabled_hfp) +
                       " Hands-Free output(s) and switched to Bluetooth Stereo (A2DP).";
    } else {
      result_message = "Disabled " + std::to_string(disabled_hfp) +
                       " low-bandwidth Hands-Free (HFP) output(s).";
    }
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
  d.whisper_configured = !settings.whisper_exe_path.empty() && !settings.whisper_model_path.empty();
  d.speech_available = true;  // Windows SAPI 5 built-in

  ParsedLocalEndpoint ollama_ep = parse_local_endpoint(
      (settings.copilot_backend == "ollama" || settings.copilot_endpoint.empty())
          ? settings.copilot_endpoint
          : "http://127.0.0.1:11434",
      11434);
  ParsedLocalEndpoint llama_ep = parse_local_endpoint(
      (settings.copilot_backend == "llama_cpp")
          ? settings.copilot_endpoint
          : "http://127.0.0.1:8080",
      8080);

  d.ollama_endpoint = ollama_ep.valid ? ollama_ep.normalized_url : "http://127.0.0.1:11434";
  d.llama_cpp_endpoint = llama_ep.valid ? llama_ep.normalized_url : "http://127.0.0.1:8080";

  // Offline diagnostic_only mode never touches any network socket.
  if (settings.copilot_backend == "diagnostic_only") {
    return d;
  }

  if (ollama_ep.valid) {
    int st = 0;
    std::string tags = winhttp_local_request(
        ytl::utf8_to_wide(ollama_ep.host), ollama_ep.port, L"GET",
        ytl::utf8_to_wide(ollama_ep.base_path + "/api/tags"), "", 1000, &st);
    if (st == 200 && parse_ollama_tags_response(tags, d.installed_models)) {
      d.ollama_reachable = true;
    }
  }

  if (llama_ep.valid) {
    int lst = 0;
    std::string lhealth = winhttp_local_request(
        ytl::utf8_to_wide(llama_ep.host), llama_ep.port, L"GET",
        ytl::utf8_to_wide(llama_ep.base_path + "/health"), "", 800, &lst);
    if (lst == 200) {
      d.llama_cpp_reachable = true;
      int mst = 0;
      std::string mbody = winhttp_local_request(
          ytl::utf8_to_wide(llama_ep.host), llama_ep.port, L"GET",
          ytl::utf8_to_wide(llama_ep.base_path + "/v1/models"), "", 800, &mst);
      if (mst == 200) {
        parse_llama_cpp_models_response(mbody, d.llama_cpp_models);
      }
    }
  }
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

  std::string prompt = build_grounded_prompt(question, det.diagnostic_summary);

  if (settings.copilot_backend == "llama_cpp") {
    ParsedLocalEndpoint ep = parse_local_endpoint(settings.copilot_endpoint, 8080);
    if (!ep.valid) {
      det.answer += "\n[Invalid llama.cpp endpoint (" + ep.error + "); answered using offline deterministic diagnostics.]";
      return det;
    }
    std::string payload = build_llama_cpp_chat_payload(settings.copilot_model, prompt);
    int st = 0;
    std::string body = winhttp_local_request(
        ytl::utf8_to_wide(ep.host), ep.port, L"POST",
        ytl::utf8_to_wide(ep.base_path + "/v1/chat/completions"),
        payload, 15000, &st);
    std::string content;
    if (st == 200 && parse_llama_cpp_chat_response(body, content)) {
      det.used_local_llm = true;
      det.model_used = settings.copilot_model.empty() ? "llama.cpp (local)" : ("llama.cpp:" + settings.copilot_model);
      det.answer = content;
    } else {
      det.answer += "\n[llama.cpp endpoint " + ep.normalized_url +
                    (st > 0 ? (" returned HTTP " + std::to_string(st)) : " unreachable") +
                    "; answered using offline deterministic diagnostics.]";
    }
    return det;
  }

  // Ollama backend (respects configured copilot_endpoint, never auto-downloads models)
  ParsedLocalEndpoint ep = parse_local_endpoint(settings.copilot_endpoint, 11434);
  if (!ep.valid) {
    det.answer += "\n[Invalid Ollama endpoint (" + ep.error + "); answered using offline deterministic diagnostics.]";
    return det;
  }

  std::string model = settings.copilot_model;
  if (model.empty()) {
    int tst = 0;
    std::string tags = winhttp_local_request(
        ytl::utf8_to_wide(ep.host), ep.port, L"GET",
        ytl::utf8_to_wide(ep.base_path + "/api/tags"), "", 1000, &tst);
    std::vector<std::string> models;
    if (tst == 200 && parse_ollama_tags_response(tags, models) && !models.empty()) {
      model = models.front();
    }
  }
  if (model.empty()) {
    det.answer += "\n[No local Ollama model detected at " + ep.normalized_url +
                  "; answered using offline deterministic diagnostics.]";
    return det;
  }

  std::string payload = build_ollama_chat_payload(model, prompt, settings.copilot_use_gpu);
  int st = 0;
  std::string body = winhttp_local_request(
      ytl::utf8_to_wide(ep.host), ep.port, L"POST",
      ytl::utf8_to_wide(ep.base_path + "/api/chat"), payload, 15000, &st);
  std::string content;
  if (st == 200 && parse_ollama_chat_response(body, content)) {
    det.used_local_llm = true;
    det.model_used = model;
    det.answer = content;
  } else {
    det.answer += "\n[Ollama endpoint " + ep.normalized_url +
                  (st > 0 ? (" returned HTTP " + std::to_string(st)) : " unreachable") +
                  "; answered using offline deterministic diagnostics.]";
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
  auto has_unsafe_arg_chars = [](const std::string& p) {
    return p.find('"') != std::string::npos || p.find('\r') != std::string::npos ||
           p.find('\n') != std::string::npos || p.find('\0') != std::string::npos;
  };
  if (has_unsafe_arg_chars(whisper_exe) || has_unsafe_arg_chars(model_path) || has_unsafe_arg_chars(audio_wav_path)) {
    err_out = "Invalid characters in whisper.cpp file path.";
    return false;
  }
  if (GetFileAttributesW(ytl::utf8_to_wide(whisper_exe).c_str()) == INVALID_FILE_ATTRIBUTES ||
      GetFileAttributesW(ytl::utf8_to_wide(model_path).c_str()) == INVALID_FILE_ATTRIBUTES ||
      GetFileAttributesW(ytl::utf8_to_wide(audio_wav_path).c_str()) == INVALID_FILE_ATTRIBUTES) {
    err_out = "whisper.cpp executable, model, or audio file does not exist.";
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
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
  bool timed_out = false;
  while (true) {
    DWORD avail = 0;
    if (PeekNamedPipe(r_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
      DWORD to_read = std::min<DWORD>(avail, sizeof(buf));
      DWORD got = 0;
      if (ReadFile(r_pipe, buf, to_read, &got, nullptr) && got > 0) {
        if (stdout_text.size() < 512 * 1024) {
          size_t take = std::min<size_t>(got, 512 * 1024 - stdout_text.size());
          stdout_text.append(buf, take);
        }
      }
      continue;
    }
    DWORD wait_rc = WaitForSingleObject(pi.hProcess, 40);
    if (wait_rc == WAIT_OBJECT_0) {
      // Drain any trailing bytes after process exit
      while (PeekNamedPipe(r_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
        DWORD to_read = std::min<DWORD>(avail, sizeof(buf));
        DWORD got = 0;
        if (!ReadFile(r_pipe, buf, to_read, &got, nullptr) || got == 0) break;
        if (stdout_text.size() < 512 * 1024) {
          size_t take = std::min<size_t>(got, 512 * 1024 - stdout_text.size());
          stdout_text.append(buf, take);
        }
      }
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      timed_out = true;
      TerminateProcess(pi.hProcess, 1);
      WaitForSingleObject(pi.hProcess, 1500);
      break;
    }
  }
  CloseHandle(r_pipe);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  if (timed_out) {
    err_out = "whisper.cpp timed out after 120s and was terminated cleanly.";
    return false;
  }
  if (code != 0) {
    err_out = "whisper.cpp exited with error code " + std::to_string(code);
    return false;
  }

  // whisper.cpp -olrc writes <audio_wav_path>.lrc; fall back to stdout if absent
  std::string lrc_content;
  const std::string lrc_file = audio_wav_path + ".lrc";
  if (std::filesystem::is_regular_file(std::filesystem::path(lrc_file))) {
    std::ifstream lf(lrc_file, std::ios::binary);
    if (lf) {
      std::ostringstream lss;
      lss << lf.rdbuf();
      lrc_content = lss.str();
    }
    std::error_code ec;
    std::filesystem::remove(lrc_file, ec);
  }
  if (ytl::trim(lrc_content).empty()) lrc_content = stdout_text;
  if (ytl::trim(lrc_content).empty()) {
    err_out = "whisper.cpp produced empty transcription output.";
    return false;
  }
  out_lrc = "[ti:Unverified AI Transcript]\n" + lrc_content;
  return true;
}

#else

bool transcribe_local_audio_whisper(const std::string&,
                                    const std::string&,
                                    const std::string&,
                                    std::string& out_lrc,
                                    std::string& err_out) {
  out_lrc.clear();
  err_out = "Local whisper.cpp transcription is only available on Windows with configured executable and GGML model.";
  return false;
}

LocalAiDiscovery probe_local_ai(const studio::library::StudioSettings& settings) {
  LocalAiDiscovery d;
  ParsedLocalEndpoint ep_o = parse_local_endpoint(
      (settings.copilot_backend == "ollama" || settings.copilot_endpoint.empty())
          ? settings.copilot_endpoint
          : "http://127.0.0.1:11434",
      11434);
  ParsedLocalEndpoint ep_l = parse_local_endpoint(
      (settings.copilot_backend == "llama_cpp")
          ? settings.copilot_endpoint
          : "http://127.0.0.1:8080",
      8080);
  d.ollama_endpoint = ep_o.valid ? ep_o.normalized_url : "http://127.0.0.1:11434";
  d.llama_cpp_endpoint = ep_l.valid ? ep_l.normalized_url : "http://127.0.0.1:8080";
  d.whisper_configured = !settings.whisper_exe_path.empty() && !settings.whisper_model_path.empty();
  d.speech_available = false;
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
  if (settings.copilot_backend == "llama_cpp") {
    ParsedLocalEndpoint ep = parse_local_endpoint(settings.copilot_endpoint, 8080);
    det.answer += ep.valid
        ? ("\n[llama.cpp endpoint " + ep.normalized_url + " unavailable on this host; answered using offline deterministic diagnostics.]")
        : ("\n[Invalid llama.cpp endpoint (" + ep.error + "); answered using offline deterministic diagnostics.]");
    return det;
  }
  ParsedLocalEndpoint ep = parse_local_endpoint(settings.copilot_endpoint, 11434);
  det.answer += ep.valid
      ? ("\n[Ollama endpoint " + ep.normalized_url + " unavailable on this host; answered using offline deterministic diagnostics.]")
      : ("\n[Invalid Ollama endpoint (" + ep.error + "); answered using offline deterministic diagnostics.]");
  return det;
}

#endif

}  // namespace studio::copilot
