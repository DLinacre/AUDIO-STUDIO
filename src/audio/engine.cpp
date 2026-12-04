#include "engine.h"

#define DR_WAV_IMPLEMENTATION
#include "../../third_party/dr_libs/dr_wav.h"
#define DR_MP3_IMPLEMENTATION
#include "../../third_party/dr_libs/dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "../../third_party/dr_libs/dr_flac.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace studio::audio {

namespace {

#ifdef _WIN32
std::wstring utf8_to_wide_ae(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n);
  return out;
}
#endif

constexpr double kPi = 3.14159265358979323846;

double now_ms_steady() {
  using namespace std::chrono;
  return duration_cast<duration<double, std::milli>>(steady_clock::now().time_since_epoch()).count();
}

int64_t now_i64_steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void resample_stereo_offline(const float* src,
                             size_t src_frames,
                             uint32_t src_sr,
                             uint32_t dst_sr,
                             std::vector<float>& dst) {
  if (src_frames == 0 || src_sr == 0 || dst_sr == 0) {
    dst.clear();
    return;
  }
  if (src_sr == dst_sr) {
    dst.assign(src, src + src_frames * 2);
    return;
  }
  double ratio = static_cast<double>(src_sr) / static_cast<double>(dst_sr);
  size_t dst_frames = static_cast<size_t>(std::ceil(static_cast<double>(src_frames) / ratio));
  dst.resize(dst_frames * 2);

  auto at = [&](int64_t idx, size_t ch) -> float {
    if (idx < 0) idx = 0;
    if (idx >= static_cast<int64_t>(src_frames)) idx = static_cast<int64_t>(src_frames) - 1;
    return src[static_cast<size_t>(idx) * 2 + ch];
  };

  for (size_t i = 0; i < dst_frames; ++i) {
    double pos = static_cast<double>(i) * ratio;
    int64_t i0 = static_cast<int64_t>(pos);
    float frac = static_cast<float>(pos - static_cast<double>(i0));
    for (size_t ch = 0; ch < 2; ++ch) {
      float ym1 = at(i0 - 1, ch);
      float y0  = at(i0, ch);
      float y1  = at(i0 + 1, ch);
      float y2  = at(i0 + 2, ch);
      float c0 = y0;
      float c1 = 0.5f * (y1 - ym1);
      float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
      float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
      dst[i * 2 + ch] = ((c3 * frac + c2) * frac + c1) * frac + c0;
    }
  }
}

