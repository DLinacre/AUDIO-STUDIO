#include "../src/audio/engine.h"
#include "../src/copilot/copilot.h"
#include "../src/core/updater.h"
#include "../src/karaoke/vocal_processor.h"
#include "../src/library/library.h"
#include "../src/server/studio_server.h"
#include "../src/win/desktop_lyrics.h"
#include "../third_party/dr_libs/dr_wav.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
      ++g_failures;                                                              \
    }                                                                            \
  } while (0)

bool write_test_wav(const std::string& path,
                    uint32_t sr,
                    const std::vector<float>& stereo) {
  drwav_data_format fmt{};
  fmt.container = drwav_container_riff;
  fmt.format = DR_WAVE_FORMAT_PCM;
  fmt.channels = 2;
  fmt.sampleRate = sr;
  fmt.bitsPerSample = 16;
  drwav w{};
  if (!drwav_init_file_write(&w, path.c_str(), &fmt, nullptr)) return false;
  std::vector<int16_t> pcm(stereo.size());
  for (size_t i = 0; i < stereo.size(); ++i) {
    float c = std::clamp(stereo[i], -1.0f, 1.0f);
    pcm[i] = static_cast<int16_t>(std::lround(c * 32767.0f));
  }
  size_t frames = stereo.size() / 2;
  bool ok = drwav_write_pcm_frames(&w, frames, pcm.data()) == frames;
  drwav_uninit(&w);
  return ok;
}

double measure_tone_rms(const std::vector<float>& stereo, uint32_t sr, double freq_hz, bool mid) {
  size_t frames = stereo.size() / 2;
  size_t start = frames / 4;  // skip filter transient
  double s_cos = 0.0, s_sin = 0.0;
  size_t count = frames - start;
  for (size_t i = start; i < frames; ++i) {
    double val = mid ? 0.5 * (stereo[i * 2] + stereo[i * 2 + 1])
                     : 0.5 * (stereo[i * 2] - stereo[i * 2 + 1]);
    double ph = 2.0 * 3.14159265358979323846 * freq_hz * static_cast<double>(i) / sr;
    s_cos += val * std::cos(ph);
    s_sin += val * std::sin(ph);
  }
  return std::sqrt((s_cos * s_cos + s_sin * s_sin) * 2.0) / static_cast<double>(count);
}

void test_vocal_reduction_honesty(const std::string& tmp_dir) {
  std::cout << "-- Testing Linkwitz-Riley Centre-Vocal Reduction & Honest Failure --\n";
  std::string fg = studio::karaoke::build_ffmpeg_karaoke_filtergraph();
  CHECK(fg.find("normalize=0") != std::string::npos);
  CHECK(fg.find("lowpass=f=150:p=2") != std::string::npos);
  CHECK(fg.find("alimiter") != std::string::npos);

  constexpr uint32_t sr = 48000;
  constexpr size_t frames = sr * 2;
  std::vector<float> stereo(frames * 2);
  for (size_t i = 0; i < frames; ++i) {
    double t = static_cast<double>(i) / sr;
    float bass = 0.25f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 80.0 * t));
    float vocal = 0.30f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 440.0 * t));
    float side_l = 0.20f * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 900.0 * t));
    float side_r = -side_l;
    stereo[i * 2] = bass + vocal + side_l;
    stereo[i * 2 + 1] = bass + vocal + side_r;
  }

  std::string src_wav = tmp_dir + "/song.wav";
  std::string dst_wav = tmp_dir + "/song_inst.wav";
  CHECK(write_test_wav(src_wav, sr, stereo));

  auto res = studio::karaoke::process_centre_vocal_reduction_builtin(src_wav, dst_wav);
  CHECK(res.ok);
  CHECK(fs::exists(dst_wav));

  std::vector<float> inst;
  CHECK(studio::audio::decode_audio_file(dst_wav, sr, inst));
  double bass_before = measure_tone_rms(stereo, sr, 80.0, true);
  double bass_after = measure_tone_rms(inst, sr, 80.0, true);
  double vox_before = measure_tone_rms(stereo, sr, 440.0, true);
  double vox_after = measure_tone_rms(inst, sr, 440.0, true);
  double side_before = measure_tone_rms(stereo, sr, 900.0, false);
  double side_after = measure_tone_rms(inst, sr, 900.0, false);

  std::cout << "   bass_ratio=" << (bass_after / bass_before)
            << ", vocal_attenuation_ratio=" << (vox_after / vox_before)
            << ", side_ratio=" << (side_after / side_before) << "\n";
  CHECK(bass_after / bass_before > 0.70);
  CHECK(vox_after / vox_before < 0.25);  // >12 dB vocal reduction
  CHECK(side_after / side_before > 0.85);

  // Honest failure: non-existent source MUST fail and NEVER write/copy output
  std::string bad_dst = tmp_dir + "/should_not_exist.wav";
  auto fail_res = studio::karaoke::process_centre_vocal_reduction_builtin(tmp_dir + "/missing.wav", bad_dst);
  CHECK(!fail_res.ok);
  CHECK(!fail_res.error.empty());
  CHECK(!fs::exists(bad_dst));
}

