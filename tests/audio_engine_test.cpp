#include "../src/audio/bluetooth_discovery.h"
#include "../src/audio/dsp.h"
#include "../src/audio/engine.h"
#include "../src/audio/formats.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>

#define CHECK_OR_DIE(cond)                                                  \
  do {                                                                      \
    if (!(cond)) {                                                          \
      std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                         \
    }                                                                       \
  } while (0)
#ifdef assert
#undef assert
#endif
#define assert(cond) CHECK_OR_DIE(cond)

using namespace studio::audio;

namespace {

constexpr double kPi = 3.14159265358979323846;

void write_test_wav_pcm16(const std::string& path,
                          uint32_t sr,
                          const std::vector<float>& stereo) {
  FILE* f = std::fopen(path.c_str(), "wb");
  assert(f != nullptr);
  uint32_t frames = static_cast<uint32_t>(stereo.size() / 2);
  uint32_t data_bytes = frames * 4;
  uint32_t riff_size = 36 + data_bytes;
  uint16_t audio_fmt = 1;
  uint16_t channels = 2;
  uint32_t byte_rate = sr * 4;
  uint16_t block_align = 4;
  uint16_t bits = 16;

  std::fwrite("RIFF", 1, 4, f);
  std::fwrite(&riff_size, 4, 1, f);
  std::fwrite("WAVEfmt ", 1, 8, f);
  uint32_t fmt_size = 16;
  std::fwrite(&fmt_size, 4, 1, f);
  std::fwrite(&audio_fmt, 2, 1, f);
  std::fwrite(&channels, 2, 1, f);
  std::fwrite(&sr, 4, 1, f);
  std::fwrite(&byte_rate, 4, 1, f);
  std::fwrite(&block_align, 2, 1, f);
  std::fwrite(&bits, 2, 1, f);
  std::fwrite("data", 1, 4, f);
  std::fwrite(&data_bytes, 4, 1, f);

  std::vector<int16_t> pcm(stereo.size());
  for (size_t i = 0; i < stereo.size(); ++i) {
    float c = std::clamp(stereo[i], -1.0f, 1.0f);
    pcm[i] = static_cast<int16_t>(std::lround(c * 32767.0f));
  }
  std::fwrite(pcm.data(), sizeof(int16_t), pcm.size(), f);
  std::fclose(f);
}

void test_format_conversions() {
  std::printf("[TEST] Format conversions (PCM16, PCM24, PCM32, Float32, 5.1 surround)...\n");
  constexpr size_t N = 256;
  std::vector<float> src(N * 2);
  for (size_t i = 0; i < N; ++i) {
    src[i * 2] = 0.7f * std::sin(2.0f * static_cast<float>(kPi) * i / 32.0f);
    src[i * 2 + 1] = -0.5f * std::cos(2.0f * static_cast<float>(kPi) * i / 48.0f);
  }

  for (SampleFormat sf : {SampleFormat::Pcm16, SampleFormat::Pcm24, SampleFormat::Pcm32, SampleFormat::Float32}) {
    AudioFormat fmt;
    fmt.sample_rate = 48000;
    fmt.channels = 2;
    fmt.format = sf;
    fmt.bits_per_sample = (sf == SampleFormat::Pcm16) ? 16 : (sf == SampleFormat::Pcm24 ? 24 : 32);
    fmt.valid_bits_per_sample = fmt.bits_per_sample;
    assert(fmt.is_valid());

    std::vector<uint8_t> raw(N * fmt.block_align());
    std::vector<float> dst(N * 2);
    assert(convert_from_stereo_float(src.data(), N, fmt, raw.data()));
    assert(convert_to_stereo_float(raw.data(), N, fmt, dst.data()));

    double max_err = 0.0;
    for (size_t i = 0; i < N * 2; ++i) {
      max_err = std::max(max_err, static_cast<double>(std::abs(src[i] - dst[i])));
    }
    double tol = (sf == SampleFormat::Pcm16) ? 1e-4 : 1e-6;
    assert(max_err < tol);
  }

  // Test 5.1 WAVEFORMATEXTENSIBLE downmix
  AudioFormat fmt51;
  fmt51.sample_rate = 48000;
  fmt51.channels = 6;
  fmt51.bits_per_sample = 32;
  fmt51.valid_bits_per_sample = 32;
  fmt51.format = SampleFormat::Float32;
  fmt51.is_extensible = true;
  fmt51.channel_mask = kSpeakerFrontLeft | kSpeakerFrontRight | kSpeakerFrontCenter |
                       kSpeakerLowFrequency | kSpeakerBackLeft | kSpeakerBackRight;
  std::vector<float> in51(6, 0.0f);
  in51[0] = 0.4f;  // FL
  in51[1] = -0.3f; // FR
  in51[2] = 0.2f;  // FC -> contributes 0.2 * 0.7071 to both L and R
  in51[3] = 0.9f;  // LFE (omitted from stereo fold)
  std::vector<float> out2(2, 0.0f);
  assert(convert_to_stereo_float(reinterpret_cast<const uint8_t*>(in51.data()), 1, fmt51, out2.data()));
  assert(std::abs(out2[0] - (0.4f + 0.2f * 0.70710678f)) < 1e-5f);
  assert(std::abs(out2[1] - (-0.3f + 0.2f * 0.70710678f)) < 1e-5f);
}

void test_natural_bypass_and_channel_modes() {
  std::printf("[TEST] Natural unity-gain bypass, stereo separation, & channel routing...\n");
  ContinuousResampler res(32768);
  res.reset(48000.0);

  constexpr size_t N = 2048;
  std::vector<float> in(N * 2);
  for (size_t i = 0; i < N; ++i) {
    in[i * 2] = 0.6f * std::sin(2.0f * static_cast<float>(kPi) * 1000.0f * i / 48000.0f);
    in[i * 2 + 1] = 0.0f;  // Right channel strictly silent!
  }
  res.push(in.data(), N);

  SpeakerDspConfig cfg;  // Default: bypass=true, volume=1.0, clarity=Off, Stereo
  assert(cfg.bypass == true);
  assert(cfg.clarity == ClarityPreset::Off);
  assert(cfg.channel_mode == ChannelMode::Stereo);

  std::vector<float> out(1024 * 2);
  assert(res.render(out.data(), 1024, 1.0, cfg));

  // Verify zero crosstalk on Right channel and near-exact fidelity on Left channel
  double max_l_err = 0.0, max_r_leak = 0.0;
  for (size_t i = 4; i < 1020; ++i) {
    max_l_err = std::max(max_l_err, static_cast<double>(std::abs(out[i * 2] - in[i * 2])));
    max_r_leak = std::max(max_r_leak, static_cast<double>(std::abs(out[i * 2 + 1])));
  }
  assert(max_l_err < 1e-5);
  assert(max_r_leak < 1e-6);

  // Test LeftOnly mode copies L to R
  cfg.bypass = false;
  cfg.channel_mode = ChannelMode::LeftOnly;
  std::vector<float> out_l(256 * 2);
  assert(res.render(out_l.data(), 256, 1.0, cfg));
  for (size_t i = 10; i < 250; ++i) {
    assert(std::abs(out_l[i * 2] - out_l[i * 2 + 1]) < 1e-5f);
    assert(std::abs(out_l[i * 2]) > 0.0f || std::abs(out_l[i * 2 + 1]) == 0.0f);
  }
}

void test_long_duration_clock_drift_and_mixed_rates() {
  std::printf("[TEST] Long-duration (600s) hardware clock drift (+140 ppm / -185 ppm) & 44.1->48kHz ASRC...\n");

  // Simulate 600 seconds (10 minutes!) of 48 kHz input audio mirrored to two drifting endpoints:
  // Endpoint A: 48 kHz + 140 ppm crystal error
  // Endpoint B: 44.1 kHz - 185 ppm crystal error
  constexpr uint32_t src_sr = 48000;
  constexpr uint32_t out_a_sr = 48000;
  constexpr uint32_t out_b_sr = 44100;

  AudioEngine engine;
  AudioFormat cap_fmt;
  cap_fmt.sample_rate = src_sr;
  cap_fmt.channels = 2;
  cap_fmt.bits_per_sample = 32;
  cap_fmt.format = SampleFormat::Float32;
  engine.update_primary_capture_info("primary", "Wired Primary", cap_fmt, 10.0);

  OutputEndpointConfig ep_a;
  ep_a.id = "spk_a";
  ep_a.name = "USB DAC (+140ppm)";
  ep_a.enabled = true;
  ep_a.dsp.bypass = true;
  engine.upsert_endpoint_config(ep_a);

  OutputEndpointConfig ep_b;
  ep_b.id = "spk_b";
  ep_b.name = "Bluetooth Speaker (-185ppm @ 44.1k)";
  ep_b.enabled = true;
  ep_b.is_bluetooth = true;
  ep_b.dsp.bypass = true;
  engine.upsert_endpoint_config(ep_b);

  AudioFormat fmt_a = cap_fmt;
  AudioFormat fmt_b = cap_fmt;
  fmt_b.sample_rate = out_b_sr;

  constexpr double sim_seconds = 600.0;
  constexpr double step_s = 0.010;  // 10 ms per tick -> 60,000 ticks
  constexpr int total_ticks = static_cast<int>(sim_seconds / step_s);

  double cap_phase_frames = 0.0;
  double a_clock_accum = 0.0;
  double b_clock_accum = 0.0;
  uint64_t total_cap_samples = 0;

  constexpr double a_drift = 1.0 + 140.0e-6;
  constexpr double b_drift = 1.0 - 185.0e-6;

  std::vector<float> cap_buf;
  std::vector<float> out_a_buf;
  std::vector<float> out_b_buf;

  float prev_a_l = 0.0f;
  float max_step_jump_a = 0.0f;
  uint64_t steady_underruns_a = 0;
  uint64_t steady_underruns_b = 0;

  for (int tick = 0; tick < total_ticks; ++tick) {
    uint64_t qpc_ns = static_cast<uint64_t>(tick + 1) * 10000000ULL;

    // Primary captures exact nominal 480 frames per 10 ms
    size_t cap_frames = 480;
    cap_buf.resize(cap_frames * 2);
    for (size_t i = 0; i < cap_frames; ++i) {
      double t = static_cast<double>(total_cap_samples + i) / static_cast<double>(src_sr);
      float s = static_cast<float>(0.5 * std::sin(2.0 * kPi * 440.0 * t));
      cap_buf[i * 2] = s;
      cap_buf[i * 2 + 1] = s;
    }
    total_cap_samples += cap_frames;
    cap_phase_frames += cap_frames;

    engine.push_primary_clock_sample(static_cast<uint64_t>(cap_phase_frames), src_sr, qpc_ns);
    engine.push_loopback_audio(reinterpret_cast<const uint8_t*>(cap_buf.data()),
                               cap_frames, cap_fmt, false, qpc_ns);

    // Endpoint A consumes at 48000 * (1 + 140 ppm)
    a_clock_accum += out_a_sr * step_s * a_drift;
    size_t pull_a = static_cast<size_t>(std::floor(a_clock_accum));
    a_clock_accum -= pull_a;
    out_a_buf.resize(pull_a * 2);
    bool silent_a = false;
    engine.update_endpoint_runtime("spk_a", EndpointState::Active, fmt_a, 10.0,
                                   static_cast<uint64_t>((tick + 1) * out_a_sr * step_s * a_drift),
                                   out_a_sr, qpc_ns, 5.0);
    engine.pull_endpoint_audio("spk_a", pull_a, step_s,
                               reinterpret_cast<uint8_t*>(out_a_buf.data()), fmt_a, &silent_a);

    // Endpoint B consumes at 44100 * (1 - 185 ppm)
    b_clock_accum += out_b_sr * step_s * b_drift;
    size_t pull_b = static_cast<size_t>(std::floor(b_clock_accum));
    b_clock_accum -= pull_b;
    out_b_buf.resize(pull_b * 2);
    bool silent_b = false;
    engine.update_endpoint_runtime("spk_b", EndpointState::Active, fmt_b, 20.0,
                                   static_cast<uint64_t>((tick + 1) * out_b_sr * step_s * b_drift),
                                   out_b_sr, qpc_ns, 8.0);
    engine.pull_endpoint_audio("spk_b", pull_b, step_s,
                               reinterpret_cast<uint8_t*>(out_b_buf.data()), fmt_b, &silent_b);

    // After first 2 seconds of lock-in, verify waveform continuity (no clicks!)
    if (tick == 200) {
      auto d0 = engine.get_diagnostics();
      steady_underruns_a = d0.endpoints[0].underruns;
      steady_underruns_b = d0.endpoints[1].underruns;
      prev_a_l = out_a_buf.back();
    } else if (tick > 200) {
      for (size_t i = 0; i < pull_a; ++i) {
        float cur = out_a_buf[i * 2];
        float diff = std::abs(cur - prev_a_l);
        max_step_jump_a = std::max(max_step_jump_a, diff);
        prev_a_l = cur;
      }
    }
  }

  auto diag = engine.get_diagnostics();
  assert(diag.endpoints.size() == 2);
  const auto& da = diag.endpoints[0];
  const auto& db = diag.endpoints[1];

  std::printf("  -> spk_a: drift=%.1f ppm (exp +140), buf=%.2f ms, ratio=%.6f, underruns=%llu, recoveries=%llu, max_jump=%.5f\n",
              da.drift_ppm, da.buffer_depth_ms, da.resampling_ratio,
              static_cast<unsigned long long>(da.underruns - steady_underruns_a),
              static_cast<unsigned long long>(da.recovery_events),
              max_step_jump_a);
  std::printf("  -> spk_b: drift=%.1f ppm (exp -185), buf=%.2f ms, ratio=%.6f, underruns=%llu, recoveries=%llu\n",
              db.drift_ppm, db.buffer_depth_ms, db.resampling_ratio,
              static_cast<unsigned long long>(db.underruns - steady_underruns_b),
              static_cast<unsigned long long>(db.recovery_events));
  std::fflush(stdout);

  assert(std::abs(da.drift_ppm - 140.0) < 5.0);
  assert(std::abs(db.drift_ppm - (-185.0)) < 5.0);
  // Zero total underruns (even at startup!) and zero packet drops over 10 minutes!
  assert(da.underruns == 0);
  assert(db.underruns == 0);
  assert(da.recovery_events == 0);
  assert(db.recovery_events == 0);
  // Analytical max step for 0.5*sin(2*pi*440/48000) is ~0.0288; any click would exceed 0.04!
  assert(max_step_jump_a < 0.04f);
  // After 10ms pull, wired resampler holds ~(20 - 5) = 15 ms, BT resampler holds ~(45 - 5) = 40 ms, plus hw_padding
  assert(std::abs((da.buffer_depth_ms - 5.0) - 15.0) < 0.8);
  assert(std::abs((db.buffer_depth_ms - 8.0) - 40.0) < 0.8);
}

void test_acoustic_calibration_cross_correlation() {
  std::printf("[TEST] Acoustic cross-correlation delay measurement (+67.5 ms + noise)...\n");
  constexpr uint32_t sr = 48000;
  std::vector<float> probe = AcousticCalibrator::generate_probe(sr, 0.35);

  double true_delay_ms = 67.5;
  size_t lag_samples = static_cast<size_t>(std::llround(true_delay_ms * sr / 1000.0));
  std::vector<float> recorded(lag_samples + probe.size() + 4800, 0.0f);

  std::mt19937 rng(12345);
  std::normal_distribution<float> noise(0.0f, 0.04f);
  for (size_t i = 0; i < recorded.size(); ++i) recorded[i] = noise(rng);
  for (size_t i = 0; i < probe.size(); ++i) recorded[lag_samples + i] += probe[i] * 0.7f;

  CalibrationResult res = AcousticCalibrator::measure_delay(probe, recorded, sr, 400.0, 0.35);
  std::printf("  -> measured=%.2f ms (true=%.2f ms), corr=%.3f\n",
              res.delay_ms, true_delay_ms, res.peak_correlation);
  assert(res.valid);
  assert(std::abs(res.delay_ms - true_delay_ms) < 0.15);
  assert(res.peak_correlation > 0.75);
}

void test_studio_transport_karaoke_and_pitch() {
  std::printf("[TEST] Studio Transport single-clock dual-stem, WAV recording, FFT & YIN pitch...\n");
  constexpr uint32_t sr = 48000;
  constexpr size_t frames = sr * 2;
  std::vector<float> orig(frames * 2);
  std::vector<float> inst(frames * 2);
  for (size_t i = 0; i < frames; ++i) {
    double t = static_cast<double>(i) / sr;
    orig[i * 2] = orig[i * 2 + 1] = static_cast<float>(0.4 * std::sin(2.0 * kPi * 440.0 * t));
    inst[i * 2] = inst[i * 2 + 1] = static_cast<float>(0.4 * std::sin(2.0 * kPi * 220.0 * t));
  }
  const std::string orig_wav = "/tmp/test_orig.wav";
  const std::string inst_wav = "/tmp/test_inst.wav";
  const std::string rec_wav = "/tmp/test_rec.wav";
  write_test_wav_pcm16(orig_wav, sr, orig);
  write_test_wav_pcm16(inst_wav, sr, inst);

  AudioEngine engine;
  engine.set_mode(EngineMode::StudioTransport);
  OutputEndpointConfig spk;
  spk.id = "main";
  spk.name = "Main";
  spk.enabled = true;
  spk.dsp.bypass = true;
  engine.upsert_endpoint_config(spk);

  AudioFormat fmt;
  fmt.sample_rate = sr;
  fmt.channels = 2;
  fmt.bits_per_sample = 32;
  fmt.format = SampleFormat::Float32;
  engine.update_endpoint_runtime("main", EndpointState::Active, fmt, 10.0, 0, sr, 1000000, 0.0);

  assert(engine.load_track("t1", "Test Song", orig_wav, inst_wav));
  engine.set_vocal_mix(VocalMixMode::CentreVocalReduced, 0.0f);
  engine.set_mic_enabled(true);
  engine.set_mic_params(MicFxMode::Clean, 1.0f, 0.0f, 0.0f);
  assert(engine.start_recording(rec_wav));

  // Feed 440 Hz (A4) vocal into mic processor + YIN detector
  std::vector<float> mic_mono(2048);
  for (size_t i = 0; i < mic_mono.size(); ++i) {
    double t = static_cast<double>(i) / sr;
    mic_mono[i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 440.0 * t));
  }
  engine.push_mic_audio(mic_mono.data(), mic_mono.size());