bool ends_with_ci(const std::string& s, const char* suffix) {
  size_t sl = s.size();
  size_t fl = std::strlen(suffix);
  if (sl < fl) return false;
  for (size_t i = 0; i < fl; ++i) {
    char a = s[sl - fl + i];
    char b = suffix[i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

void to_stereo_interleaved(const float* in, size_t frames, uint32_t channels, std::vector<float>& out) {
  out.resize(frames * 2);
  if (channels == 1) {
    for (size_t i = 0; i < frames; ++i) {
      out[i * 2] = out[i * 2 + 1] = in[i];
    }
  } else {
    for (size_t i = 0; i < frames; ++i) {
      out[i * 2] = in[i * channels];
      out[i * 2 + 1] = in[i * channels + 1];
    }
  }
}

}  // namespace

const char* endpoint_state_name(EndpointState s) {
  switch (s) {
    case EndpointState::Standby: return "standby";
    case EndpointState::Initializing: return "initializing";
    case EndpointState::Active: return "active";
    case EndpointState::Recovering: return "recovering";
    case EndpointState::Disconnected: return "disconnected";
    case EndpointState::Error: return "error";
    default: return "unknown";
  }
}

const char* calibration_state_name(CalibrationState s) {
  switch (s) {
    case CalibrationState::Idle: return "idle";
    case CalibrationState::PreparingMic: return "preparing_mic";
    case CalibrationState::Capturing: return "capturing";
    case CalibrationState::Processing: return "processing";
    case CalibrationState::Measured: return "measured";
    case CalibrationState::Failed: return "failed";
    case CalibrationState::Cancelled: return "cancelled";
    default: return "idle";
  }
}

const char* calibration_phase_name(CalibrationPhase p) {
  switch (p) {
    case CalibrationPhase::Idle: return "idle";
    case CalibrationPhase::PreparingMic: return "preparing_mic";
    case CalibrationPhase::MeasuringReference: return "measuring_reference";
    case CalibrationPhase::MeasuringTarget: return "measuring_target";
    case CalibrationPhase::Processing: return "processing";
    case CalibrationPhase::Completed: return "completed";
    case CalibrationPhase::Failed: return "failed";
    case CalibrationPhase::Cancelled: return "cancelled";
    default: return "idle";
  }
}

bool decode_audio_file(const std::string& path,
                       uint32_t target_sr,
                       std::vector<float>& out_stereo,
                       std::string* err_out) {
  out_stereo.clear();
  if (path.empty() || target_sr == 0) {
    if (err_out) *err_out = "Invalid audio path or sample rate.";
    return false;
  }

  unsigned int channels = 0;
  unsigned int sr = 0;
  std::vector<float> raw_stereo;

  auto decode_wav = [&](const std::string& p) -> bool {
#ifdef _WIN32
    std::wstring wp = utf8_to_wide_ae(p);
    drwav_uint64 total_frames = 0;
    float* pcm = wp.empty() ? nullptr
                            : drwav_open_file_and_read_pcm_frames_f32_w(wp.c_str(), &channels, &sr, &total_frames, nullptr);
#else
    drwav_uint64 total_frames = 0;
    float* pcm = drwav_open_file_and_read_pcm_frames_f32(p.c_str(), &channels, &sr, &total_frames, nullptr);
#endif
    if (!pcm) return false;
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drwav_free(pcm, nullptr);
    return true;
  };

  auto decode_mp3 = [&](const std::string& p) -> bool {
#ifdef _WIN32
    std::wstring wp = utf8_to_wide_ae(p);
    drmp3 mp3{};
    if (wp.empty() || !drmp3_init_file_w(&mp3, wp.c_str(), nullptr)) return false;
    channels = mp3.channels;
    sr = mp3.sampleRate;
    std::vector<float> all;
    std::vector<float> chunk(4096 * std::max(1u, channels));
    drmp3_uint64 nread = 0;
    while ((nread = drmp3_read_pcm_frames_f32(&mp3, 4096, chunk.data())) > 0) {
      all.insert(all.end(), chunk.begin(), chunk.begin() + static_cast<size_t>(nread * channels));
    }
    drmp3_uninit(&mp3);
    if (all.empty()) return false;
    to_stereo_interleaved(all.data(), all.size() / std::max(1u, channels), channels, raw_stereo);
    return true;
#else
    drmp3_config cfg{};
    drmp3_uint64 total_frames = 0;
    float* pcm = drmp3_open_file_and_read_pcm_frames_f32(p.c_str(), &cfg, &total_frames, nullptr);
    if (!pcm) return false;
    channels = cfg.channels;
    sr = cfg.sampleRate;
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drmp3_free(pcm, nullptr);
    return true;
#endif
  };

  auto decode_flac = [&](const std::string& p) -> bool {
#ifdef _WIN32
    std::wstring wp = utf8_to_wide_ae(p);
    drflac* fl = wp.empty() ? nullptr : drflac_open_file_w(wp.c_str(), nullptr);
    if (!fl) return false;
    channels = fl->channels;
    sr = fl->sampleRate;
    std::vector<float> all;
    std::vector<float> chunk(4096 * std::max(1u, channels));
    drflac_uint64 nread = 0;
    while ((nread = drflac_read_pcm_frames_f32(fl, 4096, chunk.data())) > 0) {
      all.insert(all.end(), chunk.begin(), chunk.begin() + static_cast<size_t>(nread * channels));
    }
    drflac_close(fl);
    if (all.empty()) return false;
    to_stereo_interleaved(all.data(), all.size() / std::max(1u, channels), channels, raw_stereo);
    return true;
#else
    drflac_uint64 total_frames = 0;
    float* pcm = drflac_open_file_and_read_pcm_frames_f32(p.c_str(), &channels, &sr, &total_frames, nullptr);
    if (!pcm) return false;
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drflac_free(pcm, nullptr);
    return true;
#endif
  };

  if (ends_with_ci(path, ".wav")) {
    if (!decode_wav(path)) {
      if (err_out) *err_out = "Failed to decode WAV file: " + path;
      return false;
    }
  } else if (ends_with_ci(path, ".mp3")) {
    if (!decode_mp3(path)) {
      if (err_out) *err_out = "Failed to decode MP3 file: " + path;
      return false;
    }
  } else if (ends_with_ci(path, ".flac")) {
    if (!decode_flac(path)) {
      if (err_out) *err_out = "Failed to decode FLAC file: " + path;
      return false;
    }
  } else {
    if (!decode_wav(path) && !decode_mp3(path) && !decode_flac(path)) {
      if (err_out) *err_out = "Unsupported or unreadable audio format (supported: WAV, MP3, FLAC): " + path;
      return false;
    }
  }

  if (raw_stereo.empty() || sr == 0) {
    if (err_out) *err_out = "Decoded audio file contains zero frames.";
    return false;
  }

  resample_stereo_offline(raw_stereo.data(), raw_stereo.size() / 2, sr, target_sr, out_stereo);
  return !out_stereo.empty();
}

std::vector<float> generate_sync_test_chime(uint32_t sample_rate) {
  size_t total = static_cast<size_t>(sample_rate * 0.65);
  std::vector<float> out(total * 2, 0.0f);
  for (size_t i = 0; i < total; ++i) {
    double t = static_cast<double>(i) / static_cast<double>(sample_rate);
    float s_l = 0.0f, s_r = 0.0f;
    if (t < 0.16) {
      double env = std::sin(kPi * (t / 0.16));
      s_l = static_cast<float>(0.35 * env * std::sin(2.0 * kPi * 880.0 * t));
    } else if (t >= 0.22 && t < 0.38) {
      double lt = t - 0.22;
      double env = std::sin(kPi * (lt / 0.16));
      s_r = static_cast<float>(0.35 * env * std::sin(2.0 * kPi * 1108.73 * lt));
    } else if (t >= 0.44 && t < 0.62) {
      double lt = t - 0.44;
      double env = std::sin(kPi * (lt / 0.18));
      float mono = static_cast<float>(0.30 * env * std::sin(2.0 * kPi * 1318.51 * lt));
      s_l = s_r = mono;
    }
    out[i * 2] = s_l;
    out[i * 2 + 1] = s_r;
  }
  return out;
}

// ----------------------------------------------------------------- AudioEngine

AudioEngine::AudioEngine()
    : loopback_scratch_(kScratchFrames * 2, 0.0f),
      transport_mix_scratch_(kScratchFrames * 2, 0.0f),
      transport_out_scratch_(kScratchFrames * 2, 0.0f),
      mic_ring_buf_(kMicRingFrames * 2, 0.0f),
      mic_proc_scratch_(kScratchFrames * 2, 0.0f),
      mic_pitch_buf_(4096, 0.0f),
      rec_ring_buf_(kRecRingFrames * 2, 0.0f) {
  dist_slots_cache_.reserve(32);
  cal_record_buf_.reserve(kMaxCalSamples);
  cal_process_buf_.reserve(kMaxCalSamples);
  cal_probe_.reserve(48000);
  uint32_t sr = engine_sr_atomic_.load();
  primary_clock_.reset(sr);
  mic_proc_.init(sr);
  pitch_detector_.set_sample_rate(sr);
  last_pitch_.note_name = "--";
  cal_status_.message = "Ready to calibrate (select reference speaker, target speaker, and microphone).";
  cal_worker_thread_ = std::thread([this]() { cal_worker_loop(); });
}

AudioEngine::~AudioEngine() {
  cancel_calibration();
  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    cal_worker_stop_ = true;
    cal_cv_.notify_all();
  }
  if (cal_worker_thread_.joinable()) cal_worker_thread_.join();
  stop_recording();
}

void AudioEngine::set_mode(EngineMode mode) {
  mode_atomic_.store(static_cast<int>(mode));
  auto list = snapshot_slots();
  for (const auto& s : list) {
    std::lock_guard<std::mutex> lock(s->mu);
    s->primed = false;
  }
}

EngineMode AudioEngine::mode() const {
  return static_cast<EngineMode>(mode_atomic_.load());
}

void AudioEngine::set_paused(bool paused) {
  bool prev = paused_atomic_.exchange(paused);
  if (prev && !paused) {
    auto list = snapshot_slots();
    for (const auto& s : list) {
      std::lock_guard<std::mutex> lock(s->mu);
      s->primed = false;
    }
  }
}

bool AudioEngine::is_paused() const {
  return paused_atomic_.load();
}

uint32_t AudioEngine::engine_sample_rate() const {
  return engine_sr_atomic_.load();
}

void AudioEngine::set_follow_windows_default(bool follow) {
  follow_windows_default_atomic_.store(follow);
}

bool AudioEngine::follow_windows_default() const {
  return follow_windows_default_atomic_.load();
}

void AudioEngine::set_primary_device(const std::string& id) {
  std::lock_guard<std::mutex> lock(primary_mu_);
  selected_primary_id_ = id;
}

std::string AudioEngine::selected_primary_device() const {
  std::lock_guard<std::mutex> lock(primary_mu_);
  return selected_primary_id_;
}

std::shared_ptr<AudioEngine::EndpointSlot> AudioEngine::find_slot(const std::string& id) const {
  std::lock_guard<std::mutex> lock(slots_mu_);
  for (const auto& s : slots_) {
    if (s->cfg.id == id) return s;
  }
  return nullptr;
}

std::shared_ptr<AudioEngine::EndpointSlot> AudioEngine::find_or_create_slot(const std::string& id) {
  std::lock_guard<std::mutex> lock(slots_mu_);
  for (const auto& s : slots_) {
    if (s->cfg.id == id) return s;
  }
  auto slot = std::make_shared<EndpointSlot>();
  uint32_t sr = engine_sr_atomic_.load();
  slot->cfg.id = id;
  slot->clock.reset(sr);
  slot->controller.reset(960.0);
  slot->resampler.reset(sr);
  slots_.push_back(slot);
  return slot;
}

std::vector<std::shared_ptr<AudioEngine::EndpointSlot>> AudioEngine::snapshot_slots() const {
  std::lock_guard<std::mutex> lock(slots_mu_);
  return slots_;
}

void AudioEngine::upsert_endpoint_config(const OutputEndpointConfig& cfg) {
  auto slot = find_or_create_slot(cfg.id);
  std::lock_guard<std::mutex> lock(slot->mu);
  bool newly_enabled = (!slot->cfg.enabled && cfg.enabled);
  slot->cfg = cfg;
  if (newly_enabled) {
    slot->primed = false;
  }
}

std::vector<OutputEndpointConfig> AudioEngine::get_endpoint_configs() const {
  auto list = snapshot_slots();
  std::vector<OutputEndpointConfig> out;
  out.reserve(list.size());
  for (const auto& s : list) {
    std::lock_guard<std::mutex> lock(s->mu);
    out.push_back(s->cfg);
  }
  return out;
}

void AudioEngine::remove_endpoint(const std::string& id) {
  std::lock_guard<std::mutex> lock(slots_mu_);
  slots_.erase(std::remove_if(slots_.begin(), slots_.end(),
                              [&](const std::shared_ptr<EndpointSlot>& s) {
                                std::lock_guard<std::mutex> sl(s->mu);
                                return s->cfg.id == id;
                              }),
               slots_.end());
}

bool AudioEngine::load_track(const std::string& track_id,
                             const std::string& title,
                             const std::string& original_path,
                             const std::string& instrumental_path) {
  std::vector<float> orig;
  std::string err;
  uint32_t sr = engine_sr_atomic_.load();
  if (!decode_audio_file(original_path, sr, orig, &err)) {
    record_engine_error(err);
    return false;
  }

  std::vector<float> inst;
  bool has_inst = false;
  if (!instrumental_path.empty()) {
    std::string inst_err;
    if (decode_audio_file(instrumental_path, sr, inst, &inst_err) && !inst.empty()) {
      has_inst = true;
    } else {
      record_engine_error("Instrumental load failed (not substituting original): " + inst_err);
    }
  }

  auto t = std::make_unique<DecodedTrack>();
  t->track_id = track_id;
  t->title = title;
  t->sample_rate = sr;
  t->original_stereo = std::move(orig);
  t->instrumental_stereo = std::move(inst);
  t->has_instrumental = has_inst;

  std::lock_guard<std::mutex> lock(transport_mu_);
  track_ = std::move(t);
  transport_cursor_frames_ = 0.0;
  transport_playing_ = false;
  pitch_shifter_.reset();
  return true;
}

void AudioEngine::unload_track() {
  std::lock_guard<std::mutex> lock(transport_mu_);
  transport_playing_ = false;
  transport_cursor_frames_ = 0.0;
  track_.reset();
  pitch_shifter_.reset();
}

void AudioEngine::transport_play() {
  std::lock_guard<std::mutex> lock(transport_mu_);
  if (track_) transport_playing_ = true;
}

void AudioEngine::transport_pause() {
  std::lock_guard<std::mutex> lock(transport_mu_);
  transport_playing_ = false;
}

void AudioEngine::transport_seek_ms(double pos_ms) {
  std::lock_guard<std::mutex> lock(transport_mu_);
  if (!track_) return;
  double f = std::max(0.0, pos_ms * static_cast<double>(track_->sample_rate) / 1000.0);
  double max_f = static_cast<double>(track_->frame_count());
  transport_cursor_frames_ = std::min(f, max_f);
  pitch_shifter_.reset();
}

void AudioEngine::set_playback_speed(double speed) {
  std::lock_guard<std::mutex> lock(transport_mu_);
  playback_speed_ = std::clamp(speed, 0.5, 2.0);
}

void AudioEngine::set_pitch_semitones(int semitones) {
  std::lock_guard<std::mutex> lock(transport_mu_);
  pitch_semitones_ = std::clamp(semitones, -12, 12);
}

void AudioEngine::set_vocal_mix(VocalMixMode mode, float mix_level) {
  std::lock_guard<std::mutex> lock(transport_mu_);
  vocal_mode_ = mode;
  vocal_mix_level_ = std::clamp(mix_level, 0.0f, 1.0f);
}

void AudioEngine::set_master_volume(float vol, bool muted) {
  float clamped = std::clamp(vol, 0.0f, 1.5f);
  master_volume_atomic_.store(clamped);
  master_muted_atomic_.store(muted);
  std::lock_guard<std::mutex> lock(transport_mu_);
  master_volume_ = clamped;
  master_muted_ = muted;
}

void AudioEngine::trigger_sync_test_tone() {
  uint32_t sr = engine_sr_atomic_.load();
  auto chime = generate_sync_test_chime(sr);
  std::lock_guard<std::mutex> lock(transport_mu_);
  overlay_stereo_ = std::move(chime);
  overlay_cursor_ = 0;
}

void AudioEngine::trigger_calibration_probe() {
  uint32_t sr = engine_sr_atomic_.load();
  std::vector<float> probe = AcousticCalibrator::generate_probe(sr, 0.35);
  std::lock_guard<std::mutex> lock(transport_mu_);
  overlay_stereo_.resize(probe.size() * 2);
  for (size_t i = 0; i < probe.size(); ++i) {
    overlay_stereo_[i * 2] = probe[i];
    overlay_stereo_[i * 2 + 1] = probe[i];
  }
  overlay_cursor_ = 0;
}

void AudioEngine::restore_calibration_routing_locked() {
  // Restore pre-calibration endpoint enabled states without disturbing live audio beyond re-priming.
  auto prev = cal_prev_configs_;
  cal_isolated_endpoint_id_.clear();
  for (const auto& cfg : prev) {
    auto slot = find_slot(cfg.id);
    if (!slot) continue;
    std::lock_guard<std::mutex> sl(slot->mu);
    slot->cfg.enabled = cfg.enabled;
    slot->primed = false;
  }
}

bool AudioEngine::start_calibration(const std::string& reference_endpoint_id,
                                    const std::string& target_endpoint_id,
                                    const std::string& mic_device_id,
                                    std::string* err_out) {
  if (reference_endpoint_id.empty() || target_endpoint_id.empty()) {
    if (err_out) *err_out = "Both reference and target endpoint IDs are required.";
    return false;
  }
  if (reference_endpoint_id == target_endpoint_id) {
    if (err_out) *err_out = "Reference speaker and target speaker must be two distinct endpoints.";
    return false;
  }

  auto ref_slot = find_slot(reference_endpoint_id);
  auto tgt_slot = find_slot(target_endpoint_id);
  if (!ref_slot || !tgt_slot) {
    if (err_out) *err_out = "Selected reference or target endpoint was not found.";
    return false;
  }
  {
    std::lock_guard<std::mutex> rlock(ref_slot->mu);
    if (!ref_slot->cfg.is_connected || ref_slot->state == EndpointState::Disconnected ||
        ref_slot->state == EndpointState::Error) {
      if (err_out) *err_out = "Reference speaker is disconnected or in error state.";
      return false;
    }
  }
  {
    std::lock_guard<std::mutex> tlock(tgt_slot->mu);
    if (!tgt_slot->cfg.is_connected || tgt_slot->state == EndpointState::Disconnected ||
        tgt_slot->state == EndpointState::Error) {
      if (err_out) *err_out = "Target speaker is disconnected or in error state.";
      return false;
    }
  }

  uint32_t sr = engine_sr_atomic_.load();
  std::vector<float> probe = AcousticCalibrator::generate_probe(sr, 0.35);
  auto cur_configs = get_endpoint_configs();

  // Compute the normal-playback software scheduling delay (matching distribute_stereo_to_slots)
  // so calibration measures the RESIDUAL alignment relevant to normal playback rather than raw
  // delay that the pipeline already compensates for.
  EngineMode cur_mode = mode();
  std::string primary_id = selected_primary_device();
  double max_pipeline_ms = 0.0;
  double ref_pipe_ms = 0.0, tgt_pipe_ms = 0.0;
  double ref_user_off = 0.0, tgt_user_off = 0.0;
  {
    std::lock_guard<std::mutex> slock(slots_mu_);
    for (const auto& s : slots_) {
      std::lock_guard<std::mutex> sl(s->mu);
      double p = s->endpoint_latency_ms + s->cfg.bluetooth_latency_ms;
      if (s->cfg.enabled || s->cfg.id == reference_endpoint_id || s->cfg.id == target_endpoint_id) {
        if (p > max_pipeline_ms) max_pipeline_ms = p;
      }
      if (s->cfg.id == reference_endpoint_id) {
        ref_pipe_ms = p;
        ref_user_off = s->cfg.user_offset_ms;
      }
      if (s->cfg.id == target_endpoint_id) {
        tgt_pipe_ms = p;
        tgt_user_off = s->cfg.user_offset_ms;
      }
    }
  }
  auto compute_sw_delay = [&](const std::string& ep_id, double pipe_ms, double user_off) {
    if (cur_mode == EngineMode::StudioTransport) {
      double extra = std::max(0.0, max_pipeline_ms - pipe_ms) + user_off;
      return 20.0 + std::clamp(extra, 0.0, 1000.0);
    }
    if (ep_id == primary_id) return 0.0;
    return 20.0 + std::clamp(user_off, 0.0, 1000.0);
  };
  double ref_sw_ms = compute_sw_delay(reference_endpoint_id, ref_pipe_ms, ref_user_off);
  double tgt_sw_ms = compute_sw_delay(target_endpoint_id, tgt_pipe_ms, tgt_user_off);

  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    cal_prev_configs_ = cur_configs;
    cal_prev_mode_ = cur_mode;
    cal_prev_paused_ = is_paused();
    cal_sr_ = sr;
    cal_probe_ = std::move(probe);
    cal_probe_emit_cursor_ = 0;
    cal_probe_emit_started_ = false;
    cal_emit_qpc_ns_ = 0;
    cal_mic_qpc_set_ = false;
    cal_mic_first_qpc_ns_ = 0;
    cal_proc_emit_qpc_ns_ = 0;
    cal_proc_mic_qpc_ns_ = 0;
    cal_ref_sw_delay_ms_ = ref_sw_ms;
    cal_tgt_sw_delay_ms_ = tgt_sw_ms;
    cal_record_buf_.clear();
    cal_process_buf_.clear();
    cal_target_samples_ = std::min<size_t>(kMaxCalSamples, static_cast<size_t>(sr * 1.25));
    int64_t now_ms = now_i64_steady_ms();
    cal_started_ms_ = now_ms;
    cal_last_rx_ms_ = now_ms;
    cal_isolated_endpoint_id_.clear();

    cal_status_ = CalibrationStatus{};
    cal_status_.state = CalibrationState::PreparingMic;
    cal_status_.phase = CalibrationPhase::PreparingMic;
    cal_status_.reference_endpoint_id = reference_endpoint_id;
    cal_status_.target_endpoint_id = target_endpoint_id;
    cal_status_.mic_device_id = mic_device_id;
    cal_status_.mic_ready = false;
    cal_status_.valid = false;
    cal_status_.can_undo = !cal_undo_entries_.empty();
    cal_status_.message = "Opening microphone capture stream before emitting probe...";
    calibrating_atomic_.store(true);
    cal_cv_.notify_all();
  }
  return true;
}

