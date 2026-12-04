#include "library.h"

#include "../audio/engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace studio::library {

namespace {

int64_t now_epoch_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string read_text_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

bool write_text_atomic(const std::string& path, const std::string& content) {
  std::error_code ec;
  fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!f.good()) return false;
  }
  if (fs::exists(p, ec)) {
    std::string bak = path + ".bak";
    fs::copy_file(p, bak, fs::copy_options::overwrite_existing, ec);
  }
  fs::rename(tmp, p, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

std::string make_local_id(const std::string& path) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : path) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  char buf[32];
  std::snprintf(buf, sizeof(buf), "local_%016llx", static_cast<unsigned long long>(h));
  return buf;
}

TrackEntry track_from_jval(const ytl::JValue& v) {
  TrackEntry t;
  t.id = v.get_str("id");
  t.title = v.get_str("title");
  t.artist = v.get_str("artist");
  if (t.artist.empty()) t.artist = v.get_str("channel");
  t.album = v.get_str("album");
  t.genre = v.get_str("genre");
  t.duration_s = v.get_num("duration_s", v.get_num("duration", 0.0));
  t.duration_str = v.get_str("durationString");
  t.source_type = v.get_str("source_type", "online_catalog");
  t.original_path = v.get_str("original_path");
  t.instrumental_path = v.get_str("instrumental_path");
  t.karaoke_status = v.get_str("karaoke_status", "none");
  t.karaoke_method = v.get_str("karaoke_method");
  t.karaoke_error = v.get_str("karaoke_error");
  t.lyrics_status = v.get_str("lyrics_status", "none");
  t.lyrics_source = v.get_str("lyrics_source");
  t.lrc_text = v.get_str("lrc_text");
  t.plain_lyrics = v.get_str("plain_lyrics");
  t.thumbnail = v.get_str("thumbnail");
  t.external_url = v.get_str("external_url");
  if (t.external_url.empty()) t.external_url = v.get_str("url");
  t.sync_offset_ms = static_cast<int>(v.get_num("sync_offset_ms", 0.0));
  if (const ytl::JValue* ma = v.find("media_available")) t.media_available = ma->b;
  t.created_at_ms = static_cast<int64_t>(v.get_num("created_at_ms", 0.0));
  t.last_played_ms = static_cast<int64_t>(v.get_num("last_played_ms", 0.0));
  t.play_count = static_cast<int>(v.get_num("play_count", 0.0));
  return t;
}

std::string track_to_json(const TrackEntry& t) {
  std::ostringstream os;
  os << "{"
     << "\"id\":\"" << json_escape(t.id) << "\","
     << "\"title\":\"" << json_escape(t.title) << "\","
     << "\"artist\":\"" << json_escape(t.artist) << "\","
     << "\"album\":\"" << json_escape(t.album) << "\","
     << "\"genre\":\"" << json_escape(t.genre) << "\","
     << "\"duration_s\":" << t.duration_s << ","
     << "\"durationString\":\"" << json_escape(t.duration_str) << "\","
     << "\"source_type\":\"" << json_escape(t.source_type) << "\","
     << "\"original_path\":\"" << json_escape(t.original_path) << "\","
     << "\"instrumental_path\":\"" << json_escape(t.instrumental_path) << "\","
     << "\"karaoke_status\":\"" << json_escape(t.karaoke_status) << "\","
     << "\"karaoke_method\":\"" << json_escape(t.karaoke_method) << "\","
     << "\"karaoke_error\":\"" << json_escape(t.karaoke_error) << "\","
     << "\"lyrics_status\":\"" << json_escape(t.lyrics_status) << "\","
     << "\"lyrics_source\":\"" << json_escape(t.lyrics_source) << "\","
     << "\"lrc_text\":\"" << json_escape(t.lrc_text) << "\","
     << "\"plain_lyrics\":\"" << json_escape(t.plain_lyrics) << "\","
     << "\"thumbnail\":\"" << json_escape(t.thumbnail) << "\","
     << "\"external_url\":\"" << json_escape(t.external_url) << "\","
     << "\"sync_offset_ms\":" << t.sync_offset_ms << ","
     << "\"media_available\":" << (t.media_available ? "true" : "false") << ","
     << "\"created_at_ms\":" << t.created_at_ms << ","
     << "\"last_played_ms\":" << t.last_played_ms << ","
     << "\"play_count\":" << t.play_count
     << "}";
  return os.str();
}

}  // namespace

