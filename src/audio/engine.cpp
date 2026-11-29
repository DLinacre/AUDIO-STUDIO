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

namespace studio::audio {

namespace {

constexpr double kPi = 3.14159265358979323846;

double now_ms_steady() {
  using namespace std::chrono;
  return duration_cast<duration<double, std::milli>>(steady_clock::now().time_since_epoch()).count();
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
    case EndpointState::Standby: return "Standby";
    case EndpointState::Initializing: return "Initializing";
    case EndpointState::Active: return "Active";
    case EndpointState::Recovering: return "Recovering";
    case EndpointState::Disconnected: return "Disconnected";
    case EndpointState::Error: return "Error";
    default: return "Unknown";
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

  if (ends_with_ci(path, ".wav")) {
    drwav_uint64 total_frames = 0;
    float* pcm = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &channels, &sr, &total_frames, nullptr);
    if (!pcm) {
      if (err_out) *err_out = "Failed to decode WAV file: " + path;
      return false;
    }
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drwav_free(pcm, nullptr);
  } else if (ends_with_ci(path, ".mp3")) {
    drmp3_config cfg{};
    drmp3_uint64 total_frames = 0;
    float* pcm = drmp3_open_file_and_read_pcm_frames_f32(path.c_str(), &cfg, &total_frames, nullptr);
    if (!pcm) {
      if (err_out) *err_out = "Failed to decode MP3 file: " + path;
      return false;
    }
    channels = cfg.channels;
    sr = cfg.sampleRate;
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drmp3_free(pcm, nullptr);
  } else if (ends_with_ci(path, ".flac")) {
    drflac_uint64 total_frames = 0;
    float* pcm = drflac_open_file_and_read_pcm_frames_f32(path.c_str(), &channels, &sr, &total_frames, nullptr);
    if (!pcm) {
      if (err_out) *err_out = "Failed to decode FLAC file: " + path;
      return false;
    }
    to_stereo_interleaved(pcm, static_cast<size_t>(total_frames), channels, raw_stereo);
    drflac_free(pcm, nullptr);
  } else {
    // Fallback probe: try WAV -> MP3 -> FLAC by content header
    drwav_uint64 wf = 0;
    if (float* pcm = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &channels, &sr, &wf, nullptr)) {
      to_stereo_interleaved(pcm, static_cast<size_t>(wf), channels, raw_stereo);
      drwav_free(pcm, nullptr);
    } else {
      drmp3_config cfg{};
      drmp3_uint64 mf = 0;
      if (float* mpcm = drmp3_open_file_and_read_pcm_frames_f32(path.c_str(), &cfg, &mf, nullptr)) {
        channels = cfg.channels;
        sr = cfg.sampleRate;
        to_stereo_interleaved(mpcm, static_cast<size_t>(mf), channels, raw_stereo);
        drmp3_free(mpcm, nullptr);
      } else {
        if (err_out) *err_out = "Unsupported or unreadable audio format (supported: WAV, MP3, FLAC): " + path;
        return false;
      }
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
  // Two crisp harmonic chime pulses (L-only pulse, R-only pulse, then stereo phase-check pulse)
  // so the user can verify both stereo separation and multi-speaker zero-echo phase lock!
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
      float mono = static_cast<float>(0.35 * env * std::sin(2.0 * kPi * 1318.51 * lt));
      s_l = s_r = mono;
    }
    out[i * 2] = s_l;
    out[i * 2 + 1] = s_r;
  }
  return out;
}

// ---------------------------------------------------------------- AudioEngine

AudioEngine::AudioEngine() {
  primary_clock_.reset(48000.0);
  mic_proc_.init(48000);
}

AudioEngine::~AudioEngine() {
  stop_recording();
}

void AudioEngine::set_mode(EngineMode mode) {
  std::lock_guard<std::mutex> lock(mu_);
  mode_ = mode;
}

EngineMode AudioEngine::mode() const {
  std::lock_guard<std::mutex> lock(mu_);
  return mode_;
}

void AudioEngine::set_paused(bool paused) {
  std::lock_guard<std::mutex> lock(mu_);
  paused_ = paused;
}