void AudioEngine::confirm_calibration_mic_ready(const std::string& actual_mic_id,
                                                bool ok,
                                                const std::string& err_msg) {
  std::lock_guard<std::mutex> clock(cal_mu_);
  if (cal_status_.state != CalibrationState::PreparingMic) return;
  if (!ok) {
    cal_status_.state = CalibrationState::Failed;
    cal_status_.phase = CalibrationPhase::Failed;
    cal_status_.mic_ready = false;
    cal_status_.valid = false;
    cal_status_.message = err_msg.empty() ? "Selected microphone failed to open or start." : err_msg;
    restore_calibration_routing_locked();
    calibrating_atomic_.store(false);
    cal_cv_.notify_all();
    return;
  }

  if (!actual_mic_id.empty()) cal_status_.mic_device_id = actual_mic_id;
  cal_status_.mic_ready = true;
  cal_status_.state = CalibrationState::Capturing;
  cal_status_.phase = CalibrationPhase::MeasuringReference;
  cal_record_buf_.clear();
  cal_probe_emit_cursor_ = 0;
  cal_probe_emit_started_ = false;
  cal_emit_qpc_ns_ = 0;
  cal_mic_qpc_set_ = false;
  cal_mic_first_qpc_ns_ = 0;
  cal_isolated_endpoint_id_ = cal_status_.reference_endpoint_id;
  int64_t now_ms = now_i64_steady_ms();
  cal_started_ms_ = now_ms;
  cal_last_rx_ms_ = now_ms;
  cal_status_.message = "Step 1/2: Playing isolated probe on reference speaker and capturing mic...";
  cal_cv_.notify_all();
}

bool AudioEngine::apply_calibration(std::string* err_out) {
  CalibrationStatus st;
  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    if (cal_status_.state != CalibrationState::Measured || !cal_status_.valid ||
        cal_status_.recommended_delay_endpoint_id.empty()) {
      if (err_out) *err_out = "No valid calibration measurement is ready to apply.";
      return false;
    }
    st = cal_status_;
  }

  auto rec_slot = find_slot(st.recommended_delay_endpoint_id);
  auto ref_slot = find_slot(st.reference_endpoint_id);
  auto tgt_slot = find_slot(st.target_endpoint_id);
  if (!rec_slot || !ref_slot || !tgt_slot) {
    if (err_out) *err_out = "Measured endpoint no longer exists.";
    return false;
  }

  double delta_ms = std::max(0.0, st.recommended_delay_ms);
  CalUndoEntry ref_snap, tgt_snap;
  double rec_current_offset = 0.0;
  {
    std::lock_guard<std::mutex> rl(ref_slot->mu);
    ref_snap.id = ref_slot->cfg.id;
    ref_snap.user_offset_ms = ref_slot->cfg.user_offset_ms;
    ref_snap.measured_delay_valid = ref_slot->cfg.measured_delay_valid;
    ref_snap.measured_relative_delay_ms = ref_slot->cfg.measured_relative_delay_ms;
    ref_snap.measured_reference_id = ref_slot->cfg.measured_reference_id;
    if (ref_slot == rec_slot) rec_current_offset = ref_slot->cfg.user_offset_ms;
  }
  {
    std::lock_guard<std::mutex> tl(tgt_slot->mu);
    tgt_snap.id = tgt_slot->cfg.id;
    tgt_snap.user_offset_ms = tgt_slot->cfg.user_offset_ms;
    tgt_snap.measured_delay_valid = tgt_slot->cfg.measured_delay_valid;
    tgt_snap.measured_relative_delay_ms = tgt_slot->cfg.measured_relative_delay_ms;
    tgt_snap.measured_reference_id = tgt_slot->cfg.measured_reference_id;
    if (tgt_slot == rec_slot) rec_current_offset = tgt_slot->cfg.user_offset_ms;
  }

  double new_offset = rec_current_offset + delta_ms;
  if (new_offset > 1000.0) {
    if (err_out) {
      *err_out = "Cannot apply offset: combined alignment delay exceeds 1000 ms maximum buffer limit.";
    }
    return false;
  }

  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    cal_undo_entries_.clear();
    cal_undo_entries_.push_back(std::move(ref_snap));
    cal_undo_entries_.push_back(std::move(tgt_snap));
  }

  // Apply ONLY the residual delta to the earlier speaker while preserving pre-existing offsets,
  // Bluetooth latency values, DSP settings, volume, and all unrelated endpoints.
  if (ref_slot == rec_slot) {
    std::lock_guard<std::mutex> rl(ref_slot->mu);
    ref_slot->cfg.user_offset_ms = new_offset;
    ref_slot->primed = false;
  } else {
    std::lock_guard<std::mutex> tl(tgt_slot->mu);
    tgt_slot->cfg.user_offset_ms = new_offset;
    tgt_slot->primed = false;
  }
  {
    std::lock_guard<std::mutex> tl(tgt_slot->mu);
    tgt_slot->cfg.measured_delay_valid = true;
    tgt_slot->cfg.measured_relative_delay_ms = st.delay_ms;
    tgt_slot->cfg.measured_reference_id = st.reference_endpoint_id;
  }

  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    cal_status_.applied = true;
    cal_status_.can_undo = true;
    cal_status_.message = "Applied measured residual alignment offset (undo available).";
  }
  return true;
}

