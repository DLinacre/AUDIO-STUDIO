#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace studio::audio {

namespace {

constexpr double kPi = 3.14159265358979323846;

inline float hermite4pt(float frac, float ym1, float y0, float y1, float y2) {
  float c0 = y0;
  float c1 = 0.5f * (y1 - ym1);
  float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
  float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
  return ((c3 * frac + c2) * frac + c1) * frac + c0;
}

inline float sanitize(float x) {
  if (!std::isfinite(x)) return 0.0f;
  if (x > -1e-20f && x < 1e-20f) return 0.0f;
  return x;
}

inline float soft_saturate(float x) {
  if (x > 0.98f) return 0.98f + 0.02f * std::tanh((x - 0.98f) * 10.0f);
  if (x < -0.98f) return -0.98f + 0.02f * std::tanh((x + 0.98f) * 10.0f);
  return x;
}

size_t next_power_of_two(size_t n) {
  size_t p = 1;
  while (p < n) p <<= 1;
  return p;
}

}  // namespace

// ------------------------------------------------------------ BiquadFilter

void BiquadFilter::configure_peaking(double sample_rate, double center_freq, double gain_db, double q) {
  if (sample_rate <= 0.0) sample_rate = 48000.0;
  double A = std::pow(10.0, gain_db / 40.0);
  double w0 = 2.0 * kPi * std::min(center_freq, sample_rate * 0.45) / sample_rate;
  double alpha = std::sin(w0) / (2.0 * std::max(0.1, q));

  double b0 = 1.0 + alpha * A;
  double b1 = -2.0 * std::cos(w0);
  double b2 = 1.0 - alpha * A;
  double a0 = 1.0 + alpha / A;
  double a1 = -2.0 * std::cos(w0);
  double a2 = 1.0 - alpha / A;

  b0_ = static_cast<float>(b0 / a0);
  b1_ = static_cast<float>(b1 / a0);
  b2_ = static_cast<float>(b2 / a0);
  a1_ = static_cast<float>(a1 / a0);
  a2_ = static_cast<float>(a2 / a0);
}

void BiquadFilter::configure_lowpass(double sample_rate, double cutoff_freq, double q) {
  if (sample_rate <= 0.0) sample_rate = 48000.0;
  double w0 = 2.0 * kPi * std::min(cutoff_freq, sample_rate * 0.45) / sample_rate;
  double cw = std::cos(w0);
  double sw = std::sin(w0);
  double alpha = sw / (2.0 * std::max(0.1, q));

  double b0 = (1.0 - cw) * 0.5;
  double b1 = 1.0 - cw;
  double b2 = (1.0 - cw) * 0.5;
  double a0 = 1.0 + alpha;
  double a1 = -2.0 * cw;
  double a2 = 1.0 - alpha;

  b0_ = static_cast<float>(b0 / a0);
  b1_ = static_cast<float>(b1 / a0);
  b2_ = static_cast<float>(b2 / a0);
  a1_ = static_cast<float>(a1 / a0);
  a2_ = static_cast<float>(a2 / a0);
}

void BiquadFilter::configure_highpass(double sample_rate, double cutoff_freq, double q) {
  if (sample_rate <= 0.0) sample_rate = 48000.0;
  double w0 = 2.0 * kPi * std::min(cutoff_freq, sample_rate * 0.45) / sample_rate;
  double cw = std::cos(w0);
  double sw = std::sin(w0);
  double alpha = sw / (2.0 * std::max(0.1, q));

  double b0 = (1.0 + cw) * 0.5;
  double b1 = -(1.0 + cw);
  double b2 = (1.0 + cw) * 0.5;
  double a0 = 1.0 + alpha;
  double a1 = -2.0 * cw;
  double a2 = 1.0 - alpha;

  b0_ = static_cast<float>(b0 / a0);
  b1_ = static_cast<float>(b1 / a0);
  b2_ = static_cast<float>(b2 / a0);
  a1_ = static_cast<float>(a1 / a0);
  a2_ = static_cast<float>(a2 / a0);
}

void BiquadFilter::reset() {
  x1_ = x2_ = y1_ = y2_ = 0.0f;
}

float BiquadFilter::process(float in) {
  if (!std::isfinite(in)) {
    reset();
    return 0.0f;
  }
  float out = b0_ * in + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
  if (!std::isfinite(out)) {
    reset();
    return in;
  }
  out = sanitize(out);
  x2_ = x1_;
  x1_ = in;
  y2_ = y1_;
  y1_ = out;
  return out;
}

// --------------------------------------------------------- AudioClockTracker

void AudioClockTracker::reset(double nominal_sample_rate) {
  nominal_rate_ = std::max(8000.0, nominal_sample_rate);
  measured_rate_ = nominal_rate_;
  drift_ppm_ = 0.0;
  clock_freq_ = 0;
  has_anchor_ = false;
  anchor_pos_ = 0;
  anchor_qpc_ns_ = 0;
  last_pos_ = 0;
  last_qpc_ns_ = 0;
  last_stream_frames_ = 0.0;
  sample_count_ = 0;
}