  engine.transport_play();
  for (int i = 0; i < 25; ++i) {
    engine.step_studio_transport(480, static_cast<uint64_t>(i + 1) * 10000000ULL);
    std::vector<float> pulled(480 * 2);
    bool silent = false;
    engine.pull_endpoint_audio("main", 480, 0.01,
                               reinterpret_cast<uint8_t*>(pulled.data()), fmt, &silent);
  }
  engine.stop_recording();

  auto diag = engine.get_diagnostics();
  std::printf("  -> transport_pos=%.1f ms, mic_pitch=%.2f Hz (%s), receiving=%d\n",
              diag.transport_pos_ms, diag.mic_pitch.frequency_hz,
              diag.mic_pitch.note_name.c_str(), diag.receiving_audio ? 1 : 0);

  assert(diag.transport_loaded);
  assert(diag.transport_pos_ms > 200.0 && diag.transport_pos_ms < 300.0);
  assert(diag.mic_pitch.voiced);
  assert(std::abs(diag.mic_pitch.frequency_hz - 440.0f) < 2.0f);
  assert(diag.mic_pitch.note_name == "A4");
  assert(diag.receiving_audio);

  // Verify recorded WAV is readable and non-empty
  std::vector<float> rec_decoded;
  assert(decode_audio_file(rec_wav, sr, rec_decoded));
  assert(rec_decoded.size() == 25 * 480 * 2);
}