bool AudioEngine::undo_calibration(std::string* err_out) {
  std::vector<CalUndoEntry> restore;
  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    if (cal_undo_entries_.empty()) {
      if (err_out) *err_out = "Nothing to undo — no calibration offset has been applied.";
      return false;
    }
    restore = cal_undo_entries_;
    cal_undo_entries_.clear();
  }
  for (const auto& entry : restore) {
    auto slot = find_slot(entry.id);
    if (!slot) continue;
    std::lock_guard<std::mutex> sl(slot->mu);
    slot->cfg.user_offset_ms = entry.user_offset_ms;
    slot->cfg.measured_delay_valid = entry.measured_delay_valid;
    slot->cfg.measured_relative_delay_ms = entry.measured_relative_delay_ms;
    slot->cfg.measured_reference_id = entry.measured_reference_id;
    slot->primed = false;
  }
  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    cal_status_.applied = false;
    cal_status_.can_undo = false;
    cal_status_.message = "Restored previous endpoint timing offsets.";
  }
  return true;
}

void AudioEngine::cancel_calibration() {
  calibrating_atomic_.store(false);
  {
    std::lock_guard<std::mutex> clock(cal_mu_);
    if (cal_status_.state == CalibrationState::PreparingMic ||
        cal_status_.state == CalibrationState::Capturing ||
        cal_status_.state == CalibrationState::Processing) {
      restore_calibration_routing_locked();
      cal_status_.state = CalibrationState::Cancelled;
      cal_status_.phase = CalibrationPhase::Cancelled;
      cal_status_.valid = false;
      cal_status_.message = "Calibration cancelled and previous routing restored.";
    }
    cal_record_buf_.clear();
    cal_isolated_endpoint_id_.clear();
    cal_cv_.notify_all();
  }
}

CalibrationStatus AudioEngine::get_calibration_status() const {
  std::lock_guard<std::mutex> clock(cal_mu_);
  return cal_status_;
}

bool AudioEngine::is_calibrating() const {
  return calibrating_atomic_.load();
}

std::string AudioEngine::active_calibration_mic_id() const {
  std::lock_guard<std::mutex> clock(cal_mu_);
  return cal_status_.mic_device_id;
}

std::string AudioEngine::active_calibration_output_id() const {
  std::lock_guard<std::mutex> clock(cal_mu_);
  return cal_isolated_endpoint_id_;
}

bool AudioEngine::is_calibration_output_active_for(const std::string& id) const {
  if (!calibrating_atomic_.load()) return false;
  std::lock_guard<std::mutex> clock(cal_mu_);
  return id == cal_status_.reference_endpoint_id || id == cal_status_.target_endpoint_id;
}

void AudioEngine::cal_worker_loop() {
  while (true) {
    bool do_process = false;
    CalibrationPhase cur_phase = CalibrationPhase::Idle;
    std::vector<float> probe_copy;
    std::vector<float> rec_copy;
    uint32_t sr = 48000;
    uint64_t emit_qpc = 0;
    uint64_t mic_qpc = 0;
    double sw_delay_ms = 0.0;
    std::string ref_id, tgt_id;

    {
      std::unique_lock<std::mutex> clock(cal_mu_);
      cal_cv_.wait_for(clock, std::chrono::milliseconds(40), [&]() {
        return cal_worker_stop_ || cal_status_.state == CalibrationState::Processing;
      });
      if (cal_worker_stop_) break;

      if (cal_status_.state == CalibrationState::PreparingMic) {
        int64_t elapsed = now_i64_steady_ms() - cal_started_ms_;
        if (elapsed > 3000) {
          cal_status_.state = CalibrationState::Failed;
          cal_status_.phase = CalibrationPhase::Failed;
          cal_status_.valid = false;
          cal_status_.message = "Timed out waiting for microphone stream readiness.";
          restore_calibration_routing_locked();
          calibrating_atomic_.store(false);
        }
        continue;
      }

      if (cal_status_.state == CalibrationState::Capturing) {
        int64_t now_ms = now_i64_steady_ms();
        int64_t since_start = now_ms - cal_started_ms_;
        int64_t since_rx = now_ms - cal_last_rx_ms_;
        ref_id = cal_status_.reference_endpoint_id;
        tgt_id = cal_status_.target_endpoint_id;

        // Check endpoint disconnects during capture
        clock.unlock();
        bool endpoints_ok = true;
        for (const auto& cid : {ref_id, tgt_id}) {
          auto s = find_slot(cid);
          if (!s) { endpoints_ok = false; break; }
          std::lock_guard<std::mutex> sl(s->mu);
          if (!s->cfg.is_connected || s->state == EndpointState::Disconnected ||
              s->state == EndpointState::Error) {
            endpoints_ok = false;
            break;
          }
        }
        clock.lock();
        if (cal_status_.state != CalibrationState::Capturing) continue;

        if (!endpoints_ok) {
          cal_status_.state = CalibrationState::Failed;
          cal_status_.phase = CalibrationPhase::Failed;
          cal_status_.valid = false;
          cal_status_.message = "Output endpoint disconnected during calibration; restored previous routing.";
          restore_calibration_routing_locked();
          calibrating_atomic_.store(false);
          continue;
        }

        if ((cal_record_buf_.empty() && since_start > 1800) ||
            (!cal_record_buf_.empty() && since_rx > 1500) ||
            since_start > 8000) {
          cal_status_.state = CalibrationState::Failed;
          cal_status_.phase = CalibrationPhase::Failed;
          cal_status_.valid = false;
          cal_status_.message = !cal_probe_emit_started_
              ? "Isolated speaker output did not start emitting calibration probe."
              : (cal_record_buf_.empty()
                     ? "No microphone audio received. Check selected microphone and Windows permissions."
                     : "Microphone capture stalled before completing calibration window.");
          restore_calibration_routing_locked();
          calibrating_atomic_.store(false);
        }
        continue;
      }

      if (cal_status_.state == CalibrationState::Processing) {
        do_process = true;
        cur_phase = cal_status_.phase;
        probe_copy = cal_probe_;
        rec_copy.swap(cal_process_buf_);
        sr = cal_sr_;
        emit_qpc = cal_proc_emit_qpc_ns_;
        mic_qpc = cal_proc_mic_qpc_ns_;
        sw_delay_ms = (cur_phase == CalibrationPhase::MeasuringReference)
                          ? cal_ref_sw_delay_ms_
                          : cal_tgt_sw_delay_ms_;
        ref_id = cal_status_.reference_endpoint_id;
        tgt_id = cal_status_.target_endpoint_id;
      }
    }

    if (!do_process) continue;

    // Run O(N log N) FFT cross-correlation completely off real-time audio threads!
    CalibrationResult res = AcousticCalibrator::measure_delay(probe_copy, rec_copy, sr, 900.0, 0.35);

    double qpc_delta_ms = 0.0;
    if (emit_qpc > 0 && mic_qpc > 0) {
      qpc_delta_ms = static_cast<double>(static_cast<int64_t>(mic_qpc) -
                                         static_cast<int64_t>(emit_qpc)) / 1e6;
    }
    double phys_arrival_ms = res.delay_ms + qpc_delta_ms;
    bool phys_ok = res.valid && (phys_arrival_ms >= -5.0 && phys_arrival_ms <= 1000.0);

    if (!phys_ok) {
      std::lock_guard<std::mutex> clock(cal_mu_);
      if (cal_status_.state == CalibrationState::Processing) {
        cal_status_.state = CalibrationState::Failed;
        cal_status_.phase = CalibrationPhase::Failed;
        cal_status_.valid = false;
        cal_status_.peak_correlation = res.peak_correlation;
        std::string reason = res.valid
            ? ("Measured physical acoustic arrival (" + std::to_string(phys_arrival_ms) +
               " ms) is outside valid range [0..1000 ms].")
            : res.message;
        cal_status_.message = std::string(cur_phase == CalibrationPhase::MeasuringReference
                                              ? "Reference speaker probe not detected: "
                                              : "Target speaker probe not detected: ") +
                              reason;
        restore_calibration_routing_locked();
        calibrating_atomic_.store(false);
      }
      continue;
    }

    double clamped_phys_ms = std::max(0.0, phys_arrival_ms);
    double effective_arrival_ms = clamped_phys_ms + sw_delay_ms;

    if (cur_phase == CalibrationPhase::MeasuringReference) {
      {
        std::lock_guard<std::mutex> clock(cal_mu_);
        if (cal_status_.state != CalibrationState::Processing) continue;
        cal_status_.reference_arrival_ms = effective_arrival_ms;
        cal_status_.reference_correlation = res.peak_correlation;
        cal_status_.message = "Step 1/2 complete. Preparing target speaker measurement...";
        cal_isolated_endpoint_id_.clear();
      }
      // Brief room acoustic decay pause (interruptible)
      std::this_thread::sleep_for(std::chrono::milliseconds(120));

      std::lock_guard<std::mutex> clock(cal_mu_);
      if (cal_worker_stop_ || cal_status_.state == CalibrationState::Cancelled ||
          !calibrating_atomic_.load()) {
        continue;
      }
      cal_record_buf_.clear();
      cal_probe_emit_cursor_ = 0;
      cal_probe_emit_started_ = false;
      cal_emit_qpc_ns_ = 0;
      cal_mic_qpc_set_ = false;
      cal_mic_first_qpc_ns_ = 0;
      cal_status_.state = CalibrationState::Capturing;
      cal_status_.phase = CalibrationPhase::MeasuringTarget;
      cal_isolated_endpoint_id_ = tgt_id;
      int64_t now_ms = now_i64_steady_ms();
      cal_started_ms_ = now_ms;
      cal_last_rx_ms_ = now_ms;
      cal_status_.message = "Step 2/2: Playing isolated probe on target speaker and capturing mic...";
    } else if (cur_phase == CalibrationPhase::MeasuringTarget) {
      std::lock_guard<std::mutex> clock(cal_mu_);
      if (cal_status_.state != CalibrationState::Processing) continue;
      cal_status_.target_arrival_ms = effective_arrival_ms;
      cal_status_.target_correlation = res.peak_correlation;
      cal_status_.peak_correlation = std::min(cal_status_.reference_correlation,
                                              cal_status_.target_correlation);
      double rel_ms = cal_status_.target_arrival_ms - cal_status_.reference_arrival_ms;
      if (std::abs(rel_ms) > 1000.0) {
        cal_status_.state = CalibrationState::Failed;
        cal_status_.phase = CalibrationPhase::Failed;
        cal_status_.valid = false;
        cal_status_.message = "Measured residual delay exceeds maximum 1000 ms alignment buffer.";
        restore_calibration_routing_locked();
        calibrating_atomic_.store(false);
        continue;
      }
      cal_status_.delay_ms = rel_ms;
      if (rel_ms >= 0.0) {
        cal_status_.recommended_delay_endpoint_id = cal_status_.reference_endpoint_id;
        cal_status_.recommended_delay_ms = rel_ms;
      } else {
        cal_status_.recommended_delay_endpoint_id = cal_status_.target_endpoint_id;
        cal_status_.recommended_delay_ms = -rel_ms;
      }
      cal_status_.valid = true;
      cal_status_.applied = false;
      cal_status_.can_undo = !cal_undo_entries_.empty();
      cal_status_.state = CalibrationState::Measured;
      cal_status_.phase = CalibrationPhase::Completed;
      cal_status_.message = "Residual alignment delay measured. Click Apply Offset to update routing.";
      restore_calibration_routing_locked();
      calibrating_atomic_.store(false);

      // Record telemetry on target endpoint without altering user offsets yet
      if (auto tgt = find_slot(tgt_id)) {
        std::lock_guard<std::mutex> tl(tgt->mu);
        tgt->cfg.measured_delay_valid = true;
        tgt->cfg.measured_relative_delay_ms = rel_ms;
        tgt->cfg.measured_reference_id = ref_id;
      }
    }
  }
}