bool is_safe_id(const std::string& id) {
  if (id.empty() || id.size() > 64) return false;
  for (unsigned char c : id) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

bool resolve_safe_child_path(const std::string& base_dir,
                             const std::string& filename,
                             std::string& out_path) {
  out_path.clear();
  if (base_dir.empty() || filename.empty()) return false;
  if (filename.find('/') != std::string::npos || filename.find('\\') != std::string::npos ||
      filename.find("..") != std::string::npos || filename.find(':') != std::string::npos) {
    return false;
  }
  std::error_code ec;
  fs::path base = fs::weakly_canonical(fs::path(base_dir), ec);
  if (ec) return false;
  fs::path candidate = fs::weakly_canonical(base / filename, ec);
  if (ec) return false;
  std::string bstr = base.string();
  std::string cstr = candidate.string();
  if (cstr.size() <= bstr.size() || cstr.compare(0, bstr.size(), bstr) != 0) return false;
  char sep = bstr.back();
  if (sep != '/' && sep != '\\') {
    char next = cstr[bstr.size()];
    if (next != '/' && next != '\\') return false;
  }
  out_path = cstr;
  return true;
}

std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char hex[8];
          std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
          out += hex;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

MusicLibrary::MusicLibrary(const std::string& data_dir, const std::string& catalog_path)
    : data_dir_(data_dir), catalog_path_(catalog_path) {
  media_dir_ = (fs::path(data_dir_) / "media").string();
  lyrics_dir_ = (fs::path(data_dir_) / "lyrics").string();
  recordings_dir_ = (fs::path(data_dir_) / "recordings").string();
}

bool MusicLibrary::load() {
  std::lock_guard<std::mutex> lock(mu_);
  std::error_code ec;
  fs::create_directories(data_dir_, ec);
  fs::create_directories(media_dir_, ec);
  fs::create_directories(lyrics_dir_, ec);
  fs::create_directories(recordings_dir_, ec);

  // 1. Load catalog (external curated reference list; never pretends to have local audio)
  catalog_.clear();
  if (!catalog_path_.empty()) {
    std::string raw = read_text_file(catalog_path_);
    ytl::JValue j;
    if (!raw.empty() && ytl::json_parse(raw, j) && j.is_array()) {
      for (const auto& item : j.arr) {
        if (!item.is_object()) continue;
        TrackEntry t = track_from_jval(item);
        t.source_type = "online_catalog";
        t.media_available = false;
        t.karaoke_status = "none";
        t.lyrics_status = "none";
        if (!t.id.empty() && !t.title.empty()) catalog_.push_back(std::move(t));
      }
    }
  }

  // 2. Load saved library
  tracks_.clear();
  {
    std::string raw = read_text_file((fs::path(data_dir_) / "library.json").string());
    ytl::JValue j;
    if (!raw.empty() && ytl::json_parse(raw, j) && j.is_array()) {
      for (const auto& item : j.arr) {
        if (!item.is_object()) continue;
        TrackEntry t = track_from_jval(item);
        if (is_safe_id(t.id)) tracks_.push_back(std::move(t));
      }
    }
  }

  // 3. Load queue
  queue_.clear();
  {
    std::string raw = read_text_file((fs::path(data_dir_) / "queue.json").string());
    ytl::JValue j;
    if (!raw.empty() && ytl::json_parse(raw, j) && j.is_array()) {
      for (const auto& item : j.arr) {
        if (item.is_object()) queue_.push_back(track_from_jval(item));
      }
    }
  }

  // 4. Load history
  search_history_.clear();
  playback_history_.clear();
  {
    std::string raw = read_text_file((fs::path(data_dir_) / "history.json").string());
    ytl::JValue j;
    if (!raw.empty() && ytl::json_parse(raw, j) && j.is_object()) {
      if (const auto* sh = j.find("search")) {
        if (sh->is_array()) {
          for (const auto& s : sh->arr) {
            if (s.is_string() && !s.str.empty()) search_history_.push_back(s.str);
          }
        }
      }
      if (const auto* ph = j.find("playback")) {
        if (ph->is_array()) {
          for (const auto& p : ph->arr) {
            if (p.is_object()) playback_history_.push_back(track_from_jval(p));
          }
        }
      }
    }
  }

  // 5. Load per-track offsets
  {
    std::string raw = read_text_file((fs::path(data_dir_) / "offsets.txt").string());
    offsets_ = ytl::parse_offset_store(raw);
  }

  // 6. Load settings
  {
    std::string raw = read_text_file((fs::path(data_dir_) / "settings.json").string());
    ytl::JValue j;
    if (!raw.empty() && ytl::json_parse(raw, j) && j.is_object()) {
      if (const auto* v = j.find("start_with_windows")) settings_.start_with_windows = v->b;
      if (const auto* v = j.find("close_to_tray")) settings_.close_to_tray = v->b;
      if (const auto* v = j.find("follow_windows_default")) settings_.follow_windows_default = v->b;
      if (const auto* v = j.find("hfp_auto_guard")) settings_.hfp_auto_guard = v->b;
      settings_.primary_device_id = j.get_str("primary_device_id");
      if (const auto* v = j.find("global_bypass_dsp")) settings_.global_bypass_dsp = v->b;
      settings_.clarity_preset = static_cast<int>(j.get_num("clarity_preset", 0));
      if (const auto* v = j.find("desktop_lyrics_enabled")) settings_.desktop_lyrics_enabled = v->b;
      settings_.desktop_mode = j.get_str("desktop_mode", "desktop");
      settings_.desktop_monitors = j.get_str("desktop_monitors", "all");
      settings_.media_follow_mode = j.get_str("media_follow_mode", "auto");
      settings_.font_scale = j.get_num("font_scale", 1.0);
      settings_.theme_index = static_cast<int>(j.get_num("theme_index", 0));
      settings_.fade_ms = static_cast<int>(j.get_num("fade_ms", 600));
      settings_.shadow = static_cast<int>(j.get_num("shadow", 1));
      if (const auto* v = j.find("dim_paused")) settings_.dim_paused = v->b;
      if (const auto* v = j.find("show_track_line")) settings_.show_track_line = v->b;
      settings_.global_sync_offset_ms = static_cast<int>(j.get_num("global_sync_offset_ms", 0));
      settings_.ui_theme = j.get_str("ui_theme", "dark");
      settings_.master_volume = static_cast<float>(j.get_num("master_volume", 1.0));
      settings_.mic_gain = static_cast<float>(j.get_num("mic_gain", 1.0));
      settings_.mic_reverb = static_cast<float>(j.get_num("mic_reverb", 0.25));
      settings_.mic_fx_mode = static_cast<int>(j.get_num("mic_fx_mode", 1));
      if (const auto* v = j.find("copilot_enabled")) settings_.copilot_enabled = v->b;
      settings_.copilot_backend = j.get_str("copilot_backend", "diagnostic_only");
      settings_.copilot_endpoint = j.get_str("copilot_endpoint", "http://127.0.0.1:11434");
      settings_.copilot_model = j.get_str("copilot_model");
      if (const auto* v = j.find("copilot_use_gpu")) settings_.copilot_use_gpu = v->b;
      if (const auto* v = j.find("copilot_speech_enabled")) settings_.copilot_speech_enabled = v->b;
      settings_.whisper_exe_path = j.get_str("whisper_exe_path");
      settings_.whisper_model_path = j.get_str("whisper_model_path");
      if (const auto* v = j.find("auto_check_updates")) settings_.auto_check_updates = v->b;
      if (const auto* v = j.find("auto_install_updates")) settings_.auto_install_updates = v->b;
      if (const auto* v = j.find("include_prerelease_updates")) settings_.include_prerelease_updates = v->b;

      settings_.endpoints.clear();
      auto parse_endpoint_cfg = [](const ytl::JValue& ep) -> EndpointSavedConfig {
        EndpointSavedConfig c;
        c.id = ep.get_str("id");
        c.name = ep.get_str("name");
        if (const auto* b = ep.find("enabled")) c.enabled = b->b;
        if (const auto* b = ep.find("is_bluetooth")) c.is_bluetooth = b->b;
        c.bluetooth_latency_ms = ep.get_num("bluetooth_latency_ms", 0.0);
        c.user_offset_ms = ep.get_num("user_offset_ms", 0.0);
        c.volume = static_cast<float>(ep.get_num("volume", 1.0));
        if (const auto* b = ep.find("muted")) c.muted = b->b;
        c.channel_mode = static_cast<int>(ep.get_num("channel_mode", 0));
        c.clarity_preset = static_cast<int>(ep.get_num("clarity_preset", 0));
        if (const auto* b = ep.find("bypass")) c.bypass = b->b;
        if (const auto* b = ep.find("soft_limiter")) c.soft_limiter = b->b;
        return c;
      };
      if (const auto* eps = j.find("endpoints")) {
        if (eps->is_array()) {
          for (const auto& ep : eps->arr) {
            if (!ep.is_object()) continue;
            EndpointSavedConfig c = parse_endpoint_cfg(ep);
            if (!c.id.empty()) settings_.endpoints.push_back(std::move(c));
          }
        }
      }
      settings_.scenes.clear();
      if (const auto* scs = j.find("scenes")) {
        if (scs->is_array()) {
          for (const auto& sc : scs->arr) {
            if (!sc.is_object()) continue;
            SpeakerScene scene;
            scene.id = sc.get_str("id");
            scene.name = sc.get_str("name");
            if (const auto* b = sc.find("follow_windows_default")) scene.follow_windows_default = b->b;
            scene.primary_device_id = sc.get_str("primary_device_id");
            if (const auto* seps = sc.find("endpoints")) {
              if (seps->is_array()) {
                for (const auto& ep : seps->arr) {
                  if (!ep.is_object()) continue;
                  EndpointSavedConfig c = parse_endpoint_cfg(ep);
                  if (!c.id.empty()) scene.endpoints.push_back(std::move(c));
                }
              }
            }
            if (!scene.id.empty() && !scene.name.empty()) {
              settings_.scenes.push_back(std::move(scene));
            }
          }
        }
      }
      settings_.bt_latency_profiles.clear();
      if (const auto* btp = j.find("bt_latency_profiles")) {
        if (btp->is_array()) {
          for (const auto& item : btp->arr) {
            if (!item.is_object()) continue;
            BluetoothLatencyProfile p;
            p.key = item.get_str("key");
            p.name = item.get_str("name");
            p.bluetooth_latency_ms = item.get_num("bluetooth_latency_ms", 0.0);
            p.user_offset_ms = item.get_num("user_offset_ms", 0.0);
            p.updated_at_ms = static_cast<int64_t>(item.get_num("updated_at_ms", 0.0));
            if (!p.key.empty()) settings_.bt_latency_profiles.push_back(std::move(p));
          }
        }
      }
    }
  }

  refresh_availability_locked();
  return true;
}

void MusicLibrary::refresh_availability_locked() {
  std::error_code ec;
  for (auto& t : tracks_) {
    t.media_available = !t.original_path.empty() && fs::exists(t.original_path, ec);
    if (!t.instrumental_path.empty() && !fs::exists(t.instrumental_path, ec)) {
      t.instrumental_path.clear();
      if (t.karaoke_status == "ready") {
        t.karaoke_status = "none";
        t.karaoke_error = "Instrumental file missing on disk.";
      }
    }
  }
}

bool MusicLibrary::save() {
  std::lock_guard<std::mutex> lock(mu_);
  return save_library_locked() && save_queue_locked() && save_history_locked() &&
         save_settings_locked() && save_offsets_locked();
}

bool MusicLibrary::save_library_locked() {
  std::ostringstream os;
  os << "[\n";
  for (size_t i = 0; i < tracks_.size(); ++i) {
    os << "  " << track_to_json(tracks_[i]);
    if (i + 1 < tracks_.size()) os << ",";
    os << "\n";
  }
  os << "]\n";
  return write_text_atomic((fs::path(data_dir_) / "library.json").string(), os.str());
}

bool MusicLibrary::save_queue_locked() {
  std::ostringstream os;
  os << "[\n";
  for (size_t i = 0; i < queue_.size(); ++i) {
    os << "  " << track_to_json(queue_[i]);
    if (i + 1 < queue_.size()) os << ",";
    os << "\n";
  }
  os << "]\n";
  return write_text_atomic((fs::path(data_dir_) / "queue.json").string(), os.str());
}

bool MusicLibrary::save_history_locked() {
  std::ostringstream os;
  os << "{\n  \"search\": [";
  for (size_t i = 0; i < search_history_.size(); ++i) {
    if (i > 0) os << ", ";
    os << "\"" << json_escape(search_history_[i]) << "\"";
  }
  os << "],\n  \"playback\": [\n";
  for (size_t i = 0; i < playback_history_.size(); ++i) {
    os << "    " << track_to_json(playback_history_[i]);
    if (i + 1 < playback_history_.size()) os << ",";
    os << "\n";
  }
  os << "  ]\n}\n";
  return write_text_atomic((fs::path(data_dir_) / "history.json").string(), os.str());
}

bool MusicLibrary::save_offsets_locked() {
  return write_text_atomic((fs::path(data_dir_) / "offsets.txt").string(),
                           ytl::serialize_offset_store(offsets_));
}

bool MusicLibrary::save_settings_locked() {
  std::ostringstream os;
  os << "{\n"
     << "  \"version\": " << settings_.version << ",\n"
     << "  \"start_with_windows\": " << (settings_.start_with_windows ? "true" : "false") << ",\n"
     << "  \"close_to_tray\": " << (settings_.close_to_tray ? "true" : "false") << ",\n"
     << "  \"follow_windows_default\": " << (settings_.follow_windows_default ? "true" : "false") << ",\n"
     << "  \"hfp_auto_guard\": " << (settings_.hfp_auto_guard ? "true" : "false") << ",\n"
     << "  \"primary_device_id\": \"" << json_escape(settings_.primary_device_id) << "\",\n"
     << "  \"global_bypass_dsp\": " << (settings_.global_bypass_dsp ? "true" : "false") << ",\n"
     << "  \"clarity_preset\": " << settings_.clarity_preset << ",\n"
     << "  \"desktop_lyrics_enabled\": " << (settings_.desktop_lyrics_enabled ? "true" : "false") << ",\n"
     << "  \"desktop_mode\": \"" << json_escape(settings_.desktop_mode) << "\",\n"
     << "  \"desktop_monitors\": \"" << json_escape(settings_.desktop_monitors) << "\",\n"
     << "  \"media_follow_mode\": \"" << json_escape(settings_.media_follow_mode) << "\",\n"
     << "  \"font_scale\": " << settings_.font_scale << ",\n"
     << "  \"theme_index\": " << settings_.theme_index << ",\n"
     << "  \"fade_ms\": " << settings_.fade_ms << ",\n"
     << "  \"shadow\": " << settings_.shadow << ",\n"
     << "  \"dim_paused\": " << (settings_.dim_paused ? "true" : "false") << ",\n"
     << "  \"show_track_line\": " << (settings_.show_track_line ? "true" : "false") << ",\n"
     << "  \"global_sync_offset_ms\": " << settings_.global_sync_offset_ms << ",\n"
     << "  \"ui_theme\": \"" << json_escape(settings_.ui_theme) << "\",\n"
     << "  \"master_volume\": " << settings_.master_volume << ",\n"
     << "  \"mic_gain\": " << settings_.mic_gain << ",\n"
     << "  \"mic_reverb\": " << settings_.mic_reverb << ",\n"
     << "  \"mic_fx_mode\": " << settings_.mic_fx_mode << ",\n"
     << "  \"copilot_enabled\": " << (settings_.copilot_enabled ? "true" : "false") << ",\n"
     << "  \"copilot_backend\": \"" << json_escape(settings_.copilot_backend) << "\",\n"
     << "  \"copilot_endpoint\": \"" << json_escape(settings_.copilot_endpoint) << "\",\n"
     << "  \"copilot_model\": \"" << json_escape(settings_.copilot_model) << "\",\n"
     << "  \"copilot_use_gpu\": " << (settings_.copilot_use_gpu ? "true" : "false") << ",\n"
     << "  \"copilot_speech_enabled\": " << (settings_.copilot_speech_enabled ? "true" : "false") << ",\n"
     << "  \"whisper_exe_path\": \"" << json_escape(settings_.whisper_exe_path) << "\",\n"
     << "  \"whisper_model_path\": \"" << json_escape(settings_.whisper_model_path) << "\",\n"
     << "  \"auto_check_updates\": " << (settings_.auto_check_updates ? "true" : "false") << ",\n"
     << "  \"auto_install_updates\": " << (settings_.auto_install_updates ? "true" : "false") << ",\n"
     << "  \"include_prerelease_updates\": " << (settings_.include_prerelease_updates ? "true" : "false") << ",\n"
     << "  \"endpoints\": [\n";
  auto write_ep_json = [&os](const EndpointSavedConfig& c) {
    os << "{"
       << "\"id\":\"" << json_escape(c.id) << "\","
       << "\"name\":\"" << json_escape(c.name) << "\","
       << "\"enabled\":" << (c.enabled ? "true" : "false") << ","
       << "\"is_bluetooth\":" << (c.is_bluetooth ? "true" : "false") << ","
       << "\"bluetooth_latency_ms\":" << c.bluetooth_latency_ms << ","
       << "\"user_offset_ms\":" << c.user_offset_ms << ","
       << "\"volume\":" << c.volume << ","
       << "\"muted\":" << (c.muted ? "true" : "false") << ","
       << "\"channel_mode\":" << c.channel_mode << ","
       << "\"clarity_preset\":" << c.clarity_preset << ","
       << "\"bypass\":" << (c.bypass ? "true" : "false") << ","
       << "\"soft_limiter\":" << (c.soft_limiter ? "true" : "false")
       << "}";
  };
  for (size_t i = 0; i < settings_.endpoints.size(); ++i) {
    os << "    ";
    write_ep_json(settings_.endpoints[i]);
    if (i + 1 < settings_.endpoints.size()) os << ",";
    os << "\n";
  }
  os << "  ],\n"
     << "  \"scenes\": [\n";
  for (size_t i = 0; i < settings_.scenes.size(); ++i) {
    const auto& sc = settings_.scenes[i];
    os << "    {"
       << "\"id\":\"" << json_escape(sc.id) << "\","
       << "\"name\":\"" << json_escape(sc.name) << "\","
       << "\"follow_windows_default\":" << (sc.follow_windows_default ? "true" : "false") << ","
       << "\"primary_device_id\":\"" << json_escape(sc.primary_device_id) << "\","
       << "\"endpoints\":[";
    for (size_t j = 0; j < sc.endpoints.size(); ++j) {
      if (j > 0) os << ",";
      write_ep_json(sc.endpoints[j]);
    }
    os << "]}";
    if (i + 1 < settings_.scenes.size()) os << ",";
    os << "\n";
  }
  os << "  ],\n"
     << "  \"bt_latency_profiles\": [\n";
  for (size_t i = 0; i < settings_.bt_latency_profiles.size(); ++i) {
    const auto& p = settings_.bt_latency_profiles[i];
    os << "    {"
       << "\"key\":\"" << json_escape(p.key) << "\","
       << "\"name\":\"" << json_escape(p.name) << "\","
       << "\"bluetooth_latency_ms\":" << p.bluetooth_latency_ms << ","
       << "\"user_offset_ms\":" << p.user_offset_ms << ","
       << "\"updated_at_ms\":" << p.updated_at_ms
       << "}";
    if (i + 1 < settings_.bt_latency_profiles.size()) os << ",";
    os << "\n";
  }
  os << "  ]\n}\n";
  return write_text_atomic((fs::path(data_dir_) / "settings.json").string(), os.str());
}

std::vector<TrackEntry> MusicLibrary::get_catalog(const std::string& genre) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (genre.empty() || genre == "all") return catalog_;
  std::vector<TrackEntry> out;
  for (const auto& t : catalog_) {
    if (ytl::to_lower_ascii(t.genre) == ytl::to_lower_ascii(genre)) out.push_back(t);
  }
  return out;
}