void AudioClockTracker::push_sample(uint64_t device_pos, uint64_t clock_freq, uint64_t qpc_ns) {
  if (clock_freq == 0 || qpc_ns == 0) return;

  if (!has_anchor_ || clock_freq != clock_freq_ || device_pos < last_pos_ || qpc_ns <= last_qpc_ns_) {
    has_anchor_ = true;
    anchor_pos_ = device_pos;
    anchor_qpc_ns_ = qpc_ns;
    last_pos_ = device_pos;
    last_qpc_ns_ = qpc_ns;
    clock_freq_ = clock_freq;
    last_stream_frames_ = static_cast<double>(device_pos) * (nominal_rate_ / static_cast<double>(clock_freq));
    sample_count_ = 1;
    return;
  }

  // Convert device clock ticks into nominal audio frames.
  const double scale = nominal_rate_ / static_cast<double>(clock_freq);
  last_pos_ = device_pos;
  last_qpc_ns_ = qpc_ns;
  last_stream_frames_ = static_cast<double>(device_pos) * scale;
  ++sample_count_;

  const double elapsed_s = static_cast<double>(qpc_ns - anchor_qpc_ns_) * 1e-9;
  if (elapsed_s >= 1.0) {
    const double d_frames = static_cast<double>(device_pos - anchor_pos_) * scale;
    const double inst_rate = d_frames / elapsed_s;
    // Reject Bluetooth ACL packet-burst jitter and QPC stall outliers (> +/- 0.15% / 1500 ppm)
    if (inst_rate > nominal_rate_ * 0.9985 && inst_rate < nominal_rate_ * 1.0015) {
      const double alpha = (elapsed_s < 2.5) ? 0.08 : 0.05;
      measured_rate_ = measured_rate_ * (1.0 - alpha) + inst_rate * alpha;
      double raw_ppm = ((measured_rate_ - nominal_rate_) / nominal_rate_) * 1.0e6;
      drift_ppm_ = std::clamp(raw_ppm, -1500.0, 1500.0);
    }
    // Slide anchor every 4 seconds so long-running thermal drift is tracked accurately.
    if (elapsed_s >= 4.0) {
      anchor_pos_ = device_pos;
      anchor_qpc_ns_ = qpc_ns;
    }
  }
}

double AudioClockTracker::current_stream_frames(uint64_t qpc_ns) const {
  if (!has_anchor_ || clock_freq_ == 0) return 0.0;
  if (qpc_ns <= last_qpc_ns_) return last_stream_frames_;
  double dt_s = static_cast<double>(qpc_ns - last_qpc_ns_) * 1e-9;
  if (dt_s > 0.25) dt_s = 0.25;
  return last_stream_frames_ + dt_s * measured_rate_;
}

// ------------------------------------------------------ ClockSyncController

void ClockSyncController::reset(double target_delay_frames) {
  target_delay_frames_ = std::max(64.0, target_delay_frames);
  integral_ = 0.0;
  last_phase_error_ = 0.0;
  current_ratio_ = 1.0;
  initialized_ = false;
}

void ClockSyncController::set_target_delay_frames(double target_delay_frames) {
  target_delay_frames_ = std::max(64.0, target_delay_frames);
}

double ClockSyncController::update(double dt_s,
                                   double nominal_ratio,
                                   double clock_skew_ratio,
                                   double buffered_frames) {
  if (nominal_ratio <= 0.1 || nominal_ratio >= 10.0) nominal_ratio = 1.0;
  if (clock_skew_ratio <= 0.9985 || clock_skew_ratio >= 1.0015) clock_skew_ratio = 1.0;
  dt_s = std::clamp(dt_s, 0.0005, 0.1);

  // Positive phase_error means buffer has MORE frames than target -> read slightly faster.
  const double phase_error = buffered_frames - target_delay_frames_;
  last_phase_error_ = phase_error;

  // PI gains tuned for smooth inaudible phase tracking:
  // A 48-frame (1 ms @ 48kHz) phase error produces a ~0.00096 (960 ppm) pull,
  // smoothly converging within ~1-2 seconds without audible pitch artifacts.
  constexpr double kKp = 2.0e-5;
  constexpr double kKi = 4.0e-6;
  constexpr double kMaxTrim = 0.004;        // +/- 4000 ppm max pull
  constexpr double kMaxIntegral = 0.002;    // +/- 2000 ppm integral clamp

  integral_ = std::clamp(integral_ + phase_error * dt_s * kKi, -kMaxIntegral, kMaxIntegral);
  const double trim = std::clamp(phase_error * kKp + integral_, -kMaxTrim, kMaxTrim);

  const double target = nominal_ratio * clock_skew_ratio * (1.0 + trim);
  if (!initialized_) {
    current_ratio_ = target;
    initialized_ = true;
  } else {
    // Low-pass filter ratio adjustments (tau ~ 80 ms) so pitch transitions stay ultra-smooth.
    const double alpha = 1.0 - std::exp(-dt_s / 0.08);
    current_ratio_ += (target - current_ratio_) * alpha;
  }
  return current_ratio_;
}

// ------------------------------------------------------ ContinuousResampler

ContinuousResampler::ContinuousResampler(size_t capacity_frames) {
  capacity_ = next_power_of_two(std::max<size_t>(16384, capacity_frames));
  capacity_mask_ = capacity_ - 1;
  ring_l_.assign(capacity_, 0.0f);
  ring_r_.assign(capacity_, 0.0f);
  reset(48000.0);
}

void ContinuousResampler::reset(double sample_rate_out) {
  sample_rate_out_ = std::max(8000.0, sample_rate_out);
  std::fill(ring_l_.begin(), ring_l_.end(), 0.0f);
  std::fill(ring_r_.begin(), ring_r_.end(), 0.0f);
  write_pos_ = 0;
  read_pos_ = 0.0;
  current_ratio_ = 1.0;
  smoothed_gain_ = 1.0f;
  crossfading_ = false;
  fade_old_pos_ = 0.0;
  fade_samples_left_ = 0;
  fade_total_samples_ = std::max<size_t>(64, static_cast<size_t>(sample_rate_out_ * 0.005));
  eq_l_.reset();
  eq_r_.reset();
  update_clarity_filters(sample_rate_out_, last_preset_);
}