void AudioEngine::set_mic_enabled(bool enabled) {
  mic_enabled_atomic_.store(enabled);
  std::lock_guard<std::mutex> lock(mic_mu_);
  mic_enabled_ = enabled;
  if (!enabled) {
    mic_ring_write_ = 0;
    mic_ring_read_ = 0;
    mic_pitch_count_ = 0;
    last_pitch_ = PitchEstimate{};
    last_pitch_.note_name = "--";
  }
}

bool AudioEngine::is_mic_enabled() const {
  return mic_enabled_atomic_.load();
}

void AudioEngine::set_mic_params(MicFxMode mode, float gain, float reverb_mix, float gate_thresh) {
  std::lock_guard<std::mutex> lock(mic_mu_);
  mic_proc_.set_mode(mode);
  mic_proc_.set_gain(gain);
  mic_proc_.set_reverb_mix(reverb_mix);
  mic_proc_.set_noise_gate(gate_thresh);
}

void AudioEngine::rec_writer_loop() {
  std::vector<float> local_buf(4096 * 2, 0.0f);
  while (true) {
    size_t frames_to_write = 0;
    void* writer = nullptr;
    {
      std::unique_lock<std::mutex> lock(rec_mu_);
      rec_cv_.wait_for(lock, std::chrono::milliseconds(40), [&]() {
        return rec_thread_stop_ || rec_ring_read_ != rec_ring_write_;
      });
      if (rec_thread_stop_ && rec_ring_read_ == rec_ring_write_) {
        break;
      }
      writer = wav_writer_;
      size_t avail = (rec_ring_write_ >= rec_ring_read_)
                         ? (rec_ring_write_ - rec_ring_read_)
                         : (kRecRingFrames - rec_ring_read_ + rec_ring_write_);
      frames_to_write = std::min(avail, size_t(4096));
      for (size_t i = 0; i < frames_to_write; ++i) {
        size_t idx = ((rec_ring_read_ + i) % kRecRingFrames) * 2;
        local_buf[i * 2] = rec_ring_buf_[idx];
        local_buf[i * 2 + 1] = rec_ring_buf_[idx + 1];
      }
      rec_ring_read_ = (rec_ring_read_ + frames_to_write) % kRecRingFrames;
    }
    if (writer && frames_to_write > 0) {
      drwav_write_pcm_frames(static_cast<drwav*>(writer), frames_to_write, local_buf.data());
    }
  }
}

void AudioEngine::write_recording_ring(const float* stereo, size_t frames) {
  std::lock_guard<std::mutex> lock(rec_mu_);
  if (!recording_active_ || !wav_writer_ || !stereo || frames == 0) return;
  uint64_t dropped = 0;
  for (size_t i = 0; i < frames; ++i) {
    size_t next_w = (rec_ring_write_ + 1) % kRecRingFrames;
    if (next_w == rec_ring_read_) {
      rec_ring_read_ = (rec_ring_read_ + 1) % kRecRingFrames;  // drop oldest sample instead of blocking audio thread
      ++dropped;
    }
    rec_ring_buf_[rec_ring_write_ * 2] = stereo[i * 2];
    rec_ring_buf_[rec_ring_write_ * 2 + 1] = stereo[i * 2 + 1];
    rec_ring_write_ = next_w;
  }
  if (dropped > 0) {
    rec_dropped_frames_atomic_.fetch_add(dropped);
  }
  rec_cv_.notify_one();
}

bool AudioEngine::start_recording(const std::string& wav_path, std::string* err_out) {
  stop_recording();

  uint32_t sr = engine_sr_atomic_.load();
  drwav_data_format fmt{};
  fmt.container = drwav_container_riff;
  fmt.format = DR_WAVE_FORMAT_IEEE_FLOAT;
  fmt.channels = 2;
  fmt.sampleRate = sr;
  fmt.bitsPerSample = 32;

  auto* writer = new drwav();
  if (!drwav_init_file_write(writer, wav_path.c_str(), &fmt, nullptr)) {
    delete writer;
    if (err_out) *err_out = "Unable to open recording WAV file for writing: " + wav_path;
    return false;
  }

  std::lock_guard<std::mutex> lock(rec_mu_);
  wav_writer_ = writer;
  recording_active_ = true;
  recording_path_ = wav_path;
  rec_ring_read_ = 0;
  rec_ring_write_ = 0;
  rec_dropped_frames_atomic_.store(0);
  rec_thread_stop_ = false;
  rec_thread_ = std::thread([this]() { rec_writer_loop(); });
  return true;
}

void AudioEngine::stop_recording() {
  std::thread join_target;
  void* writer_to_close = nullptr;
  {
    std::lock_guard<std::mutex> lock(rec_mu_);
    recording_active_ = false;
    rec_thread_stop_ = true;
    rec_cv_.notify_all();
    join_target = std::move(rec_thread_);
  }
  if (join_target.joinable()) join_target.join();
  {
    std::lock_guard<std::mutex> lock(rec_mu_);
    writer_to_close = wav_writer_;
    wav_writer_ = nullptr;
  }
  if (writer_to_close) {
    drwav_uninit(static_cast<drwav*>(writer_to_close));
    delete static_cast<drwav*>(writer_to_close);
  }
}

void AudioEngine::update_primary_capture_info(const std::string& id,
                                              const std::string& name,
                                              const AudioFormat& fmt,
                                              double endpoint_latency_ms) {
  bool sr_changed = false;
  uint32_t new_sr = engine_sr_atomic_.load();
  {
    std::lock_guard<std::mutex> lock(primary_mu_);
    sr_changed = (fmt.sample_rate > 0 && fmt.sample_rate != new_sr);
    active_primary_id_ = id;
    active_primary_name_ = name;
    primary_format_ = fmt;
    primary_latency_ms_ = endpoint_latency_ms;
    if (sr_changed) {
      new_sr = fmt.sample_rate;
      engine_sr_atomic_.store(new_sr);
      primary_clock_.reset(new_sr);
    }
  }
  if (sr_changed) {
    {
      std::lock_guard<std::mutex> mlock(mic_mu_);
      mic_proc_.init(new_sr);
      pitch_detector_.set_sample_rate(new_sr);
    }
    auto list = snapshot_slots();
    for (const auto& s : list) {
      std::lock_guard<std::mutex> slock(s->mu);
      s->resampler.reset(s->format.sample_rate > 0 ? s->format.sample_rate : new_sr);
      s->primed = false;
    }
  }
}