std::vector<TrackEntry> MusicLibrary::list_tracks(const std::string& query) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (query.empty()) return tracks_;
  std::string q = ytl::to_lower_ascii(query);
  std::vector<TrackEntry> out;
  for (const auto& t : tracks_) {
    if (ytl::to_lower_ascii(t.title).find(q) != std::string::npos ||
        ytl::to_lower_ascii(t.artist).find(q) != std::string::npos ||
        ytl::to_lower_ascii(t.album).find(q) != std::string::npos) {
      out.push_back(t);
    }
  }
  return out;
}

bool MusicLibrary::get_track(const std::string& id, TrackEntry& out) const {
  std::lock_guard<std::mutex> lock(mu_);
  for (const auto& t : tracks_) {
    if (t.id == id) {
      out = t;
      return true;
    }
  }
  return false;
}

bool MusicLibrary::upsert_track(const TrackEntry& track) {
  if (!is_safe_id(track.id)) return false;
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& t : tracks_) {
    if (t.id == track.id) {
      t = track;
      refresh_availability_locked();
      return save_library_locked();
    }
  }
  tracks_.insert(tracks_.begin(), track);
  refresh_availability_locked();
  return save_library_locked();
}

bool MusicLibrary::delete_track(const std::string& id, bool delete_local_files) {
  if (!is_safe_id(id)) return false;
  std::lock_guard<std::mutex> lock(mu_);
  auto it = std::find_if(tracks_.begin(), tracks_.end(),
                         [&](const TrackEntry& t) { return t.id == id; });
  if (it == tracks_.end()) return false;

  if (delete_local_files) {
    // Only delete files that reside strictly inside media_dir_
    std::error_code ec;
    fs::path media_root = fs::weakly_canonical(fs::path(media_dir_), ec);
    auto safe_rm = [&](const std::string& p) {
      if (p.empty()) return;
      fs::path cand = fs::weakly_canonical(fs::path(p), ec);
      if (ec) return;
      std::string mstr = media_root.string();
      std::string cstr = cand.string();
      if (cstr.size() > mstr.size() && cstr.compare(0, mstr.size(), mstr) == 0) {
        char sep = mstr.back();
        if (sep == '/' || sep == '\\' || cstr[mstr.size()] == '/' || cstr[mstr.size()] == '\\') {
          fs::remove(cand, ec);
        }
      }
    };
    safe_rm(it->original_path);
    safe_rm(it->instrumental_path);
  }

  tracks_.erase(it);
  return save_library_locked();
}