void ContinuousResampler::update_clarity_filters(double sample_rate, ClarityPreset preset) {
  last_preset_ = preset;
  if (preset == ClarityPreset::Off) {
    eq_l_.reset();
    eq_r_.reset();
    return;
  }
  double gain_db = (preset == ClarityPreset::ExtraCrisp) ? 5.5 : 3.5;
  eq_l_.configure_peaking(sample_rate, 2800.0, gain_db, 0.95);
  eq_r_.configure_peaking(sample_rate, 2800.0, gain_db, 0.95);
}

void ContinuousResampler::push(const float* interleaved_stereo, size_t frames) {
  if (frames == 0 || !interleaved_stereo) return;
  for (size_t i = 0; i < frames; ++i) {
    size_t idx = static_cast<size_t>(write_pos_) & capacity_mask_;
    ring_l_[idx] = sanitize(interleaved_stereo[i * 2]);
    ring_r_[idx] = sanitize(interleaved_stereo[i * 2 + 1]);
    ++write_pos_;
  }
  // If producer far outran consumer (e.g. consumer paused), advance read_pos_ safely
  // inside valid ring window so Hermite neighbors never wrap onto overwritten data.
  double max_safe = static_cast<double>(capacity_ - 64);
  if (static_cast<double>(write_pos_) - read_pos_ > max_safe) {
    read_pos_ = static_cast<double>(write_pos_) - max_safe * 0.5;
    ++recoveries_;
  }
}

void ContinuousResampler::push_silence(size_t frames) {
  if (frames == 0) return;
  for (size_t i = 0; i < frames; ++i) {
    size_t idx = static_cast<size_t>(write_pos_) & capacity_mask_;
    ring_l_[idx] = 0.0f;
    ring_r_[idx] = 0.0f;
    ++write_pos_;
  }
  double max_safe = static_cast<double>(capacity_ - 64);
  if (static_cast<double>(write_pos_) - read_pos_ > max_safe) {
    read_pos_ = static_cast<double>(write_pos_) - max_safe * 0.5;
    ++recoveries_;
  }
}

double ContinuousResampler::buffered_frames() const {
  return static_cast<double>(write_pos_) - read_pos_;
}

void ContinuousResampler::seek_buffered_delay(double desired_delay_frames) {
  desired_delay_frames = std::clamp(desired_delay_frames, 8.0, static_cast<double>(capacity_ - 64));
  double new_pos = static_cast<double>(write_pos_) - desired_delay_frames;
  if (new_pos < 2.0) new_pos = 2.0;

  if (std::abs(new_pos - read_pos_) > 4.0 && write_pos_ > 64) {
    fade_old_pos_ = read_pos_;
    fade_samples_left_ = fade_total_samples_;
    crossfading_ = true;
    ++recoveries_;
  }
  read_pos_ = new_pos;
}

float ContinuousResampler::read_hermite(size_t ch, double pos) const {
  if (pos < 1.0) pos = 1.0;
  uint64_t i0 = static_cast<uint64_t>(pos);
  float frac = static_cast<float>(pos - static_cast<double>(i0));

  size_t im1 = static_cast<size_t>(i0 - 1) & capacity_mask_;
  size_t i_0 = static_cast<size_t>(i0) & capacity_mask_;
  size_t i1  = static_cast<size_t>(i0 + 1) & capacity_mask_;
  size_t i2  = static_cast<size_t>(i0 + 2) & capacity_mask_;

  const auto& buf = (ch == 0) ? ring_l_ : ring_r_;
  return hermite4pt(frac, buf[im1], buf[i_0], buf[i1], buf[i2]);
}