void AudioEngine::push_primary_clock_sample(uint64_t device_pos, uint64_t clock_freq, uint64_t qpc_ns) {
  std::lock_guard<std::mutex> lock(primary_mu_);
  primary_clock_.push_sample(device_pos, clock_freq, qpc_ns);
}

void AudioEngine::distribute_stereo_to_slots(const float* stereo,
                                             size_t frames,
                                             uint32_t source_sr,
                                             bool is_silent,
                                             const std::string& primary_id) {
  {
    std::lock_guard<std::mutex> lock(slots_mu_);
    dist_slots_cache_.assign(slots_.begin(), slots_.end());  // reuses preallocated capacity!
  }
  EngineMode cur_mode = mode();

  // First pass (brief per-slot read): find slowest enabled pipeline latency in StudioTransport
  // and detect whether the capture primary itself is Bluetooth (requiring extra jitter headroom).
  double max_pipeline_ms = 0.0;
  bool primary_is_bt = false;
  for (const auto& s : dist_slots_cache_) {
    std::lock_guard<std::mutex> sl(s->mu);
    if (!primary_id.empty() && s->cfg.id == primary_id && s->cfg.is_bluetooth) {
      primary_is_bt = true;
    }
    if (cur_mode == EngineMode::StudioTransport && s->cfg.enabled) {
      double p = s->endpoint_latency_ms + s->cfg.bluetooth_latency_ms;
      if (p > max_pipeline_ms) max_pipeline_ms = p;
    }
  }

  // Second pass: push into each slot independently under its own mutex (0 heap allocations!)
  for (const auto& s : dist_slots_cache_) {
    std::lock_guard<std::mutex> sl(s->mu);
    if (!s->cfg.enabled) continue;
    if (cur_mode == EngineMode::LoopbackMirror && s->cfg.id == primary_id) continue;

    uint32_t out_sr = s->format.sample_rate > 0 ? s->format.sample_rate : source_sr;
    double base_target_ms = (s->cfg.is_bluetooth || primary_is_bt) ? 45.0 : 20.0;
    double extra_delay_ms = 0.0;
    if (cur_mode == EngineMode::StudioTransport) {
      double my_pipeline = s->endpoint_latency_ms + s->cfg.bluetooth_latency_ms;
      extra_delay_ms = std::max(0.0, max_pipeline_ms - my_pipeline) + s->cfg.user_offset_ms;
      extra_delay_ms = std::clamp(extra_delay_ms, 0.0, 1000.0);
    } else {
      extra_delay_ms = std::clamp(s->cfg.user_offset_ms, 0.0, 1000.0);
    }

    double target_in_frames = (base_target_ms + extra_delay_ms) * static_cast<double>(source_sr) / 1000.0;
    s->controller.set_target_delay_frames(target_in_frames);

    if (!s->primed) {
      s->resampler.reset(out_sr);
      s->controller.reset(target_in_frames);
      size_t pre_frames = static_cast<size_t>(std::llround(target_in_frames));
      if (pre_frames > 0) {
        s->resampler.push_silence(pre_frames);  // zero-alloc pre-roll!
      }
      s->primed = true;
    }

    if (is_silent) {
      s->resampler.push_silence(frames);
    } else {
      s->resampler.push(stereo, frames);
    }

    double max_allowed = target_in_frames + static_cast<double>(source_sr) * 0.25;
    if (s->resampler.buffered_frames() > max_allowed) {
      s->resampler.seek_buffered_delay(target_in_frames);
      ++s->recovery_events;
    }
  }
}

void AudioEngine::push_loopback_audio(const uint8_t* raw_data,
                                      size_t frames,
                                      const AudioFormat& fmt,
                                      bool is_silent,
                                      uint64_t /*qpc_ns*/) {
  if (frames == 0 || paused_atomic_.load()) return;

  total_capture_frames_atomic_.fetch_add(frames);

  // Use preallocated scratch buffer (clamp oversized driver glitch bursts cleanly)
  size_t use_frames = std::min(frames, kScratchFrames);
  float* buf = nullptr;
  {
    std::lock_guard<std::mutex> plock(primary_mu_);
    buf = loopback_scratch_.data();
    if (is_silent || !raw_data) {
      std::fill(buf, buf + use_frames * 2, 0.0f);
    } else {
      if (!convert_to_stereo_float(raw_data, use_frames, fmt, buf)) {
        std::fill(buf, buf + use_frames * 2, 0.0f);
        engine_errors_atomic_.fetch_add(1);
        last_engine_error_ = "Unsupported loopback audio format";
      }
    }

    // Mix in any one-shot sync test tone / calibration probe
    {
      std::lock_guard<std::mutex> tlock(transport_mu_);
      if (overlay_cursor_ < overlay_stereo_.size()) {
        size_t avail = (overlay_stereo_.size() - overlay_cursor_) / 2;
        size_t n = std::min(use_frames, avail);
        for (size_t i = 0; i < n; ++i) {
          buf[i * 2] += overlay_stereo_[overlay_cursor_ + i * 2];
          buf[i * 2 + 1] += overlay_stereo_[overlay_cursor_ + i * 2 + 1];
        }
        overlay_cursor_ += n * 2;
        is_silent = false;
      }
    }

    {
      std::lock_guard<std::mutex> flock(fft_mu_);
      fft_.push_stereo(buf, use_frames, is_silent);
      fft_.update(now_ms_steady());
    }

    if (mode() == EngineMode::LoopbackMirror) {
      float m_vol = master_muted_atomic_.load() ? 0.0f : master_volume_atomic_.load();
      bool m_silent = is_silent || (m_vol <= 1e-6f);
      if (m_silent) {
        std::fill(buf, buf + use_frames * 2, 0.0f);
      } else if (std::abs(m_vol - 1.0f) > 1e-4f) {
        for (size_t i = 0; i < use_frames * 2; ++i) {
          buf[i] *= m_vol;
        }
      }
      // Distribute under local buf pointer while holding primary_mu_ so loopback_scratch_ isn't overwritten
      distribute_stereo_to_slots(buf, use_frames, fmt.sample_rate, m_silent, active_primary_id_);
    }
  }
}

void AudioEngine::render_transport_mix_locked(float* out_stereo, size_t frames) {
  std::fill(out_stereo, out_stereo + frames * 2, 0.0f);

  if (track_ && transport_playing_ && !paused_atomic_.load()) {
    // Playback cursor speed depends ONLY on playback_speed_ (never pitch_semitones_!),
    // so song duration is completely independent of pitch adjustment.
    double step = playback_speed_;
    size_t total = track_->frame_count();

    float orig_w = 1.0f;
    float inst_w = 0.0f;
    if (track_->has_instrumental) {
      if (vocal_mode_ == VocalMixMode::Original) {
        orig_w = 1.0f; inst_w = 0.0f;
      } else if (vocal_mode_ == VocalMixMode::CentreVocalReduced) {
        orig_w = 0.0f; inst_w = 1.0f;
      } else if (vocal_mode_ == VocalMixMode::GuideVocals) {
        orig_w = 0.35f; inst_w = 0.65f;
      } else {
        orig_w = vocal_mix_level_;
        inst_w = 1.0f - vocal_mix_level_;
      }
    }

    const float gain = master_muted_ ? 0.0f : master_volume_;
    float* mix_buf = transport_mix_scratch_.data();
    size_t rendered = 0;
    for (size_t i = 0; i < frames; ++i) {
      if (transport_cursor_frames_ + 1.0 >= static_cast<double>(total)) {
        transport_playing_ = false;
        break;
      }
      size_t idx0 = static_cast<size_t>(transport_cursor_frames_);
      size_t idx1 = std::min(idx0 + 1, total - 1);
      float frac = static_cast<float>(transport_cursor_frames_ - static_cast<double>(idx0));

      float ol = track_->original_stereo[idx0 * 2] * (1.0f - frac) + track_->original_stereo[idx1 * 2] * frac;
      float or_ = track_->original_stereo[idx0 * 2 + 1] * (1.0f - frac) + track_->original_stereo[idx1 * 2 + 1] * frac;

      float l = ol * orig_w;
      float r = or_ * orig_w;
      if (track_->has_instrumental && inst_w > 0.0f && idx1 * 2 + 1 < track_->instrumental_stereo.size()) {
        float il = track_->instrumental_stereo[idx0 * 2] * (1.0f - frac) + track_->instrumental_stereo[idx1 * 2] * frac;
        float ir = track_->instrumental_stereo[idx0 * 2 + 1] * (1.0f - frac) + track_->instrumental_stereo[idx1 * 2 + 1] * frac;
        l += il * inst_w;
        r += ir * inst_w;
      }

      mix_buf[i * 2] = l * gain;
      mix_buf[i * 2 + 1] = r * gain;
      transport_cursor_frames_ += step;
      ++rendered;
    }
    if (rendered < frames) {
      std::fill(mix_buf + rendered * 2, mix_buf + frames * 2, 0.0f);
    }

    // Apply independent pitch shifting: compensate speed-induced pitch shift (1/playback_speed_)
    // AND apply requested semitone shift while keeping exact frame count 1:1.
    double target_pitch = std::pow(2.0, static_cast<double>(pitch_semitones_) / 12.0) / std::max(0.5, playback_speed_);
    pitch_shifter_.process(mix_buf, out_stereo, frames, target_pitch);
  }

  // Mix processed microphone audio from preallocated circular ring
  {
    std::lock_guard<std::mutex> mlock(mic_mu_);
    if (mic_enabled_ && mic_ring_read_ != mic_ring_write_) {
      size_t avail = (mic_ring_write_ >= mic_ring_read_)
                         ? (mic_ring_write_ - mic_ring_read_)
                         : (kMicRingFrames - mic_ring_read_ + mic_ring_write_);
      size_t n = std::min(frames, avail);
      for (size_t i = 0; i < n; ++i) {
        size_t idx = ((mic_ring_read_ + i) % kMicRingFrames) * 2;
        out_stereo[i * 2] += mic_ring_buf_[idx];
        out_stereo[i * 2 + 1] += mic_ring_buf_[idx + 1];
      }
      mic_ring_read_ = (mic_ring_read_ + n) % kMicRingFrames;
    }
  }

  // Mix test chime / calibration probe
  if (overlay_cursor_ < overlay_stereo_.size()) {
    size_t avail = (overlay_stereo_.size() - overlay_cursor_) / 2;
    size_t n = std::min(frames, avail);
    for (size_t i = 0; i < n; ++i) {
      out_stereo[i * 2] += overlay_stereo_[overlay_cursor_ + i * 2];
      out_stereo[i * 2 + 1] += overlay_stereo_[overlay_cursor_ + i * 2 + 1];
    }
    overlay_cursor_ += n * 2;
  }
}