namespace {
fs::path path_from_utf8(const std::string& utf8) {
#ifdef _WIN32
  return fs::path(ytl::utf8_to_wide(utf8));
#else
  return fs::path(utf8);
#endif
}

std::string path_to_utf8(const fs::path& p) {
#ifdef _WIN32
  return ytl::wide_to_utf8(p.wstring());
#else
  return p.string();
#endif
}

bool is_supported_audio_ext(const std::string& ext_lower) {
  return ext_lower == ".wav" || ext_lower == ".mp3" || ext_lower == ".flac";
}
}  // namespace

bool MusicLibrary::import_local_audio(const std::string& file_path,
                                      const std::string& title,
                                      const std::string& artist,
                                      TrackEntry& out_track,
                                      std::string* err_out) {
  std::error_code ec;
  fs::path p = path_from_utf8(file_path);
  if (file_path.empty() || !fs::exists(p, ec) || !fs::is_regular_file(p, ec)) {
    if (err_out) *err_out = "Local audio file does not exist: " + file_path;
    return false;
  }

  std::string canon_path = path_to_utf8(fs::weakly_canonical(p, ec));
  if (canon_path.empty()) canon_path = file_path;

  std::vector<float> pcm;
  std::string dec_err;
  constexpr uint32_t kProbeSr = 48000;
  if (!studio::audio::decode_audio_file(canon_path, kProbeSr, pcm, &dec_err) || pcm.empty()) {
    if (err_out) *err_out = dec_err.empty() ? "Could not decode local audio file." : dec_err;
    return false;
  }

  double dur_s = static_cast<double>(pcm.size() / 2) / static_cast<double>(kProbeSr);
  std::string fallback_title = path_to_utf8(p.stem());
  ytl::TrackInfo cleaned = ytl::clean_track(
      ytl::TrackInfo{title.empty() ? fallback_title : title, artist, "", dur_s, ""},
      artist.empty());

  TrackEntry entry;
  entry.id = make_local_id(canon_path);
  entry.title = cleaned.title.empty() ? fallback_title : cleaned.title;
  entry.artist = cleaned.artist;
  entry.duration_s = dur_s;
  entry.duration_str = ytl::format_time(static_cast<int64_t>(dur_s * 1000.0));
  entry.source_type = "local_file";
  entry.original_path = canon_path;
  entry.media_available = true;
  entry.karaoke_status = "none";
  entry.lyrics_status = "none";
  entry.created_at_ms = now_epoch_ms();

  // Check if a sibling .lrc file exists alongside the audio file
  fs::path sibling_lrc = p;
  sibling_lrc.replace_extension(".lrc");
  if (fs::exists(sibling_lrc, ec)) {
    std::string raw_lrc = read_text_file(path_to_utf8(sibling_lrc));
    ytl::Lyrics parsed;
    if (!raw_lrc.empty() && ytl::parse_local_lyrics(raw_lrc, parsed)) {
      entry.lrc_text = raw_lrc;
      entry.lyrics_status = parsed.synced ? "synced" : "untimed";
      entry.lyrics_source = "local_file";
    }
  }

  if (!upsert_track(entry)) {
    if (err_out) *err_out = "Failed to persist track to library.";
    return false;
  }
  out_track = entry;
  return true;
}