bool ContinuousResampler::render(float* out_stereo,
                                 size_t out_frames,
                                 double target_ratio,
                                 const SpeakerDspConfig& cfg) {
  if (!out_stereo || out_frames == 0) return true;
  if (cfg.clarity != last_preset_) {
    update_clarity_filters(sample_rate_out_, cfg.clarity);
  }

  target_ratio = std::clamp(target_ratio, 0.2, 5.0);

  // Need at least 3 frames ahead of cursor for 4-point Hermite [i-1, i, i+1, i+2].
  double needed = static_cast<double>(out_frames) * target_ratio + 3.0;
  if (write_pos_ < 4 || buffered_frames() < needed) {
    // Smooth fade-out to zero on underrun rather than abrupt click or garbage read.
    for (size_t i = 0; i < out_frames; ++i) {
      smoothed_gain_ *= 0.96f;
      if (smoothed_gain_ < 1e-4f) smoothed_gain_ = 0.0f;
      if (buffered_frames() >= 3.0) {
        float l = read_hermite(0, read_pos_) * smoothed_gain_;
        float r = read_hermite(1, read_pos_) * smoothed_gain_;
        out_stereo[i * 2] = l;
        out_stereo[i * 2 + 1] = r;
        read_pos_ += current_ratio_;
      } else {
        out_stereo[i * 2] = 0.0f;
        out_stereo[i * 2 + 1] = 0.0f;
      }
    }
    ++underruns_;
    return false;
  }

  const bool pure_bypass = cfg.bypass &&
                           !cfg.muted &&
                           std::abs(cfg.volume - 1.0f) < 1e-5f &&
                           cfg.channel_mode == ChannelMode::Stereo &&
                           cfg.clarity == ClarityPreset::Off &&
                           !cfg.soft_limiter;

  const float target_gain = cfg.muted ? 0.0f : std::clamp(cfg.volume, 0.0f, 2.0f);
  const bool apply_eq = (!cfg.bypass && cfg.clarity != ClarityPreset::Off);
  const float mono_mix = apply_eq ? std::clamp(cfg.clarity_mono_blend, 0.0f, 0.65f) : 0.0f;
  const float stereo_keep = 1.0f - mono_mix;

  for (size_t i = 0; i < out_frames; ++i) {
    // Slew-limit ratio change smoothly per sample
    current_ratio_ += (target_ratio - current_ratio_) * 0.002;

    // Guard cursor bounds
    if (read_pos_ + 2.5 >= static_cast<double>(write_pos_)) {
      out_stereo[i * 2] = 0.0f;
      out_stereo[i * 2 + 1] = 0.0f;
      ++underruns_;
      continue;
    }

    float l = read_hermite(0, read_pos_);
    float r = read_hermite(1, read_pos_);
    read_pos_ += current_ratio_;

    if (crossfading_) {
      if (fade_samples_left_ > 0 && fade_old_pos_ + 2.5 < static_cast<double>(write_pos_)) {
        float ol = read_hermite(0, fade_old_pos_);
        float or_ = read_hermite(1, fade_old_pos_);
        fade_old_pos_ += current_ratio_;
        float t = 1.0f - static_cast<float>(fade_samples_left_) / static_cast<float>(fade_total_samples_);
        float w_new = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * t);
        float w_old = 1.0f - w_new;
        l = ol * w_old + l * w_new;
        r = or_ * w_old + r * w_new;
        --fade_samples_left_;
      } else {
        crossfading_ = false;
      }
    }

    if (pure_bypass && std::abs(smoothed_gain_ - 1.0f) < 1e-4f) {
      smoothed_gain_ = 1.0f;
      out_stereo[i * 2] = l;
      out_stereo[i * 2 + 1] = r;
      continue;
    }

    if (cfg.channel_mode == ChannelMode::MonoSum) {
      l = r = 0.5f * (l + r);
    } else if (cfg.channel_mode == ChannelMode::LeftOnly) {
      r = l;
    } else if (cfg.channel_mode == ChannelMode::RightOnly) {
      l = r;
    }

    if (apply_eq) {
      if (mono_mix > 0.0f) {
        float c = 0.5f * (l + r);
        l = l * stereo_keep + c * mono_mix;
        r = r * stereo_keep + c * mono_mix;
      }
      l = eq_l_.process(l);
      r = eq_r_.process(r);
    }

    smoothed_gain_ += (target_gain - smoothed_gain_) * 0.008f;
    l *= smoothed_gain_;
    r *= smoothed_gain_;

    if (cfg.soft_limiter) {
      l = soft_saturate(l);
      r = soft_saturate(r);
    }

    out_stereo[i * 2] = l;
    out_stereo[i * 2 + 1] = r;
  }
  return true;
}

// -------------------------------------------------------- AcousticCalibrator

std::vector<float> AcousticCalibrator::generate_probe(uint32_t sample_rate,
                                                      double duration_s,
                                                      double f0_hz,
                                                      double f1_hz) {
  size_t n = std::max<size_t>(256, static_cast<size_t>(sample_rate * duration_s));
  std::vector<float> probe(n, 0.0f);
  double k = std::log(f1_hz / f0_hz) / duration_s;
  for (size_t i = 0; i < n; ++i) {
    double t = static_cast<double>(i) / static_cast<double>(sample_rate);
    double phase = 2.0 * kPi * f0_hz * (std::exp(k * t) - 1.0) / k;
    double win = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n - 1)));
    probe[i] = static_cast<float>(0.65 * win * std::sin(phase));
  }
  return probe;
}

namespace {
void fft_radix2(std::vector<double>& re, std::vector<double>& im, bool inverse) {
  const size_t n = re.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    double ang = 2.0 * kPi / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
    double wlen_re = std::cos(ang);
    double wlen_im = std::sin(ang);
    for (size_t i = 0; i < n; i += len) {
      double w_re = 1.0, w_im = 0.0;
      const size_t half = len >> 1;
      for (size_t j = 0; j < half; ++j) {
        size_t u = i + j;
        size_t v = u + half;
        double t_re = re[v] * w_re - im[v] * w_im;
        double t_im = re[v] * w_im + im[v] * w_re;
        re[v] = re[u] - t_re;
        im[v] = im[u] - t_im;
        re[u] += t_re;
        im[u] += t_im;
        double next_w_re = w_re * wlen_re - w_im * wlen_im;
        w_im = w_re * wlen_im + w_im * wlen_re;
        w_re = next_w_re;
      }
    }
  }
  if (inverse) {
    const double inv_n = 1.0 / static_cast<double>(n);
    for (size_t i = 0; i < n; ++i) {
      re[i] *= inv_n;
      im[i] *= inv_n;
    }
  }
}
}  // namespace