void AudioEngine::step_studio_transport(size_t frames, uint64_t /*qpc_ns*/) {
  if (frames == 0 || mode() != EngineMode::StudioTransport) return;

  size_t use_frames = std::min(frames, kScratchFrames);
  bool silent = true;
  float* out_buf = nullptr;
  {
    std::lock_guard<std::mutex> tlock(transport_mu_);
    out_buf = transport_out_scratch_.data();
    render_transport_mix_locked(out_buf, use_frames);
    for (size_t i = 0; i < use_frames * 2; ++i) {
      if (std::abs(out_buf[i]) > 1e-6f) { silent = false; break; }
    }
    if (!silent) write_recording_ring(out_buf, use_frames);

    {
      std::lock_guard<std::mutex> flock(fft_mu_);
      fft_.push_stereo(out_buf, use_frames, silent);
      fft_.update(now_ms_steady());
    }

    static const std::string kNoPrimary;
    distribute_stereo_to_slots(out_buf, use_frames, engine_sr_atomic_.load(), silent, kNoPrimary);
  }
}

void AudioEngine::push_mic_audio(const float* mono_samples, size_t frames, uint64_t qpc_ns) {
  if (!mono_samples || frames == 0) return;

  // 1. Feed acoustic calibration buffer if calibrating (zero heap alloc, zero FFT on capture thread!)
  if (calibrating_atomic_.load()) {
    std::lock_guard<std::mutex> clock(cal_mu_);
    if (cal_status_.state == CalibrationState::Capturing) {
      cal_last_rx_ms_ = now_i64_steady_ms();
      bool accept_pkt = cal_probe_emit_started_;
      if (accept_pkt && cal_emit_qpc_ns_ > 0 && qpc_ns > 0) {
        uint64_t pkt_dur_ns = (static_cast<uint64_t>(frames) * 1000000000ULL) /
                              std::max<uint32_t>(1u, cal_sr_);
        // Reject stale mic packets that finished completely before sample 0 was emitted.
        if (qpc_ns + pkt_dur_ns <= cal_emit_qpc_ns_) accept_pkt = false;
      }
      if (accept_pkt) {
        if (!cal_mic_qpc_set_) {
          cal_mic_qpc_set_ = true;
          cal_mic_first_qpc_ns_ = qpc_ns;
        }
        size_t remain = (cal_target_samples_ > cal_record_buf_.size())
                            ? (cal_target_samples_ - cal_record_buf_.size())
                            : 0;
        size_t copy_n = std::min(frames, remain);
        if (copy_n > 0) {
          cal_record_buf_.insert(cal_record_buf_.end(), mono_samples, mono_samples + copy_n);
        }
        if (cal_record_buf_.size() >= cal_target_samples_) {
          cal_process_buf_.swap(cal_record_buf_);
          cal_record_buf_.clear();
          cal_proc_emit_qpc_ns_ = cal_emit_qpc_ns_;
          cal_proc_mic_qpc_ns_ = cal_mic_first_qpc_ns_;
          cal_status_.state = CalibrationState::Processing;
          cal_status_.message = (cal_status_.phase == CalibrationPhase::MeasuringReference)
                                    ? "Analyzing reference speaker probe..."
                                    : "Analyzing target speaker probe...";
          cal_cv_.notify_one();
        }
      }
    }
  }

  // 2. Live karaoke mic FX + pitch detection (zero heap allocation in steady state)
  std::lock_guard<std::mutex> lock(mic_mu_);
  if (!mic_enabled_) return;

  size_t use_frames = std::min(frames, kScratchFrames);
  mic_proc_.process(mono_samples, mic_proc_scratch_.data(), use_frames);

  // Keep mic ring latency <= 100ms
  size_t max_ring = std::min<size_t>(kMicRingFrames - 1, engine_sr_atomic_.load() / 10);
  for (size_t i = 0; i < use_frames; ++i) {
    size_t next_w = (mic_ring_write_ + 1) % kMicRingFrames;
    if (next_w == mic_ring_read_) {
      mic_ring_read_ = (mic_ring_read_ + 1) % kMicRingFrames;
    }
    mic_ring_buf_[mic_ring_write_ * 2] = mic_proc_scratch_[i * 2];
    mic_ring_buf_[mic_ring_write_ * 2 + 1] = mic_proc_scratch_[i * 2 + 1];
    mic_ring_write_ = next_w;
  }
  size_t cur_fill = (mic_ring_write_ >= mic_ring_read_)
                        ? (mic_ring_write_ - mic_ring_read_)
                        : (kMicRingFrames - mic_ring_read_ + mic_ring_write_);
  if (cur_fill > max_ring) {
    mic_ring_read_ = (mic_ring_read_ + (cur_fill - max_ring)) % kMicRingFrames;
  }

  // Rolling 2048-sample pitch detection window
  for (size_t i = 0; i < use_frames; ++i) {
    if (mic_pitch_count_ < mic_pitch_buf_.size()) {
      mic_pitch_buf_[mic_pitch_count_++] = mono_samples[i];
    } else {
      std::memmove(mic_pitch_buf_.data(), mic_pitch_buf_.data() + 1,
                   (mic_pitch_buf_.size() - 1) * sizeof(float));
      mic_pitch_buf_.back() = mono_samples[i];
    }
  }
  if (mic_pitch_count_ >= 2048) {
    last_pitch_ = pitch_detector_.detect(mic_pitch_buf_.data() + (mic_pitch_count_ - 2048), 2048);
  }
}

void AudioEngine::update_endpoint_runtime(const std::string& id,
                                          EndpointState state,
                                          const AudioFormat& fmt,
                                          double endpoint_latency_ms,
                                          uint64_t clock_pos,
                                          uint64_t clock_freq,
                                          uint64_t qpc_ns,
                                          double current_hw_padding_ms,
                                          const std::string& error_msg) {
  auto slot = find_or_create_slot(id);
  std::lock_guard<std::mutex> lock(slot->mu);
  slot->state = state;
  if (fmt.is_valid()) {
    if (slot->format_configured && slot->format.sample_rate != fmt.sample_rate) {
      slot->clock.reset(fmt.sample_rate);
      slot->resampler.reset(fmt.sample_rate);
      slot->primed = false;
    } else if (!slot->format_configured) {
      slot->clock.reset(fmt.sample_rate);
    }
    slot->format = fmt;
    slot->format_configured = true;
  }
  slot->endpoint_latency_ms = endpoint_latency_ms;
  slot->hw_padding_ms = current_hw_padding_ms;
  if (!error_msg.empty()) slot->last_error = error_msg;
  if (clock_freq > 0 && qpc_ns > 0) {
    slot->clock.push_sample(clock_pos, clock_freq, qpc_ns);
  }
}

void AudioEngine::record_endpoint_recovery(const std::string& id) {
  auto slot = find_or_create_slot(id);
  std::lock_guard<std::mutex> lock(slot->mu);
  ++slot->recovery_events;
  slot->primed = false;
}