bool MusicLibrary::import_local_folder(const std::string& folder_path,
                                       bool recursive,
                                       FolderImportResult& out_result,
                                       std::string* err_out) {
  out_result = FolderImportResult{};
  out_result.folder_path = folder_path;
  std::error_code ec;
  fs::path dir = path_from_utf8(folder_path);
  if (folder_path.empty() || !fs::exists(dir, ec) || !fs::is_directory(dir, ec)) {
    if (err_out) *err_out = "Folder does not exist: " + folder_path;
    return false;
  }
  fs::path canon_dir = fs::weakly_canonical(dir, ec);
  if (!ec && !canon_dir.empty()) {
    dir = canon_dir;
    out_result.folder_path = path_to_utf8(dir);
  }

  // Snapshot existing canonical paths so re-scanning a folder is instant and idempotent
  std::vector<std::string> existing_paths;
  {
    std::lock_guard<std::mutex> lock(mu_);
    existing_paths.reserve(tracks_.size());
    for (const auto& t : tracks_) {
      if (!t.original_path.empty()) {
        existing_paths.push_back(ytl::to_lower_ascii(t.original_path));
      }
    }
  }
  auto already_in_library = [&existing_paths](const std::string& p_utf8) {
    std::string lp = ytl::to_lower_ascii(p_utf8);
    for (const auto& e : existing_paths) {
      if (e == lp) return true;
    }
    return false;
  };

  constexpr size_t kMaxFolderFiles = 2000;
  std::vector<fs::path> candidates;
  auto collect_entry = [&](const fs::directory_entry& de) {
    std::error_code fec;
    if (!de.is_regular_file(fec)) return;
    std::string ext = ytl::to_lower_ascii(path_to_utf8(de.path().extension()));
    if (is_supported_audio_ext(ext)) {
      candidates.push_back(de.path());
    }
  };

  if (recursive) {
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; !ec && it != end && candidates.size() < kMaxFolderFiles; it.increment(ec)) {
      collect_entry(*it);
    }
  } else {
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    fs::directory_iterator end;
    for (; !ec && it != end && candidates.size() < kMaxFolderFiles; it.increment(ec)) {
      collect_entry(*it);
    }
  }

  std::sort(candidates.begin(), candidates.end(), [](const fs::path& a, const fs::path& b) {
    return ytl::to_lower_ascii(path_to_utf8(a)) < ytl::to_lower_ascii(path_to_utf8(b));
  });

  out_result.scanned_files = static_cast<int>(candidates.size());
  if (candidates.empty()) {
    if (err_out) *err_out = "No .wav, .mp3, or .flac files found in that folder.";
    return false;
  }

  // Import in reverse sorted order so alphabetical #1 sits at the top of the library list
  for (auto rit = candidates.rbegin(); rit != candidates.rend(); ++rit) {
    std::error_code cec;
    fs::path cp = fs::weakly_canonical(*rit, cec);
    std::string f_utf8 = path_to_utf8((!cec && !cp.empty()) ? cp : *rit);
    if (already_in_library(f_utf8)) {
      ++out_result.skipped_existing;
      continue;
    }
    TrackEntry entry;
    std::string per_err;
    if (import_local_audio(f_utf8, "", "", entry, &per_err)) {
      ++out_result.imported_count;
      existing_paths.push_back(ytl::to_lower_ascii(entry.original_path));
      out_result.imported_tracks.push_back(std::move(entry));
    } else {
      ++out_result.failed_count;
      if (out_result.errors.size() < 5) {
        out_result.errors.push_back(path_to_utf8(rit->filename()) + ": " +
                                    (per_err.empty() ? "decode failed" : per_err));
      }
    }
  }

  if (out_result.imported_count == 0 && out_result.skipped_existing == 0 && err_out) {
    *err_out = out_result.errors.empty() ? "Failed to import any audio files from folder."
                                         : out_result.errors.front();
    return false;
  }
  return true;
}