CalibrationResult AcousticCalibrator::measure_delay(const std::vector<float>& probe,
                                                    const std::vector<float>& recorded,
                                                    uint32_t sample_rate,
                                                    double max_delay_ms,
                                                    double min_correlation) {
  CalibrationResult res;
  if (probe.empty() || recorded.size() < probe.size() || sample_rate == 0) {
    res.message = "Recording buffer is shorter than calibration probe.";
    return res;
  }

  double probe_energy = 0.0;
  for (float s : probe) probe_energy += static_cast<double>(s) * static_cast<double>(s);
  if (probe_energy < 1e-9) {
    res.message = "Calibration probe has zero energy.";
    return res;
  }

  double max_rec_amp = 0.0;
  for (float s : recorded) max_rec_amp = std::max(max_rec_amp, static_cast<double>(std::abs(s)));
  if (max_rec_amp < 1e-5) {
    res.message = "Microphone captured silence (zero or near-zero signal).";
    return res;
  }

  size_t max_lag = std::min(recorded.size() - probe.size(),
                            static_cast<size_t>(sample_rate * max_delay_ms / 1000.0));

  // Prefix-sum of squared recorded signal for O(1) window energy normalization
  std::vector<double> rec_sq(recorded.size() + 1, 0.0);
  for (size_t i = 0; i < recorded.size(); ++i) {
    double v = static_cast<double>(recorded[i]);
    rec_sq[i + 1] = rec_sq[i] + v * v;
  }

  const size_t p_len = probe.size();
  const size_t r_len = recorded.size();
  // O(N log N) linear cross-correlation via FFT:
  // Reversing probe gives convolution(recorded, rev(probe))[lag + p_len - 1] = sum_j probe[j] * recorded[lag + j].
  size_t fft_n = 1;
  while (fft_n < r_len + p_len) fft_n <<= 1;

  std::vector<double> a_re(fft_n, 0.0), a_im(fft_n, 0.0);
  std::vector<double> b_re(fft_n, 0.0), b_im(fft_n, 0.0);
  for (size_t i = 0; i < r_len; ++i) a_re[i] = static_cast<double>(recorded[i]);
  for (size_t j = 0; j < p_len; ++j) b_re[p_len - 1 - j] = static_cast<double>(probe[j]);

  fft_radix2(a_re, a_im, false);
  fft_radix2(b_re, b_im, false);
  for (size_t i = 0; i < fft_n; ++i) {
    double re = a_re[i] * b_re[i] - a_im[i] * b_im[i];
    double im = a_re[i] * b_im[i] + a_im[i] * b_re[i];
    a_re[i] = re;
    a_im[i] = im;
  }
  fft_radix2(a_re, a_im, true);

  double best_corr = -1.0;
  size_t best_lag = 0;
  for (size_t lag = 0; lag <= max_lag; ++lag) {
    double win_energy = rec_sq[lag + p_len] - rec_sq[lag];
    if (win_energy < 1e-9) continue;

    double dot = a_re[lag + p_len - 1];
    double ncc = dot / std::sqrt(probe_energy * win_energy);
    if (ncc > best_corr) {
      best_corr = ncc;
      best_lag = lag;
    }
  }

  res.peak_correlation = std::max(0.0, best_corr);
  res.delay_ms = (static_cast<double>(best_lag) * 1000.0) / static_cast<double>(sample_rate);
  if (best_corr >= min_correlation) {
    res.valid = true;
    res.message = "Acoustic delay measured via FFT normalized cross-correlation.";
  } else {
    res.valid = false;
    res.message = "Correlation too weak; ensure microphone can hear speaker or calibrate manually.";
  }
  return res;
}

// --------------------------------------------------------------- FftAnalyzer

FftAnalyzer::FftAnalyzer() {
  for (int i = 0; i < kFftSize; ++i) {
    hann_[i] = 0.5f * (1.0f - static_cast<float>(std::cos(2.0 * kPi * i / (kFftSize - 1))));
  }
}

void FftAnalyzer::push_stereo(const float* interleaved_stereo, size_t frames, bool is_silent) {
  if (is_silent || !interleaved_stereo || frames == 0) {
    peak_l *= 0.85f;
    peak_r *= 0.85f;
    return;
  }
  float max_l = 0.0f, max_r = 0.0f;
  size_t step = std::max<size_t>(1, frames / 256);
  for (size_t i = 0; i < frames; i += step) {
    float l = sanitize(interleaved_stereo[i * 2]);
    float r = sanitize(interleaved_stereo[i * 2 + 1]);
    max_l = std::max(max_l, std::abs(l));
    max_r = std::max(max_r, std::abs(r));
    ring_l_[write_pos_] = l;
    ring_r_[write_pos_] = r;
    write_pos_ = (write_pos_ + 1) & (kFftSize - 1);
  }
  peak_l = std::max(max_l, peak_l * 0.80f);
  peak_r = std::max(max_r, peak_r * 0.80f);
  if (max_l + max_r > 0.001f) {
    last_audio_ms_ = -1.0;  // flagged to update on next update(now_ms)
  }
}