bool AudioEngine::is_paused() const {
  std::lock_guard<std::mutex> lock(mu_);
  return paused_;
}

void AudioEngine::set_primary_device(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  selected_primary_id_ = id;
}

std::string AudioEngine::selected_primary_device() const {
  std::lock_guard<std::mutex> lock(mu_);
  return selected_primary_id_;
}

AudioEngine::EndpointSlot* AudioEngine::find_or_create_slot_locked(const std::string& id) {
  for (auto& s : slots_) {
    if (s->cfg.id == id) return s.get();
  }
  auto slot = std::make_unique<EndpointSlot>();
  slot->cfg.id = id;
  slot->clock.reset(engine_sr_);
  slot->controller.reset(960.0);
  slot->resampler.reset(engine_sr_);
  EndpointSlot* ptr = slot.get();
  slots_.push_back(std::move(slot));
  return ptr;
}

void AudioEngine::upsert_endpoint_config(const OutputEndpointConfig& cfg) {
  std::lock_guard<std::mutex> lock(mu_);
  EndpointSlot* slot = find_or_create_slot_locked(cfg.id);
  bool newly_enabled = (!slot->cfg.enabled && cfg.enabled);
  slot->cfg = cfg;
  if (newly_enabled) {
    slot->primed = false;
  }
}

std::vector<OutputEndpointConfig> AudioEngine::get_endpoint_configs() const {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<OutputEndpointConfig> out;
  out.reserve(slots_.size());
  for (const auto& s : slots_) out.push_back(s->cfg);
  return out;
}

void AudioEngine::remove_endpoint(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  slots_.erase(std::remove_if(slots_.begin(), slots_.end(),
                              [&](const std::unique_ptr<EndpointSlot>& s) { return s->cfg.id == id; }),
               slots_.end());
}

bool AudioEngine::load_track(const std::string& track_id,
                             const std::string& title,
                             const std::string& original_path,
                             const std::string& instrumental_path) {
  std::vector<float> orig;
  std::string err;
  uint32_t sr = 48000;
  {
    std::lock_guard<std::mutex> lock(mu_);
    sr = engine_sr_;
  }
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

  std::lock_guard<std::mutex> lock(mu_);
  track_ = std::move(t);
  transport_cursor_frames_ = 0.0;
  transport_playing_ = false;
  return true;
}

void AudioEngine::unload_track() {
  std::lock_guard<std::mutex> lock(mu_);
  transport_playing_ = false;
  transport_cursor_frames_ = 0.0;
  track_.reset();
}

void AudioEngine::transport_play() {
  std::lock_guard<std::mutex> lock(mu_);
  if (track_) transport_playing_ = true;
}

void AudioEngine::transport_pause() {
  std::lock_guard<std::mutex> lock(mu_);
  transport_playing_ = false;
}

void AudioEngine::transport_seek_ms(double pos_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!track_) return;
  double f = std::max(0.0, pos_ms * static_cast<double>(track_->sample_rate) / 1000.0);
  double max_f = static_cast<double>(track_->frame_count());
  transport_cursor_frames_ = std::min(f, max_f);
}

void AudioEngine::set_playback_speed(double speed) {
  std::lock_guard<std::mutex> lock(mu_);
  playback_speed_ = std::clamp(speed, 0.5, 2.0);
}

void AudioEngine::set_pitch_semitones(int semitones) {
  std::lock_guard<std::mutex> lock(mu_);
  pitch_semitones_ = std::clamp(semitones, -12, 12);
}

void AudioEngine::set_vocal_mix(VocalMixMode mode, float mix_level) {
  std::lock_guard<std::mutex> lock(mu_);
  vocal_mode_ = mode;
  vocal_mix_level_ = std::clamp(mix_level, 0.0f, 1.0f);
}

void AudioEngine::set_master_volume(float vol, bool muted) {
  std::lock_guard<std::mutex> lock(mu_);
  master_volume_ = std::clamp(vol, 0.0f, 1.5f);
  master_muted_ = muted;
}

void AudioEngine::trigger_sync_test_tone() {
  std::lock_guard<std::mutex> lock(mu_);
  overlay_stereo_ = generate_sync_test_chime(engine_sr_);
  overlay_cursor_ = 0;
}

