#include "../src/audio/engine.h"
#include "../src/copilot/copilot.h"
#include "../src/karaoke/vocal_processor.h"
#include "../src/library/library.h"
#include "../src/server/studio_server.h"
#include "../third_party/dr_libs/dr_wav.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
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
    CHECK(r.body.find("Bluetooth A2DP") != std::string::npos);

    studio::server::HttpRequest img_req{"GET", "/mountain-night.jpg", "", {{"host", host}}, ""};
    auto ir = srv.handle_http_request(img_req);
    CHECK(ir.status == 200);
    CHECK(ir.content_type == "image/jpeg");
  }
  // 11. Acoustic calibration API (idle, reject premature apply, start + cancel)
  {
    studio::server::HttpRequest st_req{"GET", "/api/routing/calibrate/status", "", {{"host", host}, {"x-studio-token", srv.token()}}, ""};
    auto sr = srv.handle_http_request(st_req);
    CHECK(sr.status == 200);
    CHECK(sr.body.find("\"state\":\"idle\"") != std::string::npos);

    studio::server::HttpRequest bad_apply{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          "{\"action\":\"apply\",\"endpoint_id\":\"bt-1\"}"};
    CHECK(srv.handle_http_request(bad_apply).status == 400);

    studio::server::HttpRequest start_req{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                          "{\"action\":\"start\",\"target_endpoint_id\":\"bt-1\"}"};
    auto str = srv.handle_http_request(start_req);
    CHECK(str.status == 200);
    CHECK(str.body.find("\"state\":\"capturing\"") != std::string::npos);

    studio::server::HttpRequest can_req{"POST", "/api/routing/calibrate", "", {{"host", host}, {"x-studio-token", srv.token()}},
                                        "{\"action\":\"cancel\"}"};
    auto cr = srv.handle_http_request(can_req);
    CHECK(cr.status == 200);
    CHECK(cr.body.find("\"state\":\"cancelled\"") != std::string::npos);
  }

  srv.stop();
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

  fs::remove_all(tmp_dir, ec);
  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
  }
  std::cout << "ALL INTEGRATION & SECURITY TESTS PASSED.\n";
  return 0;
}