void FftAnalyzer::update(double now_ms) {
  if (last_audio_ms_ == -1.0) last_audio_ms_ = now_ms;
  bool active = (now_ms - last_audio_ms_) < 450.0 && (peak_l + peak_r > 0.0005f);
  is_receiving_audio = active;

  if (!active) {
    for (int b = 0; b < kSpectrumBins; ++b) spectrum[b] *= 0.80f;
    for (int i = 0; i < 256; ++i) { wave_l[i] *= 0.80f; wave_r[i] *= 0.80f; }
    sub_bass *= 0.80f;
    low_mid *= 0.80f;
    vocal_mid *= 0.80f;
    high_treble *= 0.80f;
    beat_pulse *= 0.80f;
    return;
  }

  int rp = write_pos_;
  for (int i = 0; i < kFftSize; ++i) {
    int idx = (rp + i) & (kFftSize - 1);
    float mono = 0.5f * (ring_l_[idx] + ring_r_[idx]);
    fft_re_[i] = mono * hann_[i];
    fft_im_[i] = 0.0f;
    if ((i & 1) == 0) {
      int w = i >> 1;
      wave_l[w] = wave_l[w] * 0.45f + ring_l_[idx] * 0.55f;
      wave_r[w] = wave_r[w] * 0.45f + ring_r_[idx] * 0.55f;
    }
  }

  radix2_fft(fft_re_, fft_im_, kFftSize);

  for (int b = 0; b < kSpectrumBins; ++b) {
    double t0 = std::pow(b / 64.0, 1.85);
    double t1 = std::pow((b + 1) / 64.0, 1.85);
    int i0 = std::max(1, static_cast<int>(t0 * 220.0));
    int i1 = std::max(i0 + 1, std::min(255, static_cast<int>(t1 * 220.0) + 1));
    float sum = 0.0f;
    for (int k = i0; k < i1; ++k) {
      sum += std::sqrt(fft_re_[k] * fft_re_[k] + fft_im_[k] * fft_im_[k]);
    }
    float avg = sum / static_cast<float>(std::max(1, i1 - i0));
    float boost = (1.1f + b * 0.085f) * 0.065f;
    float target = std::min(1.5f, avg * boost);
    if (target > spectrum[b]) spectrum[b] = spectrum[b] * 0.42f + target * 0.58f;
    else spectrum[b] = spectrum[b] * 0.84f + target * 0.16f;
  }

  float sb = 0.0f, lm = 0.0f, vm = 0.0f, ht = 0.0f;
  for (int i = 0; i < 7; ++i) sb += spectrum[i];
  for (int i = 7; i < 18; ++i) lm += spectrum[i];
  for (int i = 18; i < 40; ++i) vm += spectrum[i];
  for (int i = 40; i < 64; ++i) ht += spectrum[i];
  sub_bass = sub_bass * 0.55f + (sb / 7.0f) * 0.45f;
  low_mid = low_mid * 0.65f + (lm / 11.0f) * 0.35f;
  vocal_mid = vocal_mid * 0.65f + (vm / 22.0f) * 0.35f;
  high_treble = high_treble * 0.65f + (ht / 24.0f) * 0.35f;

  float instant_bass = sub_bass * 1.15f + low_mid * 0.45f;
  avg_bass_energy_ = avg_bass_energy_ * 0.94f + instant_bass * 0.06f;
  beat_pulse *= 0.86f;

  double dt_beat = now_ms - last_beat_ms_;
  if (instant_bass > std::max(0.08f, avg_bass_energy_ * 1.28f) && dt_beat > 195.0) {
    beat_pulse = 1.0f;
    ++beat_count;
    if (dt_beat > 260.0 && dt_beat < 1200.0) {
      float inst_bpm = static_cast<float>(60000.0 / dt_beat);
      estimated_bpm = (estimated_bpm <= 0.0f) ? inst_bpm : (estimated_bpm * 0.82f + inst_bpm * 0.18f);
    }
    last_beat_ms_ = now_ms;
  }
}

void FftAnalyzer::radix2_fft(float* re, float* im, int n) {
  int j = 0;
  for (int i = 0; i < n - 1; ++i) {
    if (i < j) {
      std::swap(re[i], re[j]);
      std::swap(im[i], im[j]);
    }
    int k = n >> 1;
    while (k <= j) { j -= k; k >>= 1; }
    j += k;
  }
  for (int len = 2; len <= n; len <<= 1) {
    int half = len >> 1;
    double ang = -2.0 * kPi / len;
    float w_mul_r = static_cast<float>(std::cos(ang));
    float w_mul_i = static_cast<float>(std::sin(ang));
    for (int i = 0; i < n; i += len) {
      float wr = 1.0f, wi = 0.0f;
      for (int k = 0; k < half; ++k) {
        int u = i + k;
        int v = u + half;
        float tr = wr * re[v] - wi * im[v];
        float ti = wr * im[v] + wi * re[v];
        re[v] = re[u] - tr;
        im[v] = im[u] - ti;
        re[u] += tr;
        im[u] += ti;
        float next_wr = wr * w_mul_r - wi * w_mul_i;
        wi = wr * w_mul_i + wi * w_mul_r;
        wr = next_wr;
      }
    }
  }
}

// ---------------------------------------------------------- YinPitchDetector

YinPitchDetector::YinPitchDetector(uint32_t sample_rate, size_t window_size)
    : sample_rate_(std::max<uint32_t>(8000, sample_rate)),
      window_size_(std::max<size_t>(512, window_size)),
      diff_(window_size_, 0.0),
      cmndf_(window_size_, 1.0) {}

void YinPitchDetector::set_sample_rate(uint32_t sample_rate) {
  sample_rate_ = std::max<uint32_t>(8000, sample_rate);
}