void AudioEngine::trigger_calibration_probe() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<float> probe = AcousticCalibrator::generate_probe(engine_sr_, 0.35);
  overlay_stereo_.resize(probe.size() * 2);
  for (size_t i = 0; i < probe.size(); ++i) {
    overlay_stereo_[i * 2] = probe[i];
    overlay_stereo_[i * 2 + 1] = probe[i];
  }
  overlay_cursor_ = 0;
}

void AudioEngine::set_mic_enabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mu_);
  mic_enabled_ = enabled;
  if (!enabled) {
    mic_ring_.clear();
    last_pitch_ = PitchEstimate{};
    last_pitch_.note_name = "--";
  }
}

void AudioEngine::set_mic_params(MicFxMode mode, float gain, float reverb_mix, float gate_thresh) {
  std::lock_guard<std::mutex> lock(mu_);
  mic_proc_.set_mode(mode);
  mic_proc_.set_gain(gain);
  mic_proc_.set_reverb_mix(reverb_mix);
  mic_proc_.set_noise_gate(gate_thresh);
}

bool AudioEngine::start_recording(const std::string& wav_path, std::string* err_out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (wav_writer_) {
    drwav_uninit(static_cast<drwav*>(wav_writer_));
    delete static_cast<drwav*>(wav_writer_);
    wav_writer_ = nullptr;
  }
  drwav_data_format fmt{};
  fmt.container = drwav_container_riff;
  fmt.format = DR_WAVE_FORMAT_IEEE_FLOAT;
  fmt.channels = 2;
  fmt.sampleRate = engine_sr_;
  fmt.bitsPerSample = 32;

  auto* writer = new drwav();
  if (!drwav_init_file_write(writer, wav_path.c_str(), &fmt, nullptr)) {
    delete writer;
    if (err_out) *err_out = "Unable to open recording WAV file for writing: " + wav_path;
    return false;
  }
  wav_writer_ = writer;
  recording_active_ = true;
  recording_path_ = wav_path;
  return true;
}

void AudioEngine::stop_recording() {
  std::lock_guard<std::mutex> lock(mu_);
  if (wav_writer_) {
    drwav_uninit(static_cast<drwav*>(wav_writer_));
    delete static_cast<drwav*>(wav_writer_);
    wav_writer_ = nullptr;
  }
  recording_active_ = false;
}

void AudioEngine::update_primary_capture_info(const std::string& id,
                                              const std::string& name,
                                              const AudioFormat& fmt,
                                              double endpoint_latency_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  bool sr_changed = (fmt.sample_rate > 0 && fmt.sample_rate != engine_sr_);
  active_primary_id_ = id;
  active_primary_name_ = name;
  primary_format_ = fmt;
  primary_latency_ms_ = endpoint_latency_ms;
  if (sr_changed) {
    engine_sr_ = fmt.sample_rate;
    primary_clock_.reset(engine_sr_);
    mic_proc_.init(engine_sr_);
    pitch_detector_.set_sample_rate(engine_sr_);
    for (auto& s : slots_) {
      s->resampler.reset(s->format.sample_rate > 0 ? s->format.sample_rate : engine_sr_);
      s->primed = false;
    }
  }
}

void AudioEngine::push_primary_clock_sample(uint64_t device_pos, uint64_t clock_freq, uint64_t qpc_ns) {
  std::lock_guard<std::mutex> lock(mu_);
  primary_clock_.push_sample(device_pos, clock_freq, qpc_ns);
}