bool MusicLibrary::save_track_lyrics(const std::string& id,
                                     const std::string& lrc_or_plain,
                                     bool is_synced,
                                     const std::string& source,
                                     bool ai_unverified) {
  if (!is_safe_id(id)) return false;
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& t : tracks_) {
    if (t.id == id) {
      if (is_synced) {
        t.lrc_text = lrc_or_plain;
        t.plain_lyrics = "";
        t.lyrics_status = ai_unverified ? "ai_unverified" : "synced";
      } else {
        t.plain_lyrics = lrc_or_plain;
        t.lyrics_status = ai_unverified ? "ai_unverified" : "untimed";
      }
      t.lyrics_source = source;
      return save_library_locked();
    }
  }
  return false;
}

int MusicLibrary::get_track_offset_ms(const std::string& pref_key) const {
  std::lock_guard<std::mutex> lock(mu_);
  return offsets_.get(pref_key);
}

void MusicLibrary::set_track_offset_ms(const std::string& pref_key, int offset_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  offsets_.set(pref_key, offset_ms);
  save_offsets_locked();
}

std::vector<TrackEntry> MusicLibrary::get_queue() const {
  std::lock_guard<std::mutex> lock(mu_);
  return queue_;
}

void MusicLibrary::enqueue(const TrackEntry& track) {
  std::lock_guard<std::mutex> lock(mu_);
  queue_.push_back(track);
  save_queue_locked();
}