void test_bluetooth_stall_recovery() {
  std::printf("[TEST] Bluetooth 250ms stall recovery with smooth crossfade...\n");
  ContinuousResampler res(65536);
  res.reset(48000.0);

  std::vector<float> buf(480 * 2, 0.25f);
  // Push 400 ms of audio (exceeds recovery threshold when target is 12ms)
  for (int i = 0; i < 40; ++i) res.push(buf.data(), 480);
  assert(res.buffered_frames() > 15000.0);
  res.seek_buffered_delay(576.0);  // recover smoothly back to 12 ms
  assert(res.recovery_count() == 1);
  assert(std::abs(res.buffered_frames() - 576.0) < 1.0);

  SpeakerDspConfig cfg;
  std::vector<float> out(480 * 2);
  assert(res.render(out.data(), 480, 1.0, cfg));
}

void test_bluetooth_hotplug_discovery_and_safeguards() {
  std::printf("[TEST] Bluetooth dynamic hotplug discovery, Hands-Free flagging & disconnect safeguard...\n");
  AudioEngine engine;

  OutputEndpointConfig wired;
  wired.id = "wired-main";
  wired.name = "Realtek Speakers";
  wired.is_primary = true;
  wired.enabled = true;
  wired.is_connected = true;
  engine.upsert_endpoint_config(wired);
  engine.set_primary_device(wired.id);

  AudioFormat fmt;
  fmt.sample_rate = 48000;
  fmt.channels = 2;
  fmt.format = SampleFormat::Float32;
  engine.update_endpoint_runtime("wired-main", EndpointState::Active, fmt, 10.0, 0, 48000, 1000000, 0.0);

  // Hotplug a new Bluetooth A2DP speaker + Hands-Free profile mid-stream
  OutputEndpointConfig bt_a2dp;
  bt_a2dp.id = "bt-jbl";
  bt_a2dp.name = "JBL Flip 6 Stereo";
  bt_a2dp.is_bluetooth = true;
  bt_a2dp.is_hands_free = false;
  bt_a2dp.is_connected = true;
  bt_a2dp.bluetooth_latency_ms = 140.0;
  bt_a2dp.enabled = true;
  engine.upsert_endpoint_config(bt_a2dp);

  OutputEndpointConfig bt_hf;
  bt_hf.id = "bt-jbl-hf";
  bt_hf.name = "JBL Flip 6 Hands-Free AG Audio";
  bt_hf.is_bluetooth = true;
  bt_hf.is_hands_free = true;
  bt_hf.is_connected = true;
  bt_hf.enabled = false;
  engine.upsert_endpoint_config(bt_hf);

  auto diag = engine.get_diagnostics();
  assert(diag.endpoints.size() == 3);
  assert(diag.endpoints[1].is_bluetooth == true);
  assert(diag.endpoints[1].is_hands_free == false);
  assert(diag.endpoints[1].is_connected == true);
  assert(diag.endpoints[2].is_bluetooth == true);
  assert(diag.endpoints[2].is_hands_free == true);

  // Simulate BT speaker turning off (disconnect) while preserving user config
  bt_a2dp.is_connected = false;
  engine.upsert_endpoint_config(bt_a2dp);
  engine.update_endpoint_runtime("bt-jbl", EndpointState::Disconnected, fmt, 0.0, 0, 48000, 2000000, 0.0, "Bluetooth device paired/offline");

  diag = engine.get_diagnostics();
  assert(diag.endpoints[1].state == EndpointState::Disconnected);
  assert(diag.endpoints[1].is_connected == false);
  // Pulling audio for a disconnected device must safely output silence without crashing
  std::vector<float> out(480 * 2, 1.0f);
  bool silent = false;
  engine.pull_endpoint_audio("bt-jbl", 480, 0.01, reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  assert(silent == true);
}

std::vector<float> make_sine_stereo(uint32_t sr, double seconds, double freq_hz) {
  size_t frames = static_cast<size_t>(sr * seconds);
  std::vector<float> out(frames * 2, 0.0f);
  for (size_t i = 0; i < frames; ++i) {
    float v = static_cast<float>(0.5 * std::sin(2.0 * kPi * freq_hz * (static_cast<double>(i) / sr)));
    out[i * 2] = out[i * 2 + 1] = v;
  }
  return out;
}

void test_multithread_realtime_mixed_rates_and_recording() {
  std::printf("[TEST] Multi-threaded concurrent 44.1/48/96 kHz render + transport + async WAV recording...\n");
  AudioEngine engine;
  engine.set_mode(EngineMode::StudioTransport);

  const char* track_wav = "/tmp/studio_mt_track.wav";
  const char* rec_wav = "/tmp/studio_mt_rec.wav";
  write_test_wav_pcm16(track_wav, 48000, make_sine_stereo(48000, 3.0, 440.0));
  assert(engine.load_track("mt1", "Stress Track", track_wav));
  engine.transport_play();
  assert(engine.start_recording(rec_wav));

  struct EpSpec { const char* id; uint32_t sr; };
  const EpSpec eps[3] = {{"ep44", 44100}, {"ep48", 48000}, {"ep96", 96000}};
  for (const auto& e : eps) {
    OutputEndpointConfig cfg;
    cfg.id = e.id;
    cfg.name = e.id;
    cfg.enabled = true;
    cfg.is_connected = true;
    engine.upsert_endpoint_config(cfg);
    AudioFormat f;
    f.sample_rate = e.sr;
    f.channels = 2;
    f.format = SampleFormat::Float32;
    engine.update_endpoint_runtime(e.id, EndpointState::Active, f, 10.0, 0, e.sr, 1000000, 5.0);
  }

  std::atomic<bool> stop_workers{false};
  std::vector<std::thread> workers;
  for (const auto& e : eps) {
    workers.emplace_back([&, e]() {
      AudioFormat f;
      f.sample_rate = e.sr;
      f.channels = 2;
      f.format = SampleFormat::Float32;
      size_t pull_frames = e.sr / 100;
      std::vector<float> out(pull_frames * 2, 0.0f);
      uint64_t tick = 1;
      while (!stop_workers.load()) {
        bool silent = false;
        engine.update_endpoint_runtime(e.id, EndpointState::Active, f, 10.0,
                                       tick * pull_frames, e.sr, tick * 10000000ULL, 5.0);
        engine.pull_endpoint_audio(e.id, pull_frames, 0.01,
                                   reinterpret_cast<uint8_t*>(out.data()), f, &silent);
        ++tick;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    });
  }

  for (int i = 0; i < 60; ++i) {
    engine.step_studio_transport(480, static_cast<uint64_t>(i + 1) * 10000000ULL);
    if ((i % 10) == 0) (void)engine.get_diagnostics();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  stop_workers.store(true);
  for (auto& w : workers) w.join();
  engine.stop_recording();

  auto diag = engine.get_diagnostics();
  assert(diag.endpoints.size() == 3);
  std::vector<float> rec_decoded;
  assert(decode_audio_file(rec_wav, 48000, rec_decoded));
  assert(rec_decoded.size() >= 480 * 2);
}

void test_real_mic_calibration_workflow() {
  std::printf("[TEST] Real mic Reference+Target acoustic calibration (apply + undo + silent failure + cancel)...\n");
  AudioEngine engine;
  OutputEndpointConfig ref_cfg;
  ref_cfg.id = "spk-ref";
  ref_cfg.name = "Wired Primary";
  ref_cfg.is_primary = true;
  ref_cfg.enabled = true;
  ref_cfg.is_connected = true;
  engine.upsert_endpoint_config(ref_cfg);

  OutputEndpointConfig bt_cfg;
  bt_cfg.id = "spk-bt";
  bt_cfg.name = "Bluetooth Speaker";
  bt_cfg.is_bluetooth = true;
  bt_cfg.enabled = true;
  bt_cfg.is_connected = true;
  engine.upsert_endpoint_config(bt_cfg);

  std::string err;
  assert(engine.start_calibration("spk-ref", "spk-bt", "mic-1", &err));
  assert(engine.is_calibrating());
  assert(engine.get_calibration_status().state == CalibrationState::PreparingMic);
  engine.confirm_calibration_mic_ready("mic-1", true);

  const uint32_t sr = 48000;
  std::vector<float> probe = AcousticCalibrator::generate_probe(sr, 0.35);
  std::mt19937 rng(777);
  std::normal_distribution<float> noise(0.0f, 0.015f);

  // Phase 1: Reference speaker plays isolated probe; spk-bt must receive zero!
  assert(engine.active_calibration_output_id() == "spk-ref");
  {
    std::vector<float> ref_out(480 * 2, 0.0f);
    std::vector<float> bt_out(480 * 2, 0.0f);
    AudioFormat fmt;
    fmt.sample_rate = sr;
    bool s1 = false, s2 = false;
    engine.pull_endpoint_audio("spk-ref", 480, 0.01, reinterpret_cast<uint8_t*>(ref_out.data()), fmt, &s1);
    engine.pull_endpoint_audio("spk-bt", 480, 0.01, reinterpret_cast<uint8_t*>(bt_out.data()), fmt, &s2);
    assert(!s1);
    assert(s2);
  }

  const size_t ref_lag = static_cast<size_t>(std::llround(0.025 * sr));  // 25.0 ms
  std::vector<float> mic_ref(static_cast<size_t>(sr * 1.25), 0.0f);
  for (float& s : mic_ref) s = noise(rng);
  for (size_t i = 0; i < probe.size(); ++i) mic_ref[ref_lag + i] += probe[i] * 0.8f;
  for (size_t off = 0; off < mic_ref.size(); off += 480) {
    size_t n = std::min<size_t>(480, mic_ref.size() - off);
    engine.push_mic_audio(mic_ref.data() + off, n);
  }

  // Wait for worker thread to advance from Processing/MeasuringReference to MeasuringTarget
  for (int i = 0; i < 100; ++i) {
    auto st = engine.get_calibration_status();
    if (st.phase == CalibrationPhase::MeasuringTarget) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(engine.get_calibration_status().phase == CalibrationPhase::MeasuringTarget);
  assert(engine.active_calibration_output_id() == "spk-bt");

  // Phase 2: Target speaker plays isolated probe; spk-ref must receive zero!
  {
    std::vector<float> ref_out(480 * 2, 0.0f);
    std::vector<float> bt_out(480 * 2, 0.0f);
    AudioFormat fmt;
    fmt.sample_rate = sr;
    bool s1 = false, s2 = false;
    engine.pull_endpoint_audio("spk-ref", 480, 0.01, reinterpret_cast<uint8_t*>(ref_out.data()), fmt, &s1);
    engine.pull_endpoint_audio("spk-bt", 480, 0.01, reinterpret_cast<uint8_t*>(bt_out.data()), fmt, &s2);
    assert(s1);
    assert(!s2);
  }

  const size_t tgt_lag = static_cast<size_t>(std::llround(0.109 * sr));  // 109.0 ms -> +84.0 ms relative!
  std::vector<float> mic_tgt(static_cast<size_t>(sr * 1.25), 0.0f);
  for (float& s : mic_tgt) s = noise(rng);
  for (size_t i = 0; i < probe.size(); ++i) mic_tgt[tgt_lag + i] += probe[i] * 0.8f;
  for (size_t off = 0; off < mic_tgt.size(); off += 480) {
    size_t n = std::min<size_t>(480, mic_tgt.size() - off);
    engine.push_mic_audio(mic_tgt.data() + off, n);
  }

  CalibrationStatus st;
  for (int i = 0; i < 100; ++i) {
    st = engine.get_calibration_status();
    if (st.state == CalibrationState::Measured || st.state == CalibrationState::Failed) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(!engine.is_calibrating());
  assert(st.state == CalibrationState::Measured);
  assert(st.valid);
  assert(std::abs(st.delay_ms - 84.0) < 2.0);
  assert(st.recommended_delay_endpoint_id == "spk-ref");
  assert(st.peak_correlation > 0.70);

  // Apply and undo measured offset
  assert(engine.apply_calibration(&err));
  double applied_ms = engine.get_calibration_status().recommended_delay_ms;
  assert(std::abs(applied_ms - 84.0) < 2.0);
  auto diag1 = engine.get_diagnostics();
  for (const auto& ep : diag1.endpoints) {
    if (ep.id == "spk-ref") {
      assert(std::abs(ep.latency.user_offset_ms - applied_ms) < 0.01);
    }
    if (ep.id == "spk-bt") {
      assert(ep.latency.measured_delay_valid);
      assert(std::abs(ep.latency.measured_relative_delay_ms - applied_ms) < 2.0);
    }
  }
  assert(engine.undo_calibration(&err));
  auto diag2 = engine.get_diagnostics();
  for (const auto& ep : diag2.endpoints) {
    if (ep.id == "spk-ref") assert(std::abs(ep.latency.user_offset_ms) < 0.01);
  }

  // Now emit probe from reference speaker while feeding only random noise to mic -> must fail honestly!
  assert(engine.start_calibration("spk-ref", "spk-bt", "mic-1", &err));
  engine.confirm_calibration_mic_ready("mic-1", true);
  {
    AudioFormat fail_fmt;
    fail_fmt.sample_rate = sr;
    fail_fmt.channels = 2;
    fail_fmt.format = SampleFormat::Float32;
    std::vector<float> tmp_out(480 * 2, 0.0f);
    for (int i = 0; i < 60; ++i) {
      bool s1 = false;
      engine.pull_endpoint_audio("spk-ref", 480, 0.01,
                                 reinterpret_cast<uint8_t*>(tmp_out.data()), fail_fmt, &s1);
    }
  }
  std::vector<float> silence_noise(static_cast<size_t>(sr * 1.25), 0.0f);
  for (float& s : silence_noise) s = noise(rng);
  for (size_t off = 0; off < silence_noise.size(); off += 480) {
    size_t n = std::min<size_t>(480, silence_noise.size() - off);
    engine.push_mic_audio(silence_noise.data() + off, n);
  }
  CalibrationStatus fail_st;
  for (int i = 0; i < 100; ++i) {
    fail_st = engine.get_calibration_status();
    if (fail_st.state == CalibrationState::Failed) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  assert(fail_st.state == CalibrationState::Failed);
  assert(!fail_st.valid);

  // Cancel test
  assert(engine.start_calibration("spk-ref", "spk-bt", "mic-1", &err));
  engine.cancel_calibration();
  assert(!engine.is_calibrating());
  assert(engine.get_calibration_status().state == CalibrationState::Cancelled);
}

void test_bluetooth_discovery_manager() {
  std::printf("[TEST] BluetoothDiscoveryManager ContainerId/OS reconciliation & link states...\n");
  BluetoothDiscoveryManager mgr;
  assert(mgr.process_aep_event_json(
      R"({"event":"added","aep_id":"aep-sony","name":"WH-1000XM5","container_id":"{11111111-2222-3333-4444-555555555555}","category":"Audio","is_connected":true,"is_paired":true,"is_present":true})"));
  assert(mgr.process_aep_event_json(
      R"({"event":"added","aep_id":"aep-paired","name":"JBL Flip 6","container_id":"{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}","category":"Audio","is_connected":false,"is_paired":true,"is_present":false})"));
  assert(mgr.process_aep_event_json(
      R"({"event":"added","aep_id":"aep-mouse","name":"MX Master 3","container_id":"{99999999-8888-7777-6666-555555555555}","category":"Mouse","is_connected":true,"is_paired":true,"is_present":true})"));

  std::vector<BluetoothEndpointHint> eps;
  // Win10 split A2DP + HFP sharing same ContainerId
  BluetoothEndpointHint ep_a2dp;
  ep_a2dp.id = "ep-1";
  ep_a2dp.name = "Headphones (WH-1000XM5 Stereo)";
  ep_a2dp.container_id = "11111111-2222-3333-4444-555555555555";
  ep_a2dp.enumerator_name = "BTHENUM";
  ep_a2dp.form_factor = 3;  // Headphones
  ep_a2dp.is_active = true;
  eps.push_back(ep_a2dp);

  BluetoothEndpointHint ep_hfp;
  ep_hfp.id = "ep-2";
  ep_hfp.name = "Headset (WH-1000XM5 Hands-Free AG Audio)";
  ep_hfp.container_id = "{11111111-2222-3333-4444-555555555555}";
  ep_hfp.enumerator_name = "BTHHFENUM";
  ep_hfp.form_factor = 4;  // Headset
  ep_hfp.is_active = true;
  eps.push_back(ep_hfp);

  // Wired USB studio monitor with a brand name in text MUST NOT be misclassified as Bluetooth!
  BluetoothEndpointHint ep_wired;
  ep_wired.id = "ep-3";
  ep_wired.name = "Sony Studio Monitor (USB DAC)";
  ep_wired.enumerator_name = "USB";
  ep_wired.hardware_ids = "USB\\VID_054C&PID_0001";
  ep_wired.form_factor = 1;  // Speakers
  ep_wired.is_active = true;
  eps.push_back(ep_wired);

  auto cls = mgr.reconcile_endpoints(eps);
  assert(cls["ep-1"].is_bluetooth && !cls["ep-1"].is_hands_free);
  assert(cls["ep-1"].profile_label == "Bluetooth Stereo (A2DP)");
  assert(cls["ep-2"].is_bluetooth && cls["ep-2"].is_hands_free);
  assert(cls["ep-2"].profile_label == "Bluetooth Hands-Free (HFP)");
  assert(!cls["ep-3"].is_bluetooth);

  auto snap = mgr.snapshot();
  assert(snap.peripherals.size() == 3);
  bool saw_paired_offline = false;
  bool saw_mouse_other = false;
  for (const auto& p : snap.peripherals) {
    if (p.aep_id == "aep-paired") {
      assert(p.link_state == BluetoothLinkState::PairedDisconnected);
      saw_paired_offline = true;
    }
    if (p.aep_id == "aep-mouse") {
      assert(p.kind == BluetoothDeviceKind::NonAudioPeripheral);
      saw_mouse_other = true;
    }
  }
  assert(saw_paired_offline && saw_mouse_other);
}

void test_independent_pitch_and_speed() {
  std::printf("[TEST] Independent pitch shifting (duration invariant) & speed scaling...\n");
  const uint32_t sr = 48000;
  const char* sine_wav = "/tmp/studio_pitch_440.wav";
  write_test_wav_pcm16(sine_wav, sr, make_sine_stereo(sr, 4.0, 440.0));

  auto run_measure = [&](int semitones, double speed, double& out_pos_ms, float& out_hz) {
    AudioEngine engine;
    engine.set_mode(EngineMode::StudioTransport);
    OutputEndpointConfig cfg;
    cfg.id = "main";
    cfg.enabled = true;
    cfg.is_connected = true;
    engine.upsert_endpoint_config(cfg);
    AudioFormat fmt;
    fmt.sample_rate = sr;
    fmt.channels = 2;
    fmt.format = SampleFormat::Float32;
    engine.update_endpoint_runtime("main", EndpointState::Active, fmt, 0.0, 0, sr, 1000000, 0.0);

    assert(engine.load_track("p1", "440Hz", sine_wav));
    engine.set_pitch_semitones(semitones);
    engine.set_playback_speed(speed);
    engine.transport_play();

    std::vector<float> mono_tail;
    std::vector<float> pulled(480 * 2);
    for (int i = 0; i < 100; ++i) {  // 1.0 second of output
      engine.step_studio_transport(480, static_cast<uint64_t>(i + 1) * 10000000ULL);
      bool silent = false;
      engine.pull_endpoint_audio("main", 480, 0.01,
                                 reinterpret_cast<uint8_t*>(pulled.data()), fmt, &silent);
      if (i >= 85) {
        for (size_t k = 0; k < 480; ++k) mono_tail.push_back(pulled[k * 2]);
      }
    }
    out_pos_ms = engine.get_diagnostics().transport_pos_ms;
    YinPitchDetector yin(sr, 2048);
    auto est = yin.detect(mono_tail.data() + mono_tail.size() - 2048, 2048);
    assert(est.voiced);
    out_hz = est.frequency_hz;
  };

  double pos0 = 0, pos_up5 = 0, pos_dn4 = 0, pos_fast = 0;
  float hz0 = 0, hz_up5 = 0, hz_dn4 = 0, hz_fast = 0;
  run_measure(0, 1.0, pos0, hz0);
  run_measure(5, 1.0, pos_up5, hz_up5);
  run_measure(-4, 1.0, pos_dn4, hz_dn4);
  run_measure(0, 1.25, pos_fast, hz_fast);

  std::printf("  -> pitch=0: pos=%.1f ms, f=%.1f Hz | +5st: pos=%.1f ms, f=%.1f Hz | -4st: pos=%.1f ms, f=%.1f Hz | 1.25x: pos=%.1f ms, f=%.1f Hz\n",
              pos0, hz0, pos_up5, hz_up5, pos_dn4, hz_dn4, pos_fast, hz_fast);

  // Duration invariance: changing pitch MUST NOT change playback position/duration!
  assert(std::abs(pos0 - 1000.0) < 1.0);
  assert(std::abs(pos_up5 - 1000.0) < 1.0);
  assert(std::abs(pos_dn4 - 1000.0) < 1.0);
  assert(std::abs(pos_fast - 1250.0) < 1.0);

  // Frequency verification: 440*2^(5/12)=587.33 Hz, 440*2^(-4/12)=349.23 Hz, 1.25x speed keeps ~440 Hz!
  assert(std::abs(hz0 - 440.0f) < 6.0f);
  assert(std::abs(hz_up5 - 587.33f) < 12.0f);
  assert(std::abs(hz_dn4 - 349.23f) < 12.0f);
  assert(std::abs(hz_fast - 440.0f) < 12.0f);
}

void test_calibration_timing_compensation_and_undo() {
  std::printf("[TEST] Acoustic calibration QPC anchoring, residual math, Apply/Undo & negative delay...\n");
  const uint32_t sr = 48000;
  AudioEngine engine;
  engine.set_mode(EngineMode::StudioTransport);

  OutputEndpointConfig ref_cfg;
  ref_cfg.id = "spk-ref";
  ref_cfg.name = "Wired Monitor";
  ref_cfg.enabled = true;
  ref_cfg.is_connected = true;
  ref_cfg.bluetooth_latency_ms = 0.0;
  ref_cfg.user_offset_ms = 12.0;  // Pre-existing user offset!
  ref_cfg.dsp.volume = 0.85f;
  ref_cfg.dsp.bypass = false;
  ref_cfg.dsp.clarity = ClarityPreset::BalancedVocal;

  OutputEndpointConfig tgt_cfg;
  tgt_cfg.id = "spk-tgt";
  tgt_cfg.name = "Bluetooth Speaker";
  tgt_cfg.enabled = true;
  tgt_cfg.is_connected = true;
  tgt_cfg.is_bluetooth = true;
  tgt_cfg.bluetooth_latency_ms = 60.0;  // Pipeline already compensates 60ms for spk-ref!
  tgt_cfg.user_offset_ms = 25.0;        // Pre-existing user offset!
  tgt_cfg.dsp.volume = 0.72f;
  tgt_cfg.dsp.muted = false;

  OutputEndpointConfig other_cfg;
  other_cfg.id = "spk-other";
  other_cfg.name = "Kitchen Speaker";
  other_cfg.enabled = true;
  other_cfg.is_connected = true;
  other_cfg.user_offset_ms = 40.0;
  other_cfg.dsp.volume = 0.55f;

  engine.upsert_endpoint_config(ref_cfg);
  engine.upsert_endpoint_config(tgt_cfg);
  engine.upsert_endpoint_config(other_cfg);

  AudioFormat fmt;
  fmt.sample_rate = sr;
  fmt.channels = 2;
  fmt.format = SampleFormat::Float32;
  engine.update_endpoint_runtime("spk-ref", EndpointState::Active, fmt, 10.0, 0, sr, 1000000, 10.0);
  engine.update_endpoint_runtime("spk-tgt", EndpointState::Active, fmt, 10.0, 0, sr, 1000000, 10.0);
  engine.update_endpoint_runtime("spk-other", EndpointState::Active, fmt, 10.0, 0, sr, 1000000, 10.0);

  // In StudioTransport with ref(ep=10, bt=0, user=12) and tgt(ep=10, bt=60, user=25):
  //   max_pipeline = 70ms
  //   sw_delay(ref) = 20 + (70 - 10) + 12 = 92ms
  //   sw_delay(tgt) = 20 + (70 - 70) + 25 = 45ms
  // Notice sw_delay(tgt) - sw_delay(ref) = -47ms.
  // Suppose physical hardware arrival of tgt is +75ms later than ref (i.e. 15ms more than bt=60ms!).
  // Residual alignment error = 75ms + (45 - 92)ms = +28ms (tgt arrives 28ms late in normal playback).
  auto run_capture_sim = [&](double phys_ref_ms, double phys_tgt_ms, bool inject_silent_and_stale) {
    std::string err;
    assert(engine.start_calibration("spk-ref", "spk-tgt", "mic-1", &err));
    engine.confirm_calibration_mic_ready("mic-1", true);
    assert(engine.get_calibration_status().phase == CalibrationPhase::MeasuringReference);

    auto feed_phase = [&](const std::string& active_id, const std::string& idle_id,
                          double phys_lag_ms, CalibrationPhase next_or_done) {
      const size_t chunk = 480;
      const uint64_t chunk_ns = 10000000ULL;
      std::vector<float> buf_active(chunk * 2, 0.0f);
      std::vector<float> buf_idle(chunk * 2, 0.0f);
      std::vector<float> emitted_probe;
      uint64_t emit_qpc = 1000000000ULL;

      // Feed a stale mic packet BEFORE emission starts (must be ignored!)
      if (inject_silent_and_stale) {
        std::vector<float> stale(chunk, 0.25f);
        engine.push_mic_audio(stale.data(), chunk, emit_qpc - 2 * chunk_ns);
      }

      // Pull probe chunks from active speaker (and confirm idle speaker stays silent)
      for (int i = 0; i < 60; ++i) {
        bool s1 = false, s2 = false;
        uint64_t q = emit_qpc + static_cast<uint64_t>(i) * chunk_ns;
        engine.pull_endpoint_audio(active_id, chunk, 0.01,
                                   reinterpret_cast<uint8_t*>(buf_active.data()), fmt, &s1, q);
        engine.pull_endpoint_audio(idle_id, chunk, 0.01,
                                   reinterpret_cast<uint8_t*>(buf_idle.data()), fmt, &s2, q);
        assert(s2);
        for (size_t k = 0; k < chunk; ++k) emitted_probe.push_back(buf_active[k * 2]);
      }

      // Simulate mic packets with QPC offset + SILENT packet preservation before probe arrival
      const size_t qpc_shift_frames = inject_silent_and_stale ? (chunk * 2) : 0;  // +20ms QPC offset
      uint64_t mic_first_qpc = emit_qpc + (qpc_shift_frames * 1000000000ULL) / sr;
      size_t total_phys_frames = static_cast<size_t>(std::llround(phys_lag_ms * sr / 1000.0));
      assert(total_phys_frames >= qpc_shift_frames);
      size_t sample_lag_frames = total_phys_frames - qpc_shift_frames;

      std::vector<float> mic_stream(sample_lag_frames + emitted_probe.size() + sr, 0.0f);
      for (size_t i = 0; i < emitted_probe.size(); ++i) {
        mic_stream[sample_lag_frames + i] = emitted_probe[i] * 0.7f;
      }

      // Also verify a stale packet right at emit_qpc - chunk_ns is skipped even after emit started!
      if (inject_silent_and_stale) {
        std::vector<float> pre(chunk, 0.5f);
        engine.push_mic_audio(pre.data(), chunk, emit_qpc - chunk_ns);
      }

      for (size_t off = 0, idx = 0; off < mic_stream.size(); off += chunk, ++idx) {
        size_t n = std::min(chunk, mic_stream.size() - off);
        uint64_t pq = mic_first_qpc + static_cast<uint64_t>(idx) * chunk_ns;
        engine.push_mic_audio(mic_stream.data() + off, n, pq);
        if (engine.get_calibration_status().state != CalibrationState::Capturing) break;
      }

      for (int w = 0; w < 200; ++w) {
        auto st = engine.get_calibration_status();
        if (st.state == CalibrationState::Failed || st.phase == next_or_done) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };

    feed_phase("spk-ref", "spk-tgt", phys_ref_ms, CalibrationPhase::MeasuringTarget);
    assert(engine.get_calibration_status().phase == CalibrationPhase::MeasuringTarget);
    feed_phase("spk-tgt", "spk-ref", phys_tgt_ms, CalibrationPhase::Completed);
    return engine.get_calibration_status();
  };

  // Case A: Positive residual delay (+28 ms)
  auto st_pos = run_capture_sim(25.0, 100.0, true);
  assert(st_pos.state == CalibrationState::Measured && st_pos.valid);
  assert(st_pos.recommended_delay_endpoint_id == "spk-ref");
  assert(std::abs(st_pos.delay_ms - 28.0) < 2.0);
  assert(std::abs(st_pos.recommended_delay_ms - 28.0) < 2.0);

  std::string err;
  assert(engine.apply_calibration(&err));
  auto after_apply = engine.get_endpoint_configs();
  for (const auto& c : after_apply) {
    if (c.id == "spk-ref") {
      assert(std::abs(c.user_offset_ms - (12.0 + st_pos.recommended_delay_ms)) < 0.01);
      assert(std::abs(c.dsp.volume - 0.85f) < 1e-5f);
      assert(!c.dsp.bypass && c.dsp.clarity == ClarityPreset::BalancedVocal);
    } else if (c.id == "spk-tgt") {
      // Pre-existing user_offset_ms on tgt and BT latency MUST remain untouched!
      assert(std::abs(c.user_offset_ms - 25.0) < 0.01);
      assert(std::abs(c.bluetooth_latency_ms - 60.0) < 0.01);
      assert(std::abs(c.dsp.volume - 0.72f) < 1e-5f);
    } else if (c.id == "spk-other") {
      assert(std::abs(c.user_offset_ms - 40.0) < 0.01);
      assert(std::abs(c.dsp.volume - 0.55f) < 1e-5f);
    }
  }

  // Modify unrelated DSP on spk-ref AFTER apply, then Undo -> DSP change must survive, timing reverts!
  {
    auto cfgs = engine.get_endpoint_configs();
    for (auto& c : cfgs) {
      if (c.id == "spk-ref") { c.dsp.volume = 0.91f; engine.upsert_endpoint_config(c); }
    }
  }
  assert(engine.undo_calibration(&err));
  for (const auto& c : engine.get_endpoint_configs()) {
    if (c.id == "spk-ref") {
      assert(std::abs(c.user_offset_ms - 12.0) < 0.01);
      assert(std::abs(c.dsp.volume - 0.91f) < 1e-5f);
    } else if (c.id == "spk-tgt") {
      assert(std::abs(c.user_offset_ms - 25.0) < 0.01);
      assert(c.measured_delay_valid);
    }
  }

  // Case B: Negative residual delay (-22 ms: target arrives 22ms EARLIER in normal playback!)
  // phys_ref = 70ms (+92 sw = 162ms), phys_tgt = 95ms (+45 sw = 140ms) -> rel = -22ms!
  auto st_neg = run_capture_sim(70.0, 95.0, false);
  assert(st_neg.state == CalibrationState::Measured && st_neg.valid);
  assert(st_neg.delay_ms < 0.0 && std::abs(st_neg.delay_ms - (-22.0)) < 2.0);
  assert(st_neg.recommended_delay_endpoint_id == "spk-tgt");
  assert(std::abs(st_neg.recommended_delay_ms - 22.0) < 2.0);
  assert(engine.apply_calibration(&err));
  for (const auto& c : engine.get_endpoint_configs()) {
    if (c.id == "spk-tgt") {
      assert(std::abs(c.user_offset_ms - (25.0 + st_neg.recommended_delay_ms)) < 0.01);
    } else if (c.id == "spk-ref") {
      assert(std::abs(c.user_offset_ms - 12.0) < 0.01);
    }
  }
  assert(engine.undo_calibration(&err));
}

void test_pause_zero_underruns_and_primary_exclusivity() {
  std::printf("[TEST] Engine pause zero-underruns & primary exclusivity...\n");
  AudioEngine engine;
  AudioFormat fmt;
  fmt.sample_rate = 48000;
  fmt.channels = 2;
  fmt.bits_per_sample = 32;
  fmt.format = SampleFormat::Float32;

  OutputEndpointConfig a;
  a.id = "ep-a"; a.name = "Speaker A"; a.is_primary = true; a.enabled = true; a.is_connected = true;
  OutputEndpointConfig b;
  b.id = "ep-b"; b.name = "Speaker B"; b.is_primary = false; b.enabled = true; b.is_connected = true;
  engine.upsert_endpoint_config(a);
  engine.upsert_endpoint_config(b);
  engine.update_primary_capture_info("ep-b", "Speaker B", fmt, 10.0);

  auto diag1 = engine.get_diagnostics();
  assert(diag1.endpoints.size() == 2);
  assert(!diag1.endpoints[0].is_primary && diag1.endpoints[1].is_primary);

  std::vector<float> cap(480 * 2, 0.25f);
  engine.push_loopback_audio(reinterpret_cast<const uint8_t*>(cap.data()), 480, fmt, false, 10000000ULL);
  engine.set_paused(true);

  std::vector<float> out(480 * 2, 1.0f);
  bool silent = false;
  for (int i = 0; i < 20; ++i) {
    assert(engine.pull_endpoint_audio("ep-a", 480, 0.01,
                                      reinterpret_cast<uint8_t*>(out.data()), fmt, &silent));
    assert(silent);
  }
  auto diag2 = engine.get_diagnostics();
  assert(diag2.endpoints[0].underruns == 0);
}

void test_loopback_master_volume_and_mute() {
  std::printf("[TEST] LoopbackMirror master volume trim & mute...\n");
  AudioEngine engine;
  engine.set_mode(EngineMode::LoopbackMirror);
  AudioFormat fmt;
  fmt.sample_rate = 48000;
  fmt.channels = 2;
  fmt.bits_per_sample = 32;
  fmt.format = SampleFormat::Float32;

  OutputEndpointConfig pri;
  pri.id = "pri"; pri.name = "Primary"; pri.is_primary = true; pri.enabled = true; pri.is_connected = true;
  OutputEndpointConfig mir;
  mir.id = "mir"; mir.name = "Mirror"; mir.is_primary = false; mir.enabled = true; mir.is_connected = true;
  mir.dsp.bypass = true; mir.dsp.soft_limiter = false;
  engine.upsert_endpoint_config(pri);
  engine.upsert_endpoint_config(mir);
  engine.update_primary_capture_info("pri", "Primary", fmt, 10.0);

  std::vector<float> cap(480 * 2, 0.5f);
  std::vector<float> out(480 * 2, 0.0f);
  bool silent = false;

  engine.set_master_volume(0.5f, false);
  for (int i = 0; i < 15; ++i) {
    engine.push_loopback_audio(reinterpret_cast<const uint8_t*>(cap.data()), 480, fmt, false, static_cast<uint64_t>(i + 1) * 10000000ULL);
    engine.pull_endpoint_audio("mir", 480, 0.01, reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  }
  assert(!silent);
  float peak_half = 0.0f;
  for (float s : out) peak_half = std::max(peak_half, std::abs(s));
  assert(peak_half > 0.20f && peak_half < 0.32f);  // 0.5 * 0.5 = 0.25

  engine.set_master_volume(0.5f, true);
  for (int i = 15; i < 30; ++i) {
    engine.push_loopback_audio(reinterpret_cast<const uint8_t*>(cap.data()), 480, fmt, false, static_cast<uint64_t>(i + 1) * 10000000ULL);
    engine.pull_endpoint_audio("mir", 480, 0.01, reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  }
  float peak_muted = 0.0f;
  for (float s : out) peak_muted = std::max(peak_muted, std::abs(s));
  assert(peak_muted < 0.01f);
}

void test_bluetooth_clock_jitter_rejection_and_headroom() {
  std::printf("[TEST] Bluetooth clock burst-jitter rejection & 45ms BT buffer headroom...\n");
  // 1. AudioClockTracker rejects -4609 ppm Bluetooth ACL packet-burst spike
  AudioClockTracker clk;
  clk.reset(44100.0);
  clk.push_sample(0, 44100, 1000000000ULL);
  // Short 0.35s sample should NOT update drift (< 1.0s window)
  clk.push_sample(15000, 44100, 1350000000ULL);
  assert(std::abs(clk.drift_ppm()) < 1.0);
  // 1.2s sample with simulated -4609 ppm BT stall must be rejected (> 1500 ppm bound)
  clk.push_sample(52675, 44100, 2200000000ULL);
  assert(std::abs(clk.drift_ppm()) <= 1500.0);
  assert(std::abs(clk.drift_ppm()) < 1.0);

  // Valid small crystal drift (+80 ppm over several 1s+ samples) is accepted accurately
  clk.reset(44100.0);
  clk.push_sample(0, 44100, 1000000000ULL);
  for (int i = 1; i <= 12; ++i) {
    double t_s = 0.25 * i;
    uint64_t frames = static_cast<uint64_t>(44100.0 * t_s * 1.00008);
    uint64_t qpc = 1000000000ULL + static_cast<uint64_t>(t_s * 1.0e9);
    clk.push_sample(frames, 44100, qpc);
  }
  assert(clk.is_locked());
  assert(std::abs(clk.drift_ppm()) > 1.0 && std::abs(clk.drift_ppm()) < 100.0);

  // 2. Bluetooth endpoint primes with ~45ms headroom and survives 30ms burst gap without underrun
  AudioEngine engine;
  engine.set_mode(EngineMode::LoopbackMirror);
  AudioFormat fmt;
  fmt.sample_rate = 44100;
  fmt.channels = 2;
  fmt.bits_per_sample = 32;
  fmt.format = SampleFormat::Float32;

  OutputEndpointConfig pri;
  pri.id = "bt-pri"; pri.name = "SK100"; pri.is_primary = true; pri.enabled = true;
  pri.is_connected = true; pri.is_bluetooth = true;
  OutputEndpointConfig mir;
  mir.id = "bt-mir"; mir.name = "EDIFIER R1280DBs"; mir.is_primary = false; mir.enabled = true;
  mir.is_connected = true; mir.is_bluetooth = true; mir.dsp.bypass = true;
  engine.upsert_endpoint_config(pri);
  engine.upsert_endpoint_config(mir);
  engine.update_primary_capture_info("bt-pri", "SK100", fmt, 10.0);

  std::vector<float> cap(441 * 2, 0.25f);
  std::vector<float> out(441 * 2, 0.0f);
  bool silent = false;
  // Push 10 chunks (100 ms) so ring stabilizes at ~45 ms target
  for (int i = 0; i < 10; ++i) {
    engine.push_loopback_audio(reinterpret_cast<const uint8_t*>(cap.data()), 441, fmt, false,
                               static_cast<uint64_t>(i + 1) * 10000000ULL);
    engine.pull_endpoint_audio("bt-mir", 441, 0.01, reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  }
  // Simulate a 30ms BT burst gap (3 render pulls before capture burst catches up)
  for (int i = 0; i < 3; ++i) {
    engine.pull_endpoint_audio("bt-mir", 441, 0.01, reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  }
  auto diag = engine.get_diagnostics();
  bool checked_mir = false;
  for (const auto& ep : diag.endpoints) {
    if (ep.id == "bt-mir") {
      checked_mir = true;
      assert(ep.underruns == 0);
      assert(ep.peak_left > 0.1f && ep.peak_right > 0.1f);
    }
  }
  assert(checked_mir);

  // Verify per-speaker meter decays smoothly toward 0 when muted
  mir.dsp.muted = true;
  engine.upsert_endpoint_config(mir);
  for (int i = 0; i < 18; ++i) {
    engine.pull_endpoint_audio("bt-mir", 441, 0.01 * (i + 1), reinterpret_cast<uint8_t*>(out.data()), fmt, &silent);
  }
  auto diag_muted = engine.get_diagnostics();
  for (const auto& ep : diag_muted.endpoints) {
    if (ep.id == "bt-mir") {
      assert(ep.peak_left < 0.01f && ep.peak_right < 0.01f);
    }
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  test_format_conversions();
  test_natural_bypass_and_channel_modes();
  test_long_duration_clock_drift_and_mixed_rates();
  test_acoustic_calibration_cross_correlation();
  test_studio_transport_karaoke_and_pitch();
  test_bluetooth_stall_recovery();
  test_bluetooth_hotplug_discovery_and_safeguards();
  test_multithread_realtime_mixed_rates_and_recording();
  test_real_mic_calibration_workflow();
  test_bluetooth_discovery_manager();
  test_independent_pitch_and_speed();
  test_calibration_timing_compensation_and_undo();
  test_pause_zero_underruns_and_primary_exclusivity();
  test_loopback_master_volume_and_mute();
  test_bluetooth_clock_jitter_rejection_and_headroom();
  std::printf("ALL AUDIO ENGINE TESTS PASSED!\n");
  return 0;
}