void AudioEngine::distribute_stereo_to_slots_locked(const float* stereo,
                                                    size_t frames,
                                                    uint32_t source_sr,
                                                    bool is_silent) {
  // Compute slowest enabled Bluetooth/endpoint delay in StudioTransport mode so wired
  // speakers can also be delayed to match slower Bluetooth speakers!
  double max_pipeline_ms = 0.0;
  if (mode_ == EngineMode::StudioTransport) {
    for (const auto& s : slots_) {
      if (!s->cfg.enabled) continue;
      double p = s->endpoint_latency_ms + s->cfg.bluetooth_latency_ms;
      if (p > max_pipeline_ms) max_pipeline_ms = p;
    }
  }

  for (auto& s : slots_) {
    if (!s->cfg.enabled) continue;
    if (mode_ == EngineMode::LoopbackMirror && s->cfg.id == active_primary_id_) continue;

    uint32_t out_sr = s->format.sample_rate > 0 ? s->format.sample_rate : source_sr;
    double base_target_ms = 20.0;  // 20 ms jitter cushion (midpoint) for 10-20ms WASAPI packets
    double extra_delay_ms = 0.0;
    if (mode_ == EngineMode::StudioTransport) {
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
      // Pre-roll target_in_frames of silence so initial pull has zero startup underrun
      size_t pre_frames = static_cast<size_t>(std::llround(target_in_frames));
      if (pre_frames > 0) {
        std::vector<float> zeros(pre_frames * 2, 0.0f);
        s->resampler.push(zeros.data(), pre_frames);
      }
      s->primed = true;
    }

    if (is_silent) {
      scratch_stereo_.assign(frames * 2, 0.0f);
      s->resampler.push(scratch_stereo_.data(), frames);
    } else {
      s->resampler.push(stereo, frames);
    }

    // Check for catastrophic runaway buffer (e.g. after Windows sleep or BT stall)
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
  if (frames == 0) return;
  std::lock_guard<std::mutex> lock(mu_);
  if (paused_) return;

  total_capture_frames_ += frames;
  scratch_stereo_.resize(frames * 2);

  if (is_silent || !raw_data) {
    std::fill(scratch_stereo_.begin(), scratch_stereo_.end(), 0.0f);
  } else {
    if (!convert_to_stereo_float(raw_data, frames, fmt, scratch_stereo_.data())) {
      std::fill(scratch_stereo_.begin(), scratch_stereo_.end(), 0.0f);
      ++engine_errors_;
      last_engine_error_ = "Unsupported loopback audio format";
    }
  }

  // Mix in any one-shot sync test tone / calibration probe
  if (overlay_cursor_ < overlay_stereo_.size()) {
    size_t avail = (overlay_stereo_.size() - overlay_cursor_) / 2;
    size_t n = std::min(frames, avail);
    for (size_t i = 0; i < n; ++i) {
      scratch_stereo_[i * 2] += overlay_stereo_[overlay_cursor_ + i * 2];
      scratch_stereo_[i * 2 + 1] += overlay_stereo_[overlay_cursor_ + i * 2 + 1];
    }
    overlay_cursor_ += n * 2;
    is_silent = false;
  }

  fft_.push_stereo(scratch_stereo_.data(), frames, is_silent);
  fft_.update(now_ms_steady());

  if (mode_ == EngineMode::LoopbackMirror) {
    distribute_stereo_to_slots_locked(scratch_stereo_.data(), frames, fmt.sample_rate, is_silent);
  }
}

void AudioEngine::render_transport_mix_locked(float* out_stereo, size_t frames) {
  std::fill(out_stereo, out_stereo + frames * 2, 0.0f);

  if (track_ && transport_playing_ && !paused_) {
    double pitch_factor = std::pow(2.0, static_cast<double>(pitch_semitones_) / 12.0);
    double step = playback_speed_ * pitch_factor;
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

      out_stereo[i * 2] = l * gain;
      out_stereo[i * 2 + 1] = r * gain;
      transport_cursor_frames_ += step;
    }
  }

  // Mix processed microphone audio on the exact same transport output
  if (mic_enabled_ && !mic_ring_.empty()) {
    size_t avail = mic_ring_.size() / 2;
    size_t n = std::min(frames, avail);
    for (size_t i = 0; i < n; ++i) {
      out_stereo[i * 2] += mic_ring_[i * 2];
      out_stereo[i * 2 + 1] += mic_ring_[i * 2 + 1];
    }
    mic_ring_.erase(mic_ring_.begin(), mic_ring_.begin() + static_cast<ptrdiff_t>(n * 2));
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
  if (frames == 0) return;
  std::lock_guard<std::mutex> lock(mu_);
  if (mode_ != EngineMode::StudioTransport) return;

  scratch_stereo_.resize(frames * 2);
  render_transport_mix_locked(scratch_stereo_.data(), frames);

  bool silent = true;
  for (float s : scratch_stereo_) {
    if (std::abs(s) > 1e-6f) { silent = false; break; }
  }

  if (recording_active_ && wav_writer_) {
    drwav_write_pcm_frames(static_cast<drwav*>(wav_writer_), frames, scratch_stereo_.data());
  }

  fft_.push_stereo(scratch_stereo_.data(), frames, silent);
  fft_.update(now_ms_steady());
  distribute_stereo_to_slots_locked(scratch_stereo_.data(), frames, engine_sr_, silent);
}

void AudioEngine::push_mic_audio(const float* mono_samples, size_t frames) {
  if (!mono_samples || frames == 0) return;
  std::lock_guard<std::mutex> lock(mu_);
  if (!mic_enabled_) return;

  std::vector<float> proc_stereo(frames * 2);
  mic_proc_.process(mono_samples, proc_stereo.data(), frames);
  mic_ring_.insert(mic_ring_.end(), proc_stereo.begin(), proc_stereo.end());
  // Cap mic ring at 100 ms to keep latency low
  size_t max_floats = (engine_sr_ / 10) * 2;
  if (mic_ring_.size() > max_floats) {
    mic_ring_.erase(mic_ring_.begin(), mic_ring_.begin() + static_cast<ptrdiff_t>(mic_ring_.size() - max_floats));
  }

  mic_pitch_buf_.insert(mic_pitch_buf_.end(), mono_samples, mono_samples + frames);
  if (mic_pitch_buf_.size() >= 2048) {
    if (mic_pitch_buf_.size() > 4096) {
      mic_pitch_buf_.erase(mic_pitch_buf_.begin(), mic_pitch_buf_.begin() + static_cast<ptrdiff_t>(mic_pitch_buf_.size() - 2048));
    }
    last_pitch_ = pitch_detector_.detect(mic_pitch_buf_.data(), mic_pitch_buf_.size());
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
  std::lock_guard<std::mutex> lock(mu_);
  EndpointSlot* slot = find_or_create_slot_locked(id);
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
  std::lock_guard<std::mutex> lock(mu_);
  EndpointSlot* slot = find_or_create_slot_locked(id);
  ++slot->recovery_events;
  slot->primed = false;
}

bool AudioEngine::pull_endpoint_audio(const std::string& id,
                                      size_t frames,
                                      double dt_s,
                                      uint8_t* out_raw,
                                      const AudioFormat& out_fmt,
                                      bool* out_is_silent) {
  if (frames == 0 || !out_raw) return false;
  std::lock_guard<std::mutex> lock(mu_);

  EndpointSlot* slot = find_or_create_slot_locked(id);
  if (!slot->primed) {
    std::memset(out_raw, 0, frames * out_fmt.block_align());
    if (out_is_silent) *out_is_silent = true;
    return true;
  }
  uint32_t src_sr = (mode_ == EngineMode::LoopbackMirror && primary_format_.sample_rate > 0)
                        ? primary_format_.sample_rate
                        : engine_sr_;
  uint32_t dst_sr = out_fmt.sample_rate > 0 ? out_fmt.sample_rate : src_sr;
  double nominal_ratio = static_cast<double>(src_sr) / static_cast<double>(dst_sr);

  double primary_norm_rate = (mode_ == EngineMode::LoopbackMirror && primary_clock_.is_locked())
                                 ? (primary_clock_.measured_rate() / primary_clock_.nominal_rate())
                                 : 1.0;
  double sec_norm_rate = slot->clock.is_locked()
                             ? (slot->clock.measured_rate() / slot->clock.nominal_rate())
                             : 1.0;
  double skew_ratio = primary_norm_rate / sec_norm_rate;

  double midpoint_buffered = slot->resampler.buffered_frames() -
                             0.5 * static_cast<double>(frames) * nominal_ratio * skew_ratio;
  double ratio = slot->controller.update(dt_s, nominal_ratio, skew_ratio, midpoint_buffered);

  std::vector<float> tmp_stereo(frames * 2, 0.0f);
  bool ok = slot->resampler.render(tmp_stereo.data(), frames, ratio, slot->cfg.dsp);

  bool silent = slot->cfg.dsp.muted || paused_;
  if (!silent) {
    silent = true;
    for (float v : tmp_stereo) {
      if (std::abs(v) > 1e-7f) { silent = false; break; }
    }
  }
  if (out_is_silent) *out_is_silent = silent;

  convert_from_stereo_float(tmp_stereo.data(), frames, out_fmt, out_raw);
  return ok;
}

void AudioEngine::set_cpu_usage(double pct) {
  std::lock_guard<std::mutex> lock(mu_);
  cpu_usage_pct_ = std::clamp(pct, 0.0, 100.0);
}

void AudioEngine::record_engine_error(const std::string& err) {
  std::lock_guard<std::mutex> lock(mu_);
  ++engine_errors_;
  last_engine_error_ = err;
}

EngineDiagnostics AudioEngine::get_diagnostics() const {
  std::lock_guard<std::mutex> lock(mu_);
  EngineDiagnostics d;
  d.mode = mode_;
  d.paused = paused_;
  d.sample_rate = engine_sr_;
  d.primary_device_id = active_primary_id_;
  d.primary_device_name = active_primary_name_;
  d.primary_format = primary_format_;
  d.primary_drift_ppm = primary_clock_.drift_ppm();
  d.primary_latency_ms = primary_latency_ms_;
  d.cpu_usage_pct = cpu_usage_pct_;
  d.peak_left = fft_.peak_l;
  d.peak_right = fft_.peak_r;
  d.total_capture_frames = total_capture_frames_;
  d.engine_errors = engine_errors_;
  d.last_engine_error = last_engine_error_;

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

  d.mic_enabled = mic_enabled_;
  d.recording_active = recording_active_;
  d.recording_path = recording_path_;
  d.mic_pitch = last_pitch_;

  d.receiving_audio = fft_.is_receiving_audio;
  d.sub_bass = fft_.sub_bass;
  d.low_mid = fft_.low_mid;
  d.vocal_mid = fft_.vocal_mid;
  d.high_treble = fft_.high_treble;
  d.beat_pulse = fft_.beat_pulse;
  d.estimated_bpm = fft_.estimated_bpm;
  d.spectrum.assign(fft_.spectrum, fft_.spectrum + FftAnalyzer::kSpectrumBins);

  for (const auto& s : slots_) {
    OutputEndpointDiagnostics ed;
    ed.id = s->cfg.id;
    ed.name = s->cfg.name;
    ed.is_primary = (s->cfg.id == active_primary_id_) || s->cfg.is_primary;
    ed.is_bluetooth = s->cfg.is_bluetooth;
    ed.is_hands_free = s->cfg.is_hands_free;
    ed.is_connected = s->cfg.is_connected;
    ed.enabled = s->cfg.enabled;
    ed.state = s->state;
    ed.format = s->format;
    ed.clock_frequency_hz = s->clock.clock_frequency();
    ed.drift_ppm = s->clock.drift_ppm();
    ed.buffer_depth_ms = s->format.sample_rate > 0
                             ? (s->resampler.buffered_frames() * 1000.0 / static_cast<double>(engine_sr_)) + s->hw_padding_ms
                             : 0.0;
    ed.underruns = s->resampler.underrun_count();
    ed.overruns = s->resampler.recovery_count();
    ed.dropped_frames = s->dropped_frames;
    ed.recovery_events = s->recovery_events;
    ed.resampling_ratio = s->resampler.smoothed_ratio();
    ed.latency.clock_drift_ppm = s->clock.drift_ppm();
    ed.latency.endpoint_latency_ms = s->endpoint_latency_ms;
    ed.latency.bluetooth_latency_ms = s->cfg.bluetooth_latency_ms;
    ed.latency.user_offset_ms = s->cfg.user_offset_ms;
    ed.last_error = s->last_error;
    d.endpoints.push_back(std::move(ed));
  }

  return d;
}

}  // namespace studio::audio