bool MusicLibrary::remove_from_queue(size_t index) {
  std::lock_guard<std::mutex> lock(mu_);
  if (index >= queue_.size()) return false;
  queue_.erase(queue_.begin() + static_cast<ptrdiff_t>(index));
  return save_queue_locked();
}

void MusicLibrary::clear_queue() {
  std::lock_guard<std::mutex> lock(mu_);
  queue_.clear();
  save_queue_locked();
}

bool MusicLibrary::pop_next_from_queue(TrackEntry& out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (queue_.empty()) return false;
  out = queue_.front();
  queue_.erase(queue_.begin());
  save_queue_locked();
  return true;
}

void MusicLibrary::record_search(const std::string& query) {
  std::string q = ytl::trim(query);
  if (q.empty()) return;
  std::lock_guard<std::mutex> lock(mu_);
  search_history_.erase(std::remove(search_history_.begin(), search_history_.end(), q),
                        search_history_.end());
  search_history_.insert(search_history_.begin(), q);
  if (search_history_.size() > 40) search_history_.resize(40);
  save_history_locked();
}

void MusicLibrary::record_playback(const std::string& track_id,
                                   const std::string& title,
                                   const std::string& artist) {
  std::lock_guard<std::mutex> lock(mu_);
  int64_t now = now_epoch_ms();
  for (auto& t : tracks_) {
    if (t.id == track_id) {
      t.last_played_ms = now;
      ++t.play_count;
      break;
    }
  }
  TrackEntry h;
  h.id = track_id;
  h.title = title;
  h.artist = artist;
  h.last_played_ms = now;
  playback_history_.insert(playback_history_.begin(), std::move(h));
  if (playback_history_.size() > 60) playback_history_.resize(60);
  save_library_locked();
  save_history_locked();
}

std::vector<std::string> MusicLibrary::get_search_history() const {
  std::lock_guard<std::mutex> lock(mu_);
  return search_history_;
}

std::vector<TrackEntry> MusicLibrary::get_playback_history() const {
  std::lock_guard<std::mutex> lock(mu_);
  return playback_history_;
}

StudioSettings MusicLibrary::get_settings() const {
  std::lock_guard<std::mutex> lock(mu_);
  return settings_;
}

bool MusicLibrary::update_settings(const StudioSettings& s) {
  std::lock_guard<std::mutex> lock(mu_);
  settings_ = s;
  return save_settings_locked();
}

void MusicLibrary::migrate_legacy_data_if_needed(const std::string& legacy_ytl_dir,
                                                 const std::string& legacy_dual_ini) {
  std::lock_guard<std::mutex> lock(mu_);
  std::error_code ec;

  // Non-destructive import of Youtube-Lyrics per-song offsets & local .lrc overrides
  if (!legacy_ytl_dir.empty() && fs::exists(legacy_ytl_dir, ec)) {
    fs::path legacy_offsets = fs::path(legacy_ytl_dir) / "offsets.txt";
    if (offsets_.entries.empty() && fs::exists(legacy_offsets, ec)) {
      offsets_ = ytl::parse_offset_store(read_text_file(legacy_offsets.string()));
      save_offsets_locked();
    }
    fs::path legacy_lrc_dir = fs::path(legacy_ytl_dir) / "lyrics";
    if (fs::exists(legacy_lrc_dir, ec)) {
      for (const auto& entry : fs::directory_iterator(legacy_lrc_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        fs::path dst = fs::path(lyrics_dir_) / entry.path().filename();
        if (!fs::exists(dst, ec)) {
          fs::copy_file(entry.path(), dst, ec);
        }
      }
    }
  }

  // Non-destructive import of Dual Audio Synchronizer speaker offsets/volumes
  if (!legacy_dual_ini.empty() && settings_.endpoints.empty() && fs::exists(legacy_dual_ini, ec)) {
    std::string ini = read_text_file(legacy_dual_ini);
    std::istringstream iss(ini);
    std::string line;
    std::string section;
    EndpointSavedConfig cur;
    bool in_device = false;
    while (std::getline(iss, line)) {
      line = ytl::trim(line);
      if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
        if (in_device && !cur.id.empty()) settings_.endpoints.push_back(cur);
        section = line.substr(1, line.size() - 2);
        in_device = ytl::starts_with(section, "Device_");
        if (in_device) {
          cur = EndpointSavedConfig{};
          cur.id = section.substr(7);
          cur.bypass = true;          // Always honour natural sound defaults!
          cur.clarity_preset = 0;     // Clarity OFF by default!
        }
      } else if (auto eq = line.find('='); eq != std::string::npos) {
        std::string k = ytl::trim(line.substr(0, eq));
        std::string v = ytl::trim(line.substr(eq + 1));
        if (in_device) {
          if (k == "Name") cur.name = v;
          else if (k == "Enabled") cur.enabled = (v == "True" || v == "true");
          else if (k == "DelayMs") cur.user_offset_ms = std::atof(v.c_str());
          else if (k == "Volume") cur.volume = static_cast<float>(std::atof(v.c_str()));
          else if (k == "Muted") cur.muted = (v == "True" || v == "true");
        }
      }
    }
    if (in_device && !cur.id.empty()) settings_.endpoints.push_back(cur);
    save_settings_locked();
  }
}