PitchEstimate YinPitchDetector::detect(const float* mono_samples, size_t count) const {
  PitchEstimate est;
  est.note_name = "--";
  if (!mono_samples || count < 512) return est;

  size_t n = std::min(count, window_size_);
  double energy = 0.0;
  for (size_t i = 0; i < n; ++i) {
    double s = mono_samples[i];
    energy += s * s;
  }
  est.rms_level = static_cast<float>(std::sqrt(energy / static_cast<double>(n)));
  if (est.rms_level < 0.008f) return est;

  size_t half = n / 2;
  size_t min_lag = std::max<size_t>(2, sample_rate_ / 1100);  // ~1100 Hz max vocal
  size_t max_lag = std::min(half - 1, static_cast<size_t>(sample_rate_ / 65));  // ~65 Hz min
  if (min_lag >= max_lag) return est;

  if (diff_.size() <= max_lag) {
    diff_.assign(max_lag + 1, 0.0);
    cmndf_.assign(max_lag + 1, 1.0);
  }
  for (size_t tau = 1; tau <= max_lag; ++tau) {
    double sum = 0.0;
    for (size_t i = 0; i < half; ++i) {
      double d = static_cast<double>(mono_samples[i]) - static_cast<double>(mono_samples[i + tau]);
      sum += d * d;
    }
    diff_[tau] = sum;
  }

  cmndf_[0] = 1.0;
  double running_sum = 0.0;
  for (size_t tau = 1; tau <= max_lag; ++tau) {
    running_sum += diff_[tau];
    cmndf_[tau] = (running_sum > 1e-12) ? (diff_[tau] * static_cast<double>(tau) / running_sum) : 1.0;
  }

  constexpr double kThreshold = 0.15;
  size_t tau_found = 0;
  for (size_t tau = min_lag; tau <= max_lag; ++tau) {
    if (cmndf_[tau] < kThreshold) {
      while (tau + 1 <= max_lag && cmndf_[tau + 1] < cmndf_[tau]) ++tau;
      tau_found = tau;
      break;
    }
  }
  if (tau_found == 0) {
    // Fallback to global minimum if close enough
    double best = 1.0;
    for (size_t tau = min_lag; tau <= max_lag; ++tau) {
      if (cmndf_[tau] < best) { best = cmndf_[tau]; tau_found = tau; }
    }
    if (best > 0.25 || tau_found == 0) return est;
  }

  double better_tau = static_cast<double>(tau_found);
  if (tau_found > 1 && tau_found + 1 <= max_lag) {
    double s0 = cmndf_[tau_found - 1];
    double s1 = cmndf_[tau_found];
    double s2 = cmndf_[tau_found + 1];
    double denom = 2.0 * (2.0 * s1 - s2 - s0);
    if (std::abs(denom) > 1e-12) {
      better_tau += (s2 - s0) / denom;
    }
  }

  double freq = static_cast<double>(sample_rate_) / std::max(1.0, better_tau);
  if (freq < 60.0 || freq > 1200.0) return est;

  static const char* kNotes[12] = {
      "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  double midi_exact = 69.0 + 12.0 * std::log2(freq / 440.0);
  int midi = static_cast<int>(std::llround(midi_exact));
  float cents = static_cast<float>((midi_exact - static_cast<double>(midi)) * 100.0);
  int note_idx = ((midi % 12) + 12) % 12;
  int octave = (midi / 12) - 1;

  est.voiced = true;
  est.frequency_hz = static_cast<float>(freq);
  est.midi_note = midi;
  est.cents_off = cents;
  est.confidence = static_cast<float>(std::clamp(1.0 - cmndf_[tau_found], 0.0, 1.0));
  est.note_name = std::string(kNotes[note_idx]) + std::to_string(octave);
  return est;
}

// -------------------------------------------------------- StereoPitchShifter

StereoPitchShifter::StereoPitchShifter()
    : buf_l_(kBufFrames, 0.0f), buf_r_(kBufFrames, 0.0f) {}

void StereoPitchShifter::reset() {
  std::fill(buf_l_.begin(), buf_l_.end(), 0.0f);
  std::fill(buf_r_.begin(), buf_r_.end(), 0.0f);
  write_pos_ = 0;
  phase_ = 0.0;
}

float StereoPitchShifter::read_interp(size_t ch, double delay_samples) const {
  const auto& buf = (ch == 0) ? buf_l_ : buf_r_;
  constexpr size_t mask = kBufFrames - 1;
  double pos = static_cast<double>(write_pos_) - delay_samples;
  int64_t i0 = static_cast<int64_t>(std::floor(pos));
  float frac = static_cast<float>(pos - static_cast<double>(i0));
  size_t a = static_cast<size_t>(i0) & mask;
  size_t b = static_cast<size_t>(i0 + 1) & mask;
  return buf[a] * (1.0f - frac) + buf[b] * frac;
}

void StereoPitchShifter::process(const float* in_stereo,
                                 float* out_stereo,
                                 size_t frames,
                                 double pitch_ratio) {
  if (!in_stereo || !out_stereo || frames == 0) return;
  pitch_ratio = std::clamp(pitch_ratio, 0.4, 2.5);
  const bool bypass = std::abs(pitch_ratio - 1.0) < 1e-4;
  constexpr size_t mask = kBufFrames - 1;
  const double win = static_cast<double>(kWindowFrames);
  const double dp = std::abs(1.0 - pitch_ratio) / win;

  for (size_t i = 0; i < frames; ++i) {
    float in_l = sanitize(in_stereo[i * 2]);
    float in_r = sanitize(in_stereo[i * 2 + 1]);
    buf_l_[write_pos_ & mask] = in_l;
    buf_r_[write_pos_ & mask] = in_r;

    if (bypass) {
      out_stereo[i * 2] = in_l;
      out_stereo[i * 2 + 1] = in_r;
      ++write_pos_;
      continue;
    }

    double p1 = phase_;
    double p2 = phase_ + 0.5;
    if (p2 >= 1.0) p2 -= 1.0;

    // For pitch_ratio > 1 (pitch up): delay sweeps down from win -> 0 as p goes 0 -> 1.
    // For pitch_ratio < 1 (pitch down): delay sweeps up from 0 -> win as p goes 0 -> 1.
    double d1 = (pitch_ratio > 1.0) ? ((1.0 - p1) * win) : (p1 * win);
    double d2 = (pitch_ratio > 1.0) ? ((1.0 - p2) * win) : (p2 * win);
    // Keep safe minimum 2-sample offset from write cursor
    d1 += 2.0;
    d2 += 2.0;

    float w1 = 0.5f * (1.0f - static_cast<float>(std::cos(2.0 * kPi * p1)));
    float w2 = 0.5f * (1.0f - static_cast<float>(std::cos(2.0 * kPi * p2)));

    float l = read_interp(0, d1) * w1 + read_interp(0, d2) * w2;
    float r = read_interp(1, d1) * w1 + read_interp(1, d2) * w2;

    out_stereo[i * 2] = l;
    out_stereo[i * 2 + 1] = r;

    ++write_pos_;
    phase_ += dp;
    if (phase_ >= 1.0) phase_ -= 1.0;
  }
}

// -------------------------------------------------------------- MicProcessor

float MicProcessor::Comb::process(float in) {
  if (buf.empty()) return 0.0f;
  float out = buf[idx];
  filter_store = out * (1.0f - damp) + filter_store * damp;
  filter_store = sanitize(filter_store);
  buf[idx] = sanitize(in + filter_store * feedback);
  idx = (idx + 1) % buf.size();
  return out;
}

float MicProcessor::Allpass::process(float in) {
  if (buf.empty()) return in;
  float bufout = buf[idx];
  float out = -in + bufout;
  buf[idx] = sanitize(in + bufout * feedback);
  idx = (idx + 1) % buf.size();
  return out;
}

void MicProcessor::init(uint32_t sample_rate) {
  sample_rate_ = std::max<uint32_t>(8000, sample_rate);
  double scale = static_cast<double>(sample_rate_) / 44100.0;
  const int comb_tunings_l[4] = {1116, 1188, 1277, 1356};
  const int comb_tunings_r[4] = {1139, 1211, 1300, 1379};
  const int ap_tunings_l[2] = {556, 441};
  const int ap_tunings_r[2] = {579, 464};

  for (int i = 0; i < 4; ++i) {
    combs_l_[i].buf.assign(std::max(16, static_cast<int>(comb_tunings_l[i] * scale)), 0.0f);
    combs_l_[i].idx = 0;
    combs_l_[i].filter_store = 0.0f;
    combs_r_[i].buf.assign(std::max(16, static_cast<int>(comb_tunings_r[i] * scale)), 0.0f);
    combs_r_[i].idx = 0;
    combs_r_[i].filter_store = 0.0f;
  }
  for (int i = 0; i < 2; ++i) {
    ap_l_[i].buf.assign(std::max(16, static_cast<int>(ap_tunings_l[i] * scale)), 0.0f);
    ap_l_[i].idx = 0;
    ap_r_[i].buf.assign(std::max(16, static_cast<int>(ap_tunings_r[i] * scale)), 0.0f);
    ap_r_[i].idx = 0;
  }
  predelay_.assign(std::max<size_t>(16, sample_rate_ / 10), 0.0f);
  predelay_idx_ = 0;
  set_mode(mode_);
}

void MicProcessor::set_mode(MicFxMode mode) {
  mode_ = mode;
  float fb = 0.78f;
  float damp = 0.25f;
  if (mode == MicFxMode::Arena) {
    fb = 0.87f;
    damp = 0.18f;
  } else if (mode == MicFxMode::Echo) {
    fb = 0.82f;
    damp = 0.35f;
  } else if (mode == MicFxMode::Clean) {
    fb = 0.0f;
    damp = 0.5f;
  }
  for (int i = 0; i < 4; ++i) {
    combs_l_[i].feedback = fb;
    combs_l_[i].damp = damp;
    combs_r_[i].feedback = fb;
    combs_r_[i].damp = damp;
  }
}

void MicProcessor::set_gain(float gain) {
  gain_ = std::clamp(gain, 0.0f, 2.5f);
}

void MicProcessor::set_reverb_mix(float mix) {
  reverb_mix_ = std::clamp(mix, 0.0f, 1.0f);
}

void MicProcessor::set_noise_gate(float thresh) {
  gate_thresh_ = std::clamp(thresh, 0.0f, 0.2f);
}

void MicProcessor::process(const float* mono_in, float* stereo_out, size_t frames) {
  if (!mono_in || !stereo_out || frames == 0) return;
  if (predelay_.empty()) init(sample_rate_);

  const size_t predelay_samples =
      (mode_ == MicFxMode::Echo) ? (predelay_.size() - 1)
      : (mode_ == MicFxMode::Arena) ? std::min(predelay_.size() - 1, static_cast<size_t>(sample_rate_ * 0.035))
      : std::min(predelay_.size() - 1, static_cast<size_t>(sample_rate_ * 0.012));

  for (size_t i = 0; i < frames; ++i) {
    float raw = sanitize(mono_in[i]) * gain_;
    float abs_s = std::abs(raw);
    gate_env_ = gate_env_ * 0.995f + abs_s * 0.005f;
    float gate_gain = (gate_thresh_ <= 0.0f || gate_env_ >= gate_thresh_)
                          ? 1.0f
                          : std::clamp(gate_env_ / gate_thresh_, 0.0f, 1.0f);
    float dry = raw * gate_gain;

    if (mode_ == MicFxMode::Clean || reverb_mix_ <= 0.001f) {
      stereo_out[i * 2] = dry;
      stereo_out[i * 2 + 1] = dry;
      continue;
    }

    size_t read_idx = (predelay_idx_ + predelay_.size() - predelay_samples) % predelay_.size();
    float delayed = predelay_[read_idx];
    predelay_[predelay_idx_] = dry;
    predelay_idx_ = (predelay_idx_ + 1) % predelay_.size();

    float wet_l = 0.0f, wet_r = 0.0f;
    for (int c = 0; c < 4; ++c) {
      wet_l += combs_l_[c].process(delayed * 0.25f);
      wet_r += combs_r_[c].process(delayed * 0.25f);
    }
    for (int a = 0; a < 2; ++a) {
      wet_l = ap_l_[a].process(wet_l);
      wet_r = ap_r_[a].process(wet_r);
    }

    float wet_gain = reverb_mix_ * 0.45f;
    float dry_gain = 1.0f - reverb_mix_ * 0.25f;
    stereo_out[i * 2] = dry * dry_gain + wet_l * wet_gain;
    stereo_out[i * 2 + 1] = dry * dry_gain + wet_r * wet_gain;
  }
}

}  // namespace studio::audio