bool AudioEngine::pull_endpoint_audio(const std::string& id,
                                      size_t frames,
                                      double dt_s,
                                      uint8_t* out_raw,
                                      const AudioFormat& out_fmt,
                                      bool* out_is_silent,
                                      uint64_t qpc_ns) {
  if (frames == 0 || !out_raw) return false;

  auto slot = find_slot(id);
  if (!slot) {
    std::memset(out_raw, 0, frames * out_fmt.block_align());
    if (out_is_silent) *out_is_silent = true;
    return true;
  }

  // While acoustic calibration is active, isolate probe output strictly to the single active
  // measurement endpoint (reference or target) and mute all other speakers so measurements stay clean.
  if (calibrating_atomic_.load()) {
    size_t use_frames = std::min(frames, EndpointSlot::kRenderScratchFrames);
    bool emitted = false;
    {
      std::lock_guard<std::mutex> clock(cal_mu_);
      if (cal_status_.state == CalibrationState::Capturing &&
          !cal_isolated_endpoint_id_.empty() &&
          id == cal_isolated_endpoint_id_ &&
          !cal_probe_.empty() &&
          cal_probe_emit_cursor_ < cal_probe_.size()) {
        if (!cal_probe_emit_started_) {
          cal_probe_emit_started_ = true;
          cal_emit_qpc_ns_ = qpc_ns;
          cal_started_ms_ = now_i64_steady_ms();
        }
        std::lock_guard<std::mutex> sl(slot->mu);
        float* tmp_stereo = slot->render_scratch.data();
        uint32_t out_sr = out_fmt.sample_rate > 0 ? out_fmt.sample_rate : cal_sr_;
        double step = static_cast<double>(cal_sr_) / static_cast<double>(std::max(1u, out_sr));
        double pos = static_cast<double>(cal_probe_emit_cursor_);
        for (size_t i = 0; i < use_frames; ++i) {
          size_t idx0 = static_cast<size_t>(pos);
          if (idx0 >= cal_probe_.size()) {
            tmp_stereo[i * 2] = 0.0f;
            tmp_stereo[i * 2 + 1] = 0.0f;
          } else {
            size_t idx1 = std::min(idx0 + 1, cal_probe_.size() - 1);
            float frac = static_cast<float>(pos - static_cast<double>(idx0));
            float s = cal_probe_[idx0] * (1.0f - frac) + cal_probe_[idx1] * frac;
            tmp_stereo[i * 2] = s;
            tmp_stereo[i * 2 + 1] = s;
            emitted = true;
          }
          pos += step;
        }
        cal_probe_emit_cursor_ = std::min(cal_probe_.size(), static_cast<size_t>(std::floor(pos)));
        convert_from_stereo_float(tmp_stereo, use_frames, out_fmt, out_raw);
        if (frames > use_frames) {
          std::memset(out_raw + use_frames * out_fmt.block_align(), 0,
                      (frames - use_frames) * out_fmt.block_align());
        }
        if (out_is_silent) *out_is_silent = !emitted;
        return true;
      }
    }
    std::memset(out_raw, 0, frames * out_fmt.block_align());
    if (out_is_silent) *out_is_silent = true;
    return true;
  }

  // Snapshot primary clock ratios briefly without blocking other endpoints
  EngineMode cur_mode = mode();
  uint32_t eng_sr = engine_sr_atomic_.load();
  uint32_t src_sr = eng_sr;
  double primary_norm_rate = 1.0;
  if (cur_mode == EngineMode::LoopbackMirror) {
    std::lock_guard<std::mutex> plock(primary_mu_);
    if (primary_format_.sample_rate > 0) src_sr = primary_format_.sample_rate;
    if (primary_clock_.is_locked()) {
      primary_norm_rate = primary_clock_.measured_rate() / primary_clock_.nominal_rate();
    }
  }

  std::lock_guard<std::mutex> sl(slot->mu);
  if (paused_atomic_.load() || !slot->primed || !slot->cfg.is_connected) {
    slot->peak_l_atomic.store(0.0f);
    slot->peak_r_atomic.store(0.0f);
    std::memset(out_raw, 0, frames * out_fmt.block_align());
    if (out_is_silent) *out_is_silent = true;
    return true;
  }

  size_t use_frames = std::min(frames, EndpointSlot::kRenderScratchFrames);
  uint32_t dst_sr = out_fmt.sample_rate > 0 ? out_fmt.sample_rate : src_sr;
  double nominal_ratio = static_cast<double>(src_sr) / static_cast<double>(dst_sr);
  double sec_norm_rate = slot->clock.is_locked()
                             ? (slot->clock.measured_rate() / slot->clock.nominal_rate())
                             : 1.0;
  double skew_ratio = primary_norm_rate / sec_norm_rate;

  double midpoint_buffered = slot->resampler.buffered_frames() -
                             0.5 * static_cast<double>(use_frames) * nominal_ratio * skew_ratio;
  double ratio = slot->controller.update(dt_s, nominal_ratio, skew_ratio, midpoint_buffered);

  // Zero-allocation render into preallocated slot->render_scratch!
  float* tmp_stereo = slot->render_scratch.data();
  bool ok = slot->resampler.render(tmp_stereo, use_frames, ratio, slot->cfg.dsp);

  bool silent = slot->cfg.dsp.muted || paused_atomic_.load();
  float peak_l = 0.0f;
  float peak_r = 0.0f;
  if (!silent) {
    for (size_t i = 0; i < use_frames; ++i) {
      float al = std::abs(tmp_stereo[i * 2]);
      float ar = std::abs(tmp_stereo[i * 2 + 1]);
      if (al > peak_l) peak_l = al;
      if (ar > peak_r) peak_r = ar;
    }
    silent = (peak_l <= 1e-7f && peak_r <= 1e-7f);
  }
  const float prev_l = slot->peak_l_atomic.load();
  const float prev_r = slot->peak_r_atomic.load();
  slot->peak_l_atomic.store(std::min(1.0f, std::max(peak_l, prev_l * 0.65f)));
  slot->peak_r_atomic.store(std::min(1.0f, std::max(peak_r, prev_r * 0.65f)));
  if (out_is_silent) *out_is_silent = silent;

  convert_from_stereo_float(tmp_stereo, use_frames, out_fmt, out_raw);
  if (frames > use_frames) {
    std::memset(out_raw + use_frames * out_fmt.block_align(), 0,
                (frames - use_frames) * out_fmt.block_align());
  }
  return ok;
}

void AudioEngine::set_cpu_usage(double pct) {
  cpu_usage_atomic_.store(std::clamp(pct, 0.0, 100.0));
}

void AudioEngine::record_engine_error(const std::string& err) {
  engine_errors_atomic_.fetch_add(1);
  std::lock_guard<std::mutex> lock(primary_mu_);
  last_engine_error_ = err;
}

EngineDiagnostics AudioEngine::get_diagnostics() const {
  EngineDiagnostics d;
  d.mode = mode();
  d.paused = paused_atomic_.load();
  d.sample_rate = engine_sr_atomic_.load();
  d.cpu_usage_pct = cpu_usage_atomic_.load();
  d.total_capture_frames = total_capture_frames_atomic_.load();
  d.engine_errors = engine_errors_atomic_.load();

  {
    std::lock_guard<std::mutex> plock(primary_mu_);
    d.primary_device_id = active_primary_id_;
    d.primary_device_name = active_primary_name_;
    d.primary_format = primary_format_;
    d.primary_drift_ppm = primary_clock_.drift_ppm();
    d.primary_latency_ms = primary_latency_ms_;
    d.last_engine_error = last_engine_error_;
  }

  {
    std::lock_guard<std::mutex> tlock(transport_mu_);
    d.transport_loaded = (track_ != nullptr);
    d.transport_playing = transport_playing_;
    d.transport_pos_ms = track_
                             ? (transport_cursor_frames_ * 1000.0 / static_cast<double>(track_->sample_rate))
                             : 0.0;
    d.transport_duration_ms = track_ ? track_->duration_ms() : 0.0;
    d.playback_speed = playback_speed_;
    d.pitch_semitones = pitch_semitones_;
    d.vocal_mode = vocal_mode_;
    d.vocal_mix_level = vocal_mix_level_;
    d.master_volume = master_volume_;
    d.master_muted = master_muted_;
  }

  {
    std::lock_guard<std::mutex> mlock(mic_mu_);
    d.mic_enabled = mic_enabled_;
    d.mic_pitch = last_pitch_;
  }

  {
    std::lock_guard<std::mutex> rlock(rec_mu_);
    d.recording_active = recording_active_;
    d.recording_dropped_frames = rec_dropped_frames_atomic_.load();
    d.recording_path = recording_path_;
  }

  {
    std::lock_guard<std::mutex> flock(fft_mu_);
    d.peak_left = fft_.peak_l;
    d.peak_right = fft_.peak_r;
    d.receiving_audio = fft_.is_receiving_audio;
    d.sub_bass = fft_.sub_bass;
    d.low_mid = fft_.low_mid;
    d.vocal_mid = fft_.vocal_mid;
    d.high_treble = fft_.high_treble;
    d.beat_pulse = fft_.beat_pulse;
    d.estimated_bpm = fft_.estimated_bpm;
    d.spectrum.assign(fft_.spectrum, fft_.spectrum + FftAnalyzer::kSpectrumBins);
  }

  auto list = snapshot_slots();
  d.endpoints.reserve(list.size());
  for (const auto& s : list) {
    std::lock_guard<std::mutex> sl(s->mu);
    OutputEndpointDiagnostics ed;
    ed.id = s->cfg.id;
    ed.name = s->cfg.name;
    ed.is_primary = !d.primary_device_id.empty()
                        ? (s->cfg.id == d.primary_device_id)
                        : s->cfg.is_primary;
    ed.is_bluetooth = s->cfg.is_bluetooth;
    ed.is_hands_free = s->cfg.is_hands_free;
    ed.is_connected = s->cfg.is_connected;
    ed.enabled = s->cfg.enabled;
    ed.state = s->state;
    ed.format = s->format;
    ed.clock_frequency_hz = s->clock.clock_frequency();
    ed.drift_ppm = s->clock.drift_ppm();
    ed.buffer_depth_ms = s->format.sample_rate > 0
                             ? (s->resampler.buffered_frames() * 1000.0 / static_cast<double>(d.sample_rate)) + s->hw_padding_ms
                             : 0.0;
    ed.underruns = s->resampler.underrun_count();
    ed.overruns = s->resampler.recovery_count();
    ed.dropped_frames = s->dropped_frames;
    ed.recovery_events = s->recovery_events;
    ed.resampling_ratio = s->resampler.smoothed_ratio();
    ed.peak_left = s->peak_l_atomic.load();
    ed.peak_right = s->peak_r_atomic.load();
    ed.latency.clock_drift_ppm = s->clock.drift_ppm();
    ed.latency.endpoint_latency_ms = s->endpoint_latency_ms;
    ed.latency.hardware_latency_ms = (s->format.sample_rate > 0 && s->state == EndpointState::Active)
                                         ? s->hw_padding_ms
                                         : -1.0;
    ed.latency.bluetooth_latency_ms = s->cfg.bluetooth_latency_ms;
    ed.latency.bt_latency_source = s->cfg.bt_latency_source;
    ed.latency.user_offset_ms = s->cfg.user_offset_ms;
    ed.latency.measured_delay_valid = s->cfg.measured_delay_valid;
    ed.latency.measured_relative_delay_ms = s->cfg.measured_relative_delay_ms;
    ed.latency.measured_reference_id = s->cfg.measured_reference_id;
    ed.dsp = s->cfg.dsp;
    ed.bt_profile_label = s->cfg.bt_profile_label;
    ed.container_id = s->cfg.container_id;
    ed.aep_id = s->cfg.aep_id;
    ed.last_error = s->last_error;
    d.endpoints.push_back(std::move(ed));
  }

  return d;
}

}  // namespace studio::audio