namespace {
std::string normalize_bt_name_key(const std::string& raw) {
  std::string s = ytl::to_lower_ascii(ytl::trim(raw));
  for (const char* pfx : {"headphones (", "headset (", "speakers ("}) {
    if (s.rfind(pfx, 0) == 0 && s.size() > std::strlen(pfx)) {
      s = s.substr(std::strlen(pfx));
      if (!s.empty() && s.back() == ')') s.pop_back();
      s = ytl::trim(s);
      break;
    }
  }
  for (const char* sfx : {" hands-free ag audio", " hands-free", " stereo"}) {
    size_t sl = std::strlen(sfx);
    if (s.size() > sl && s.compare(s.size() - sl, sl, sfx) == 0) {
      s = ytl::trim(s.substr(0, s.size() - sl));
    }
  }
  return s;
}

bool is_nonzero_guid_str(const std::string& s) {
  std::string t = ytl::to_lower_ascii(ytl::trim(s));
  if (t.empty()) return false;
  for (char c : t) {
    if (c != '0' && c != '{' && c != '}' && c != '-') return true;
  }
  return false;
}
}  // namespace

std::string make_bt_memory_key(const std::string& container_id,
                               const std::string& aep_id,
                               const std::string& name) {
  if (is_nonzero_guid_str(container_id)) {
    return "cid:" + ytl::to_lower_ascii(ytl::trim(container_id));
  }
  std::string a = ytl::to_lower_ascii(ytl::trim(aep_id));
  if (!a.empty()) {
    return "aep:" + a;
  }
  std::string nm = normalize_bt_name_key(name);
  if (!nm.empty()) {
    return "name:" + nm;
  }
  return "";
}

void remember_bt_latency(StudioSettings& settings,
                         const std::string& container_id,
                         const std::string& aep_id,
                         const std::string& name,
                         double bluetooth_latency_ms,
                         double user_offset_ms) {
  std::vector<std::string> keys;
  if (is_nonzero_guid_str(container_id)) keys.push_back("cid:" + ytl::to_lower_ascii(ytl::trim(container_id)));
  if (!ytl::trim(aep_id).empty()) keys.push_back("aep:" + ytl::to_lower_ascii(ytl::trim(aep_id)));
  std::string nm = normalize_bt_name_key(name);
  if (!nm.empty()) keys.push_back("name:" + nm);
  if (keys.empty()) return;

  const int64_t ts = now_epoch_ms();
  for (const auto& key : keys) {
    bool updated = false;
    for (auto& p : settings.bt_latency_profiles) {
      if (p.key == key) {
        p.name = name.empty() ? p.name : name;
        p.bluetooth_latency_ms = bluetooth_latency_ms;
        p.user_offset_ms = user_offset_ms;
        p.updated_at_ms = ts;
        updated = true;
        break;
      }
    }
    if (!updated) {
      BluetoothLatencyProfile p;
      p.key = key;
      p.name = name;
      p.bluetooth_latency_ms = bluetooth_latency_ms;
      p.user_offset_ms = user_offset_ms;
      p.updated_at_ms = ts;
      settings.bt_latency_profiles.push_back(std::move(p));
    }
  }
}

bool restore_bt_latency(const StudioSettings& settings,
                        const std::string& container_id,
                        const std::string& aep_id,
                        const std::string& name,
                        double& bluetooth_latency_ms,
                        double& user_offset_ms,
                        std::string& bt_latency_source) {
  if (bluetooth_latency_ms != 0.0 || user_offset_ms != 0.0) return false;
  std::vector<std::string> keys;
  if (is_nonzero_guid_str(container_id)) keys.push_back("cid:" + ytl::to_lower_ascii(ytl::trim(container_id)));
  if (!ytl::trim(aep_id).empty()) keys.push_back("aep:" + ytl::to_lower_ascii(ytl::trim(aep_id)));
  std::string nm = normalize_bt_name_key(name);
  if (!nm.empty()) keys.push_back("name:" + nm);

  for (const auto& key : keys) {
    for (const auto& p : settings.bt_latency_profiles) {
      if (p.key == key && (p.bluetooth_latency_ms != 0.0 || p.user_offset_ms != 0.0)) {
        bluetooth_latency_ms = p.bluetooth_latency_ms;
        user_offset_ms = p.user_offset_ms;
        bt_latency_source = "memory";
        return true;
      }
    }
  }
  return false;
}

}  // namespace studio::library