void test_library_and_path_security(const std::string& tmp_dir) {
  std::cout << "-- Testing MusicLibrary, Catalog, Queue & Path Security --\n";
  CHECK(studio::library::is_safe_id("local_0123abcd"));
  CHECK(!studio::library::is_safe_id("../etc/passwd"));
  CHECK(!studio::library::is_safe_id("foo/bar"));
  CHECK(!studio::library::is_safe_id("foo\\bar"));

  std::string out_p;
  CHECK(studio::library::resolve_safe_child_path(tmp_dir, "good.wav", out_p));
  CHECK(!studio::library::resolve_safe_child_path(tmp_dir, "../escape.wav", out_p));
  CHECK(!studio::library::resolve_safe_child_path(tmp_dir, "sub/file.wav", out_p));

  studio::library::MusicLibrary lib(tmp_dir + "/libdata", "data/catalog.json");
  CHECK(lib.load());
  auto cat = lib.get_catalog();
  CHECK(!cat.empty());
  for (const auto& c : cat) {
    CHECK(c.source_type == "online_catalog");
    CHECK(!c.media_available);
  }

  studio::library::TrackEntry imp;
  std::string err;
  CHECK(lib.import_local_audio(tmp_dir + "/song.wav", "Test Song", "Test Artist", imp, &err));
  CHECK(imp.media_available);
  CHECK(lib.save_track_lyrics(imp.id, "[00:01.00] Hello Studio\n", true, "manual"));

  lib.enqueue(imp);
  CHECK(lib.get_queue().size() == 1);
  std::string pref_key = ytl::track_preference_key(ytl::TrackInfo{imp.title, imp.artist, "", 0.0, imp.title});
  lib.set_track_offset_ms(pref_key, -150);

  // Reload from disk and verify persistence
  studio::library::MusicLibrary lib2(tmp_dir + "/libdata", "data/catalog.json");
  CHECK(lib2.load());
  studio::library::TrackEntry loaded;
  CHECK(lib2.get_track(imp.id, loaded));
  CHECK(loaded.title == "Test Song");
  CHECK(loaded.lyrics_status == "synced");
  CHECK(lib2.get_queue().size() == 1);
  CHECK(lib2.get_track_offset_ms(pref_key) == -150);
}

void test_server_security_and_api(const std::string& tmp_dir) {
  std::cout << "-- Testing StudioServer Security (Host/Origin/Token/Traversal) & API --\n";
  studio::audio::AudioEngine engine;
  studio::audio::OutputEndpointConfig ep;
  ep.id = "bt1";
  ep.name = "Living Room BT";
  ep.enabled = true;
  ep.is_bluetooth = true;
  ep.bluetooth_latency_ms = 120.0;
  ep.dsp.bypass = false;
  ep.dsp.clarity = studio::audio::ClarityPreset::ExtraCrisp;
  ep.dsp.channel_mode = studio::audio::ChannelMode::LeftOnly;
  engine.upsert_endpoint_config(ep);

  studio::library::MusicLibrary lib(tmp_dir + "/libdata", "data/catalog.json");
  CHECK(lib.load());

  studio::server::StudioServer srv(engine, lib, "ui");
  CHECK(srv.start(0));
  CHECK(srv.port() > 0);
  CHECK(srv.token().size() == 64);
  std::string host = "127.0.0.1:" + std::to_string(srv.port());

  // 1. Reject bad Host (DNS rebinding defence)
  {
    studio::server::HttpRequest req{"GET", "/api/state", "", {{"host", "evil.com"}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 403);
  }
  // 2. Reject bad Origin (no wildcard CORS)
  {
    studio::server::HttpRequest req{"GET", "/api/state", "", {{"host", host}, {"origin", "https://evil.com"}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 403);
  }
  // 3. Reject cross-site Sec-Fetch-Site
  {
    studio::server::HttpRequest req{"GET", "/api/state", "", {{"host", host}, {"sec-fetch-site", "cross-site"}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 403);
  }
  // 4. Reject missing X-Studio-Token
  {
    studio::server::HttpRequest req{"POST", "/api/routing/test-tone", "", {{"host", host}}, "{}"};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 403);
  }
  // 5. Reject path traversal on DELETE /api/library/..%2Ffoo
  {
    studio::server::HttpRequest req{"DELETE", "/api/library/..%2Ffoo", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 400);
  }
  // 6. Reject static traversal
  {
    studio::server::HttpRequest req{"GET", "/../LICENSE", "", {{"host", host}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 400);
  }
  // 7. Authorized GET / injects session token
  {
    studio::server::HttpRequest req{"GET", "/", "", {{"host", host}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    CHECK(r.body.find(srv.token()) != std::string::npos);
    CHECK(r.body.find("__STUDIO_TOKEN_PLACEHOLDER__") == std::string::npos);
  }
  // 8. Authorized GET /api/state + Copilot Q&A + safe repair execution
  {
    studio::server::HttpRequest req{"GET", "/api/state", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    CHECK(r.body.find("Living Room BT") != std::string::npos);
  }
  {
    studio::server::HttpRequest req{"POST", "/api/copilot/ask", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                    "{\"question\":\"Why is my Bluetooth speaker behind and why is left speaker distorted?\"}"};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    CHECK(r.body.find("Living Room BT") != std::string::npos);
    CHECK(r.body.find("reset_bypass_dsp") != std::string::npos);
  }
  {
    studio::server::HttpRequest req{"POST", "/api/copilot/apply", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                    "{\"action_id\":\"reset_bypass_dsp\"}"};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    auto eps = engine.get_endpoint_configs();
    CHECK(eps.size() == 1);
    CHECK(eps[0].dsp.bypass == true);
    CHECK(eps[0].dsp.clarity == studio::audio::ClarityPreset::Off);
    CHECK(eps[0].dsp.channel_mode == studio::audio::ChannelMode::Stereo);
  }
  // 9. Reject unsupported audio import extension & verify transport + live lyrics + diagnostics report
  {
    studio::server::HttpRequest req{"POST", "/api/library/import", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                    "{\"file_path\":\"/etc/passwd\"}"};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 400);
  }
  {
    auto tracks = lib.list_tracks();
    CHECK(!tracks.empty());
    studio::server::HttpRequest load_req{"POST", "/api/transport/load", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                         "{\"track_id\":\"" + tracks[0].id + "\"}"};
    auto lr = srv.handle_http_request(load_req);
    CHECK(lr.status == 200);

    studio::server::HttpRequest cur_req{"GET", "/api/lyrics/current", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto cr = srv.handle_http_request(cur_req);
    CHECK(cr.status == 200);
    CHECK(cr.body.find("Hello Studio") != std::string::npos);

    studio::server::HttpRequest off_req{"POST", "/api/lyrics/offset", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                        "{\"delta_ms\":100}"};
    auto orsp = srv.handle_http_request(off_req);
    CHECK(orsp.status == 200);
    CHECK(orsp.body.find("-50") != std::string::npos);
  }
  {
    studio::server::HttpRequest req{"GET", "/api/diagnostics/report", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    CHECK(r.body.find("Living Room BT") != std::string::npos);
  }
  // 10. Bluetooth/device scan & static stage backdrop image serving
  {
    studio::server::HttpRequest req{"POST", "/api/devices/scan", "", {{"host", host}, {"x-studio-token", srv.token()}}, "{}"};
    auto r = srv.handle_http_request(req);
    CHECK(r.status == 200);
    CHECK(r.body.find("Living Room BT") != std::string::npos);
    CHECK(r.body.find("Bluetooth") != std::string::npos);

    studio::server::HttpRequest img_req{"GET", "/mountain-night.jpg", "", {{"host", host}}, ""};
    auto ir = srv.handle_http_request(img_req);
    CHECK(ir.status == 200);
    CHECK(ir.content_type == "image/jpeg");
  }
  // 11. Acoustic Reference+Target calibration API (idle, reject premature apply, start + cancel)
  {
    studio::audio::OutputEndpointConfig ref_ep;
    ref_ep.id = "ref1";
    ref_ep.name = "Wired Primary";
    ref_ep.is_primary = true;
    ref_ep.enabled = true;
    ref_ep.is_connected = true;
    engine.upsert_endpoint_config(ref_ep);

    studio::server::HttpRequest st_req{"GET", "/api/routing/calibrate/status", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto sr = srv.handle_http_request(st_req);
    CHECK(sr.status == 200);
    CHECK(sr.body.find("\"state\":\"idle\"") != std::string::npos);

    studio::server::HttpRequest bad_apply{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          "{\"action\":\"apply\"}"};
    CHECK(srv.handle_http_request(bad_apply).status == 400);

    studio::server::HttpRequest start_req{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          "{\"action\":\"start\",\"reference_endpoint_id\":\"ref1\",\"target_endpoint_id\":\"bt1\"}"};
    auto str = srv.handle_http_request(start_req);
    CHECK(str.status == 200);
    CHECK(str.body.find("\"state\":\"preparing_mic\"") != std::string::npos);

    studio::server::HttpRequest can_req{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                        "{\"action\":\"cancel\"}"};
    auto cr = srv.handle_http_request(can_req);
    CHECK(cr.status == 200);
    CHECK(cr.body.find("\"state\":\"cancelled\"") != std::string::npos);
  }
  // 12. Whisper status & non-Windows honesty check
  {
    studio::server::HttpRequest st_req{"GET", "/api/copilot/status", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto sr = srv.handle_http_request(st_req);
    CHECK(sr.status == 200);
    CHECK(sr.body.find("\"whisper_supported\":false") != std::string::npos);

    auto tracks = lib.list_tracks();
    studio::server::HttpRequest w_req{"POST", "/api/whisper/transcribe", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                      "{\"track_id\":\"" + tracks[0].id + "\"}"};
    auto wr = srv.handle_http_request(w_req);
    CHECK(wr.status == 503);
  }

  srv.stop();
}

void test_desktop_lyrics_smtc_timing(const std::string& tmp_dir) {
  std::cout << "-- Testing Priority 2: SMTC Lyric Timing, Untimed Safety & Track Changes --\n";
  studio::audio::AudioEngine engine;
  studio::library::MusicLibrary lib(tmp_dir + "/smtc_lib");
  auto st = lib.get_settings();
  st.global_sync_offset_ms = 200;  // +200 ms global offset
  lib.update_settings(st);

  studio::win::DesktopLyricsManager mgr(engine, lib, "");
  mgr.apply_settings(st);
  mgr.start();

  // 1. External SMTC Playing with valid LastUpdatedTime (`upd > 0`)
  ytl::TrackInfo tr1;
  bool need_fetch = mgr.process_smtc_json(
      R"({"ok":1,"status":"playing","title":"Midnight City","artist":"M83","dur":243.0,"pos":10.0,"upd":1700000000000,"stale":0})",
      1000, &tr1);
  CHECK(need_fetch);
  CHECK(tr1.title == "Midnight City");

  ytl::Lyrics synced_lyr;
  synced_lyr.synced = true;
  synced_lyr.source = "lrclib";
  synced_lyr.lines = {
      {5000, "Line 0 at 5s"},
      {10500, "Line 1 at 10.5s"},
      {12500, "Line 2 at 12.5s"},
  };
  mgr.set_external_lyrics_result(ytl::track_key(tr1), "ready", synced_lyr);

  // At t=1000: pos=10000 + global 200 = 10200 -> Line 0
  auto s0 = mgr.get_display_snapshot(1000);
  CHECK(s0.active && !s0.from_studio_transport && s0.playing);
  CHECK(s0.effective_pos_ms == 10200);
  CHECK(s0.active_index == 0);

  // At t=1400 (+400 ms elapsed): pos=10600 -> Line 1
  auto s1 = mgr.get_display_snapshot(1400);
  CHECK(s1.effective_pos_ms == 10600);
  CHECK(s1.active_index == 1);

  // Per-track offset +1900 ms -> 10600 + 1900 = 12500 -> Line 2
  int new_off = mgr.adjust_active_offset_ms(1900);
  CHECK(new_off == 1900);
  auto s2 = mgr.get_display_snapshot(1400);
  CHECK(s2.effective_pos_ms == 12500);
  CHECK(s2.active_index == 2);

  // 2. Paused & Buffering ("changing"): position must NOT advance over time
  mgr.process_smtc_json(
      R"({"ok":1,"status":"paused","title":"Midnight City","artist":"M83","dur":243.0,"pos":15.0,"upd":1700000005000,"stale":0})",
      2000, nullptr);
  auto sp = mgr.get_display_snapshot(9000);  // 7s later while paused!
  CHECK(!sp.playing);
  CHECK(sp.effective_pos_ms == 15000 + 200 + 1900);

  // 3. Stale or missing timeline (`stale: 1` or `upd: 0`): do NOT invent playback extrapolation
  mgr.process_smtc_json(
      R"({"ok":1,"status":"playing","title":"Midnight City","artist":"M83","dur":243.0,"pos":20.0,"upd":0,"stale":0})",
      3000, nullptr);
  auto sno_upd = mgr.get_display_snapshot(8000);
  CHECK(!sno_upd.playing);
  CHECK(sno_upd.effective_pos_ms == 20000 + 200 + 1900);

  // 4. Track change MUST immediately clear old track's lyrics
  ytl::TrackInfo tr2;
  bool changed = mgr.process_smtc_json(
      R"({"ok":1,"status":"playing","title":"Starlight","artist":"Muse","dur":240.0,"pos":1.0,"upd":1700000010000,"stale":0})",
      4000, &tr2);
  CHECK(changed);
  auto sc = mgr.get_display_snapshot(4000);
  CHECK(sc.lyrics.lines.empty());
  CHECK(sc.context.lyrics_state == "searching");
  CHECK(sc.active_index == -1);

  // 5. Untimed lyrics MUST keep active_index == -1 even as position advances
  ytl::Lyrics plain_lyr;
  plain_lyr.synced = false;
  plain_lyr.lines = {{0, "Far away"}, {0, "This ship has taken me"}};
  mgr.set_external_lyrics_result(ytl::track_key(tr2), "ready", plain_lyr);
  auto su = mgr.get_display_snapshot(12000);
  CHECK(su.active && !su.synced && su.active_index == -1);

  // 6. Stopped / Missing session ("none") clears lyrics cleanly
  mgr.process_smtc_json(R"({"ok":1,"status":"none","title":"","artist":"","pos":0,"dur":0})", 13000, nullptr);
  auto sn = mgr.get_display_snapshot(13000);
  CHECK(!sn.active);
  CHECK(sn.lyrics.lines.empty());
  CHECK(sn.context.lyrics_state == "idle");

  // 7. Studio Track override uses Studio Transport position + offset
  mgr.set_studio_track("t1", "Studio Song", "Artist", synced_lyr, -300);
  auto ss = mgr.get_display_snapshot(14000);
  CHECK(ss.active && ss.from_studio_transport);
  CHECK(ss.effective_pos_ms == 200 - 300);  // transport=0 + global 200 - track 300

  mgr.stop();
}

void test_copilot_local_backends_and_security(const std::string& tmp_dir) {
  std::cout << "-- Testing Priority 5: Local AI Backends (Ollama/llama.cpp/Offline) & Guardrails --\n";

  // 1. Endpoint loopback validator blocks non-loopback / non-http URLs
  auto ok_o = studio::copilot::parse_local_endpoint("http://127.0.0.1:11435/proxy/", 11434);
  CHECK(ok_o.valid && ok_o.host == "127.0.0.1" && ok_o.port == 11435 && ok_o.base_path == "/proxy");
  auto ok_l = studio::copilot::parse_local_endpoint("http://localhost:8081", 8080);
  CHECK(ok_l.valid && ok_l.host == "localhost" && ok_l.port == 8081);
  auto bad_remote = studio::copilot::parse_local_endpoint("https://api.example.com/v1", 8080);
  CHECK(!bad_remote.valid);
  auto bad_lan = studio::copilot::parse_local_endpoint("http://192.168.1.20:11434", 11434);
  CHECK(!bad_lan.valid);

  // 2. Ollama & llama.cpp payload/response parsing
  std::vector<std::string> o_models;
  CHECK(studio::copilot::parse_ollama_tags_response(R"({"models":[{"name":"qwen3.5:0.8b"},{"name":"llama3.2:1b"}]})", o_models));
  CHECK(o_models.size() == 2 && o_models[0] == "qwen3.5:0.8b");

  std::string o_reply;
  CHECK(studio::copilot::parse_ollama_chat_response(R"({"message":{"role":"assistant","content":"Check Bluetooth buffer."}})", o_reply));
  CHECK(o_reply == "Check Bluetooth buffer.");

  std::vector<std::string> l_models;
  CHECK(studio::copilot::parse_llama_cpp_models_response(R"({"data":[{"id":"qwen2.5-0.5b-instruct.gguf"}]})", l_models));
  CHECK(l_models.size() == 1 && l_models[0] == "qwen2.5-0.5b-instruct.gguf");

  std::string l_reply;
  CHECK(studio::copilot::parse_llama_cpp_chat_response(
      R"({"choices":[{"index":0,"message":{"role":"assistant","content":"Switch to Studio Transport."}}]})", l_reply));
  CHECK(l_reply == "Switch to Studio Transport.");

  std::string o_req = studio::copilot::build_ollama_chat_payload("qwen3.5:0.8b", "hello", false);
  CHECK(o_req.find("\"num_gpu\":0") != std::string::npos);
  std::string l_req = studio::copilot::build_llama_cpp_chat_payload("local-gguf", "hello");
  CHECK(l_req.find("\"model\":\"local-gguf\"") != std::string::npos);

  // 3. Offline diagnostic_only & clean fallback
  studio::audio::AudioEngine engine;
  studio::audio::OutputEndpointConfig ep;
  ep.id = "bt-99";
  ep.name = "Hallway BT";
  ep.enabled = true;
  ep.is_bluetooth = true;
  ep.bluetooth_latency_ms = 140.0;
  engine.upsert_endpoint_config(ep);

  studio::library::MusicLibrary lib(tmp_dir + "/copilot_lib");
  auto s = lib.get_settings();
  s.copilot_enabled = true;
  s.copilot_backend = "diagnostic_only";
  auto det = studio::copilot::ask_copilot("Why is my Bluetooth speaker behind?", engine.get_diagnostics(), {}, s);
  CHECK(!det.used_local_llm && det.model_used == "deterministic-diagnostics");
  CHECK(det.answer.find("Hallway BT") != std::string::npos);

  // Fallback when llama_cpp unreachable
  s.copilot_backend = "llama_cpp";
  s.copilot_endpoint = "http://127.0.0.1:8089";
  auto fb = studio::copilot::ask_copilot("Why is my Bluetooth speaker behind?", engine.get_diagnostics(), {}, s);
  CHECK(!fb.used_local_llm);
  CHECK(fb.answer.find("127.0.0.1:8089") != std::string::npos);

  // 4. Server settings reject remote AI endpoint & non-whitelisted repairs
  studio::server::StudioServer srv(engine, lib, fs::current_path().string() + "/ui");
  std::string host = "127.0.0.1:" + std::to_string(srv.port() ? srv.port() : 45000);
  studio::server::HttpRequest ok_cfg{"POST", "/api/settings", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                     R"({"copilot_backend":"llama_cpp","copilot_endpoint":"http://127.0.0.1:8081","copilot_model":"qwen.gguf"})"};
  CHECK(srv.handle_http_request(ok_cfg).status == 200);
  CHECK(lib.get_settings().copilot_backend == "llama_cpp");
  CHECK(lib.get_settings().copilot_endpoint == "http://127.0.0.1:8081");

  studio::server::HttpRequest bad_cfg{"POST", "/api/settings", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                      R"({"copilot_backend":"ollama","copilot_endpoint":"https://cloud.example.com"})"};
  CHECK(srv.handle_http_request(bad_cfg).status == 400);

  studio::server::HttpRequest bad_rep{"POST", "/api/copilot/apply", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                      R"({"action_id":"run_powershell"})"};
  CHECK(srv.handle_http_request(bad_rep).status == 400);

  // 5. Priority 6 static traversal, sibling prefix & UI XSS hardening checks
  studio::server::HttpRequest enc_trav{"GET", "/%2e%2e/src/main.cpp", "", {{"host", host}}, ""};
  CHECK(srv.handle_http_request(enc_trav).status == 400);
  studio::server::HttpRequest dir_req{"GET", "/.", "", {{"host", host}}, ""};
  CHECK(srv.handle_http_request(dir_req).status != 200);

  std::string out_safe;
  fs::create_directories(tmp_dir + "/base");
  fs::create_directories(tmp_dir + "/base_sibling");
  CHECK(!studio::library::resolve_safe_child_path(tmp_dir + "/base", "../base_sibling/x.txt", out_safe));

  // Verify ui/app.js contains zero unsafe innerHTML assignments
  std::ifstream app_js(fs::current_path().string() + "/ui/app.js");
  std::string app_src((std::istreambuf_iterator<char>(app_js)), std::istreambuf_iterator<char>());
  CHECK(!app_src.empty());
  CHECK(app_src.find("innerHTML") == std::string::npos);

  // 6. Fail-closed OS CSPRNG refusal test
  studio::server::DesktopLyricsBridge fail_rng_bridge;
  fail_rng_bridge.os_random_bytes = [](uint8_t*, size_t, std::string* err) {
    if (err) *err = "Simulated OS CSPRNG hardware fault";
    return false;
  };
  studio::server::StudioServer fail_srv(engine, lib, fs::current_path().string() + "/ui", fail_rng_bridge);
  CHECK(fail_srv.token().empty());
  CHECK(fail_srv.authorized_ui_url().empty());
  CHECK(!fail_srv.last_error().empty());
  CHECK(fail_srv.last_error().find("CSPRNG") != std::string::npos);
  CHECK(!fail_srv.start(0));
  studio::server::HttpRequest fail_api{"GET", "/api/state", "", {{"host", "127.0.0.1:45000"}}, ""};
  CHECK(fail_srv.handle_http_request(fail_api).status == 403);
}

void test_updater_manifest_sha256_and_routes(const std::string& tmp_dir) {
  std::cout << "[Test] Updater SemVer, SHA-256, Manifest Validation & Routes...\n";
  // 1. SemVer + prerelease precedence
  studio::updater::StudioVersion v_dev{}, v_rel{}, v_next_dev{};
  CHECK(studio::updater::parse_studio_version("v1.0.0-dev", v_dev));
  CHECK(studio::updater::parse_studio_version("1.0.0", v_rel));
  CHECK(studio::updater::parse_studio_version("1.0.1-dev", v_next_dev));
  CHECK(studio::updater::compare_studio_versions(v_rel, v_dev) > 0);
  CHECK(studio::updater::compare_studio_versions(v_next_dev, v_rel) > 0);
  CHECK(studio::updater::compare_studio_versions(v_dev, v_dev) == 0);

  studio::updater::StudioVersion bad_v{};
  CHECK(!studio::updater::parse_studio_version("", bad_v));
  CHECK(!studio::updater::parse_studio_version("01.0.0", bad_v));
  CHECK(!studio::updater::parse_studio_version("1.0", bad_v));
  CHECK(!studio::updater::parse_studio_version("1.0.0-", bad_v));

  // 2. Standard FIPS 180-4 SHA-256 test vectors
  CHECK(studio::updater::sha256_bytes_hex(nullptr, 0) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  const uint8_t abc[] = {'a', 'b', 'c'};
  CHECK(studio::updater::sha256_bytes_hex(abc, 3) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  std::string sample_file = tmp_dir + "/sha_sample.bin";
  {
    std::ofstream f(sample_file, std::ios::binary | std::ios::trunc);
    f.write("abc", 3);
  }
  std::string fhex;
  uint64_t fbytes = 0;
  CHECK(studio::updater::sha256_file_hex(sample_file, fhex, &fbytes));
  CHECK(fbytes == 3);
  CHECK(fhex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  // 3. Strict version.json manifest validation
  const std::string valid_manifest = R"({
    "schema_version": 1,
    "repository": "DLinacre/AUDIO-STUDIO",
    "tag": "v1.0.1",
    "version": "1.0.1",
    "channel": "stable",
    "architecture": "x64",
    "installer_asset": "LIN4CRE-AudioStudio-Setup.exe",
    "installer_url": "https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.1/LIN4CRE-AudioStudio-Setup.exe",
    "installer_sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
    "installer_size_bytes": 3102613,
    "release_notes_url": "https://github.com/DLinacre/AUDIO-STUDIO/releases/tag/v1.0.1"
  })";
  studio::updater::StudioReleaseManifest parsed{};
  std::string merr;
  CHECK(studio::updater::parse_studio_release_manifest(valid_manifest, parsed, &merr));
  CHECK(parsed.version == "1.0.1");
  CHECK(parsed.installer_size_bytes == 3102613ULL);

  // Reject tampered URL, missing hash, or zero size
  const std::string bad_url_manifest = R"({
    "schema_version": 1,
    "repository": "DLinacre/AUDIO-STUDIO",
    "tag": "v1.0.1",
    "version": "1.0.1",
    "channel": "stable",
    "architecture": "x64",
    "installer_asset": "LIN4CRE-AudioStudio-Setup.exe",
    "installer_url": "https://evil.example.com/LIN4CRE-AudioStudio-Setup.exe",
    "installer_sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
    "installer_size_bytes": 3102613
  })";
  CHECK(!studio::updater::parse_studio_release_manifest(bad_url_manifest, parsed, &merr));

  const std::string bad_hash_manifest = R"({
    "schema_version": 1,
    "repository": "DLinacre/AUDIO-STUDIO",
    "tag": "v1.0.1",
    "version": "1.0.1",
    "channel": "stable",
    "architecture": "x64",
    "installer_asset": "LIN4CRE-AudioStudio-Setup.exe",
    "installer_url": "https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.1/LIN4CRE-AudioStudio-Setup.exe",
    "installer_sha256": "unreadable",
    "installer_size_bytes": 3102613
  })";
  CHECK(!studio::updater::parse_studio_release_manifest(bad_hash_manifest, parsed, &merr));

  // 4. Releases API selector
  const std::string rel_arr = R"([
    {"tag_name":"v1.1.0-dev","draft":true,"prerelease":true,"assets":[{"name":"version.json","browser_download_url":"https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.1.0-dev/version.json"}]},
    {"tag_name":"v1.0.1-dev","draft":false,"prerelease":true,"assets":[{"name":"version.json","browser_download_url":"https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.1-dev/version.json"}]},
    {"tag_name":"v1.0.0","draft":false,"prerelease":false,"assets":[{"name":"version.json","browser_download_url":"https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.0/version.json"}]}
  ])";
  std::string picked_url, picked_tag;
  CHECK(studio::updater::pick_latest_release_version_json_url(rel_arr, true, picked_url, picked_tag));
  CHECK(picked_tag == "v1.0.1-dev");
  CHECK(studio::updater::pick_latest_release_version_json_url(rel_arr, false, picked_url, picked_tag));
  CHECK(picked_tag == "v1.0.0");

  // 5. UpdateManager & /api/updates routes + settings persistence
  studio::audio::AudioEngine engine;
  studio::library::MusicLibrary lib(tmp_dir + "/upd_lib");
  lib.load();
  studio::updater::UpdateManager mgr("1.0.0-dev", "development", tmp_dir);

  studio::server::DesktopLyricsBridge bridge;
  bridge.get_update_status_json = [&mgr]() { return mgr.status_json(); };
  bridge.trigger_update_check = [&mgr]() { return mgr.check_now(false); };
  bridge.trigger_update_install = [&mgr]() { return mgr.download_and_install(); };
  bridge.trigger_update_cancel = [&mgr]() { mgr.cancel(); };

  studio::server::StudioServer srv(engine, lib, fs::current_path().string() + "/ui", bridge);
  std::string host = "127.0.0.1:45000";
  auto upd_get = srv.handle_http_request({"GET", "/api/updates", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""});
  CHECK(upd_get.status == 200);
  CHECK(upd_get.body.find("\"support_url\":\"https://www.paypal.me/dlinacre16\"") != std::string::npos);

  auto upd_set = srv.handle_http_request({"POST", "/api/settings", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          R"({"auto_check_updates":false,"auto_install_updates":false,"follow_windows_default":false})"});
  CHECK(upd_set.status == 200);
  CHECK(!lib.get_settings().auto_check_updates);
  CHECK(!lib.get_settings().auto_install_updates);
  CHECK(!lib.get_settings().follow_windows_default);
  CHECK(!engine.follow_windows_default());

  auto mode_fw = srv.handle_http_request({"POST", "/api/routing/mode", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          R"({"follow_windows_default":true})"});
  CHECK(mode_fw.status == 200);
  CHECK(lib.get_settings().follow_windows_default);
  CHECK(engine.follow_windows_default());

  auto upd_inst = srv.handle_http_request({"POST", "/api/updates/install", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""});
  CHECK(upd_inst.status == 409);
}

void test_speaker_scenes_and_soft_limiter(const std::string& tmp_dir) {
  std::cout << "-- Testing v1.1.0 Speaker Scenes, soft_limiter persistence & pick-file --\n";
  std::string lib_dir = tmp_dir + "/scenes_lib";
  studio::audio::AudioEngine engine;
  studio::audio::OutputEndpointConfig ep1;
  ep1.id = "sp-desk";
  ep1.name = "Desk Monitor";
  ep1.is_primary = true;
  ep1.enabled = true;
  ep1.dsp.volume = 0.8f;
  ep1.dsp.soft_limiter = false;
  engine.upsert_endpoint_config(ep1);

  studio::audio::OutputEndpointConfig ep2;
  ep2.id = "sp-room";
  ep2.name = "Living Room BT";
  ep2.is_bluetooth = true;
  ep2.enabled = true;
  ep2.user_offset_ms = 45.0;
  ep2.dsp.volume = 1.1f;
  ep2.dsp.soft_limiter = true;
  engine.upsert_endpoint_config(ep2);

  studio::library::MusicLibrary lib(lib_dir);
  lib.load();
  studio::server::StudioServer srv(engine, lib, fs::current_path().string() + "/ui");
  std::string host = "127.0.0.1:45001";

  // 1. Save a Speaker Scene
  auto save_r = srv.handle_http_request(
      {"POST", "/api/scenes", "", {{"host", host}, {"x-studio-token", srv.token()}},
       R"({"action":"save","name":"Living Room Party"})"});
  CHECK(save_r.status == 200);
  CHECK(save_r.body.find("\"id\":\"living_room_party\"") != std::string::npos);

  // 2. Change endpoint volume + soft_limiter, verify persistence
  auto ep_r = srv.handle_http_request(
      {"POST", "/api/routing/endpoint", "", {{"host", host}, {"x-studio-token", srv.token()}},
       R"({"id":"sp-room","volume":0.35,"enabled":false,"soft_limiter":false})"});
  CHECK(ep_r.status == 200);
  bool found_room = false;
  for (const auto& c : engine.get_endpoint_configs()) {
    if (c.id == "sp-room") {
      found_room = true;
      CHECK(!c.enabled);
      CHECK(!c.dsp.soft_limiter);
      CHECK(std::abs(c.dsp.volume - 0.35f) < 0.01f);
    }
  }
  CHECK(found_room);

  // 3. Re-load library from disk and confirm scene + soft_limiter persisted cleanly
  studio::library::MusicLibrary lib2(lib_dir);
  lib2.load();
  auto s2 = lib2.get_settings();
  CHECK(s2.scenes.size() == 1);
  CHECK(s2.scenes[0].id == "living_room_party");
  CHECK(s2.scenes[0].endpoints.size() == 2);

  // 4. Apply saved scene -> restores sp-room enabled=true, volume=1.1, soft_limiter=true
  auto app_r = srv.handle_http_request(
      {"POST", "/api/scenes", "", {{"host", host}, {"x-studio-token", srv.token()}},
       R"({"action":"apply","id":"living_room_party"})"});
  CHECK(app_r.status == 200);
  for (const auto& c : engine.get_endpoint_configs()) {
    if (c.id == "sp-room") {
      CHECK(c.enabled);
      CHECK(c.dsp.soft_limiter);
      CHECK(std::abs(c.dsp.volume - 1.1f) < 0.01f);
    }
  }

  // 5. Delete scene
  auto del_r = srv.handle_http_request(
      {"POST", "/api/scenes", "", {{"host", host}, {"x-studio-token", srv.token()}},
       R"({"action":"delete","id":"living_room_party"})"});
  CHECK(del_r.status == 200);
  CHECK(lib.get_settings().scenes.empty());

  // 6. Native file picker returns honest 503 on Linux headless
  auto pick_r = srv.handle_http_request(
      {"POST", "/api/library/pick-file", "", {{"host", host}, {"x-studio-token", srv.token()}}, "{}"});
  CHECK(pick_r.status == 503);
}

void test_zero_setup_troubleshooter(const std::string& tmp_dir) {
  std::cout << "[Test] Zero-setup offline troubleshooter (no Ollama needed)...\n";
  studio::library::MusicLibrary lib(tmp_dir + "/zero_setup_lib");
  auto defaults = lib.get_settings();
  CHECK(!defaults.copilot_enabled);
  CHECK(defaults.copilot_backend == "diagnostic_only");

  studio::audio::AudioEngine engine;
  engine.set_mode(studio::audio::EngineMode::LoopbackMirror);
  studio::audio::OutputEndpointConfig bt1;
  bt1.id = "sk100"; bt1.name = "Headphones (SK100)"; bt1.enabled = true; bt1.is_primary = true; bt1.is_bluetooth = true;
  studio::audio::OutputEndpointConfig bt2;
  bt2.id = "edifier"; bt2.name = "Headphones (EDIFIER R1280DBs)"; bt2.enabled = true; bt2.is_primary = false; bt2.is_bluetooth = true;
  engine.upsert_endpoint_config(bt1);
  engine.upsert_endpoint_config(bt2);

  studio::audio::EngineDiagnostics diag = engine.get_diagnostics();
  diag.primary_device_id = "sk100";
  diag.primary_device_name = "Headphones (SK100)";
  for (auto& ep : diag.endpoints) {
    if (ep.id == "edifier") ep.underruns = 3678;
  }

  auto resp = studio::copilot::ask_copilot("Can you help me set up this app properly?", diag, {}, defaults);
  CHECK(!resp.used_local_llm);
  CHECK(resp.answer.find("Ollama") == std::string::npos);
  CHECK(resp.answer.find("EDIFIER R1280DBs") != std::string::npos);
  CHECK(resp.answer.find("3678") != std::string::npos);
  CHECK(resp.answer.find("Bluetooth") != std::string::npos);
  CHECK(!resp.suggested_actions.empty());
}

void test_bt_latency_memory_and_hfp_guard(const std::string& tmp_dir) {
  std::cout << "[Test] v1.2.0 Persistent BT Latency Memory & HFP Auto-Guard...\n";
  const std::string lib_dir = tmp_dir + "/v120_lib";
  const std::string cid = "{11112222-3333-4444-5555-666677778888}";
  {
    studio::audio::AudioEngine engine;
    studio::library::MusicLibrary lib(lib_dir);
    studio::audio::OutputEndpointConfig a2dp;
    a2dp.id = "bt-old-id";
    a2dp.name = "Headphones (Studio BT)";
    a2dp.is_bluetooth = true;
    a2dp.is_hands_free = false;
    a2dp.is_connected = true;
    a2dp.container_id = cid;
    a2dp.enabled = false;
    engine.upsert_endpoint_config(a2dp);

    studio::audio::OutputEndpointConfig hfp;
    hfp.id = "bt-hfp-id";
    hfp.name = "Headset (Studio BT Hands-Free)";
    hfp.is_bluetooth = true;
    hfp.is_hands_free = true;
    hfp.is_connected = true;
    hfp.container_id = cid;
    hfp.enabled = true;
    engine.upsert_endpoint_config(hfp);

    studio::server::StudioServer srv(engine, lib, fs::current_path().string() + "/ui");
    std::string host = "127.0.0.1:" + std::to_string(srv.port() ? srv.port() : 45000);

    // 1. Save BT latency on old endpoint ID -> saved to bt_latency_profiles by container_id
    auto set_r = srv.handle_http_request(
        {"POST", "/api/routing/endpoint", "", {{"host", host}, {"x-studio-token", srv.token()}},
         R"({"id":"bt-old-id","bluetooth_latency_ms":135,"user_offset_ms":-12})"});
    CHECK(set_r.status == 200);
    CHECK(!lib.get_settings().bt_latency_profiles.empty());

    // 2. Apply HFP Auto-Guard -> disables HFP and enables A2DP stereo sibling
    auto hfp_r = srv.handle_http_request(
        {"POST", "/api/copilot/apply", "", {{"host", host}, {"x-studio-token", srv.token()}},
         R"({"action_id":"fix_hfp_guard"})"});
    CHECK(hfp_r.status == 200);
    bool a2dp_on = false, hfp_off = false;
    for (const auto& c : engine.get_endpoint_configs()) {
      if (c.id == "bt-old-id" && c.enabled) a2dp_on = true;
      if (c.id == "bt-hfp-id" && !c.enabled) hfp_off = true;
    }
    CHECK(a2dp_on && hfp_off);
  }

  // 3. Reload library on a NEW WASAPI endpoint ID with the same container_id -> auto-restores latency!
  studio::library::MusicLibrary lib2(lib_dir);
  lib2.load();
  CHECK(lib2.get_settings().hfp_auto_guard);
  CHECK(!lib2.get_settings().bt_latency_profiles.empty());

  studio::audio::AudioEngine engine2;
  studio::audio::OutputEndpointConfig re_paired;
  re_paired.id = "bt-new-wasapi-id";
  re_paired.name = "Headphones (Studio BT)";
  re_paired.is_bluetooth = true;
  re_paired.is_connected = true;
  re_paired.container_id = cid;
  re_paired.bt_latency_source = "none";
  engine2.upsert_endpoint_config(re_paired);

  studio::server::StudioServer srv2(engine2, lib2, fs::current_path().string() + "/ui");
  std::string host2 = "127.0.0.1:" + std::to_string(srv2.port() ? srv2.port() : 45000);
  auto st_r = srv2.handle_http_request({"GET", "/api/state", "", {{"host", host2}, {"x-studio-token", srv2.token()}}, ""});
  CHECK(st_r.status == 200);
  CHECK(st_r.body.find("\"bt_latency_source\":\"memory\"") != std::string::npos);
  bool restored = false;
  for (const auto& c : engine2.get_endpoint_configs()) {
    if (c.id == "bt-new-wasapi-id") {
      restored = (std::abs(c.bluetooth_latency_ms - 135.0) < 0.01 &&
                  std::abs(c.user_offset_ms - (-12.0)) < 0.01 &&
                  c.bt_latency_source == "memory");
    }
  }
  CHECK(restored);
}

void test_folder_and_batch_import(const std::string& tmp_dir) {
  std::cout << "[Test] v1.2.1 Folder & Multi-File Library Import...\n";
  const std::string music_root = tmp_dir + "/music_folder";
  const std::string sub_dir = music_root + "/SubAlbum";
  std::error_code ec;
  fs::create_directories(sub_dir, ec);

  std::vector<float> tone(48000 / 10 * 2, 0.1f);
  CHECK(write_test_wav(music_root + "/01 Artist One - First Song.wav", 48000, tone));
  CHECK(write_test_wav(music_root + "/02 Artist Two - Second Song.wav", 48000, tone));
  CHECK(write_test_wav(sub_dir + "/03 Bonus Track.wav", 48000, tone));
  {
    std::ofstream bad(music_root + "/ignore_notes.txt");
    bad << "not audio";
  }

  studio::audio::AudioEngine engine;
  studio::library::MusicLibrary lib(tmp_dir + "/folder_lib");
  lib.load();
  studio::server::StudioServer srv(engine, lib, fs::current_path().string() + "/ui");
  std::string host = "127.0.0.1:" + std::to_string(srv.port() ? srv.port() : 45000);

  // 1. Non-recursive import: imports 2 top-level songs, ignores .txt and subfolder
  auto r1 = srv.handle_http_request(
      {"POST", "/api/library/import-folder", "", {{"host", host}, {"x-studio-token", srv.token()}},
       std::string("{\"folder_path\":\"") + studio::library::json_escape(music_root) + "\",\"recursive\":false}"});
  CHECK(r1.status == 200);
  CHECK(r1.body.find("\"imported_count\":2") != std::string::npos);
  CHECK(lib.list_tracks().size() == 2);

  // 2. Recursive import via /api/library/import auto-detect: skips 2 existing, imports 1 from SubAlbum!
  auto r2 = srv.handle_http_request(
      {"POST", "/api/library/import", "", {{"host", host}, {"x-studio-token", srv.token()}},
       std::string("{\"file_path\":\"") + studio::library::json_escape(music_root) + "\",\"recursive\":true}"});
  CHECK(r2.status == 200);
  CHECK(r2.body.find("\"is_folder\":true") != std::string::npos);
  CHECK(r2.body.find("\"imported_count\":1") != std::string::npos);
  CHECK(r2.body.find("\"skipped_existing\":2") != std::string::npos);
  CHECK(lib.list_tracks().size() == 3);

  // 3. Batch multi-file import (`file_paths`)
  const std::string extra_wav = tmp_dir + "/batch_extra.wav";
  CHECK(write_test_wav(extra_wav, 48000, tone));
  auto r3 = srv.handle_http_request(
      {"POST", "/api/library/import", "", {{"host", host}, {"x-studio-token", srv.token()}},
       std::string("{\"file_paths\":[\"") + studio::library::json_escape(extra_wav) + "\"]}"});
  CHECK(r3.status == 200);
  CHECK(r3.body.find("\"is_batch\":true") != std::string::npos);
  CHECK(r3.body.find("\"imported_count\":1") != std::string::npos);
  CHECK(lib.list_tracks().size() == 4);
}

}  // namespace

int main() {
  std::string tmp_dir = "/tmp/audio_studio_integ_test";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  test_vocal_reduction_honesty(tmp_dir);
  test_library_and_path_security(tmp_dir);
  test_server_security_and_api(tmp_dir);
  test_desktop_lyrics_smtc_timing(tmp_dir);
  test_copilot_local_backends_and_security(tmp_dir);
  test_updater_manifest_sha256_and_routes(tmp_dir);
  test_speaker_scenes_and_soft_limiter(tmp_dir);
  test_zero_setup_troubleshooter(tmp_dir);
  test_bt_latency_memory_and_hfp_guard(tmp_dir);
  test_folder_and_batch_import(tmp_dir);

  fs::remove_all(tmp_dir, ec);
  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
  }
  std::cout << "ALL INTEGRATION & SECURITY TESTS PASSED.\n";
  return 0;
}
