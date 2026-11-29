#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace studio::audio {

enum class ClarityPreset {
  Off = 0,
  BalancedVocal = 1,
  ExtraCrisp = 2
};

enum class ChannelMode {
  Stereo = 0,
  MonoSum = 1,
  LeftOnly = 2,
  RightOnly = 3
};

struct SpeakerDspConfig {
  // Natural sound quality by default: all processing OFF, unity gain, stereo preserved.
  bool bypass = true;
  float volume = 1.0f;
  bool muted = false;
  ChannelMode channel_mode = ChannelMode::Stereo;
  ClarityPreset clarity = ClarityPreset::Off;
  float clarity_mono_blend = 0.0f;  // 0.0 .. 0.65 (only applied if !bypass && clarity != Off)
  bool soft_limiter = false;        // OFF by default
};

// Denormal-safe, NaN-safe biquad filter.
class BiquadFilter {
 public:
  void configure_peaking(double sample_rate, double center_freq, double gain_db, double q);
  void configure_lowpass(double sample_rate, double cutoff_freq, double q = 0.70710678);
  void configure_highpass(double sample_rate, double cutoff_freq, double q = 0.70710678);
  void reset();
  float process(float in);

 private:
  float b0_ = 1.0f, b1_ = 0.0f, b2_ = 0.0f, a1_ = 0.0f, a2_ = 0.0f;
  float x1_ = 0.0f, x2_ = 0.0f, y1_ = 0.0f, y2_ = 0.0f;
};

// Tracks a single hardware endpoint's IAudioClock (position, frequency, QPC ns).
// Estimates true hardware sample clock rate relative to QPC monotonic clock,
// independent of WASAPI queue padding.
class AudioClockTracker {
 public:
  void reset(double nominal_sample_rate);
  void push_sample(uint64_t device_pos, uint64_t clock_freq, uint64_t qpc_ns);

  bool is_locked() const { return sample_count_ >= 4 && clock_freq_ > 0; }
  double nominal_rate() const { return nominal_rate_; }
  double measured_rate() const { return measured_rate_; }
  double drift_ppm() const { return drift_ppm_; }
  uint64_t clock_frequency() const { return clock_freq_; }

  // Total stream frames rendered/captured since stream start (in nominal rate units
  // when clock_freq != nominal_rate, converted accurately via pos * nominal / freq).
  double current_stream_frames(uint64_t qpc_ns) const;

 private:
  double nominal_rate_ = 48000.0;
  double measured_rate_ = 48000.0;
  double drift_ppm_ = 0.0;
  uint64_t clock_freq_ = 0;

  bool has_anchor_ = false;
  uint64_t anchor_pos_ = 0;
  uint64_t anchor_qpc_ns_ = 0;
  uint64_t last_pos_ = 0;
  uint64_t last_qpc_ns_ = 0;
  double last_stream_frames_ = 0.0;
  uint64_t sample_count_ = 0;
};

// Explicitly separates all timing components required for honest calibration.
struct LatencyBreakdown {
  double clock_drift_ppm = 0.0;           // Measured hardware crystal mismatch (ppm)
  double endpoint_latency_ms = 0.0;       // WASAPI IAudioClient::GetStreamLatency()
  double hardware_latency_ms = -1.0;      // Live hardware queue padding/buffer ms (-1 if unknown)
  double bluetooth_latency_ms = 0.0;      // User-entered or estimated wireless delay (0 until set)
  std::string bt_latency_source = "none"; // "none", "user", "estimated", "measured"
  double user_offset_ms = 0.0;            // Manual user fine-tuning (-500..+500 ms)
  bool measured_delay_valid = false;      // True only when acoustically measured via ref/target
  double measured_relative_delay_ms = 0.0;
  std::string measured_reference_id;

  double total_pipeline_ms() const {
    return endpoint_latency_ms + bluetooth_latency_ms;
  }
};

// Continuous PI feedback controller maintaining clock-locked phase alignment.
// Adjusts ASRC ratio smoothly without frame drops or packet-level jumps.
class ClockSyncController {
 public:
  void reset(double target_delay_frames);
  void set_target_delay_frames(double target_delay_frames);

  // Returns smoothed resampling ratio (input_frames per output_frame) to feed
  // into ContinuousResampler.
  // - nominal_ratio = input_sr / output_sr
  // - clock_skew_ratio = primary_measured_rate / secondary_measured_rate (nominal-normalized)
  // - buffered_frames = current unread frames in ContinuousResampler
  double update(double dt_s,
                double nominal_ratio,
                double clock_skew_ratio,
                double buffered_frames);

  double phase_error_frames() const { return last_phase_error_; }
  double current_ratio() const { return current_ratio_; }

 private:
  double target_delay_frames_ = 960.0;
  double integral_ = 0.0;
  double last_phase_error_ = 0.0;
  double current_ratio_ = 1.0;
  bool initialized_ = false;
};

// Continuous phase-accumulator ring buffer + 4-point Cubic Hermite ASRC.
// Read position advances smoothly across packet boundaries; never resets per packet.
class ContinuousResampler {
 public:
  explicit ContinuousResampler(size_t capacity_frames = 262144);  // ~5.4s @ 48kHz

  void reset(double sample_rate_out);
  void push(const float* interleaved_stereo, size_t frames);
  void push_silence(size_t frames);

  // Number of unread input frames ahead of the fractional read cursor.
  double buffered_frames() const;
  uint64_t total_written() const { return write_pos_; }
  double read_cursor() const { return read_pos_; }

  // Advances read cursor forward/backward during initial prime or catastrophic recovery
  // using a short crossfade rather than hard-skipping.
  void seek_buffered_delay(double desired_delay_frames);

  // Renders `out_frames` of stereo float audio at `target_ratio` (input frames per
  // output frame), applying optional SpeakerDspConfig.
  // Returns true if audio was rendered normally, false if an underrun occurred.
  bool render(float* out_stereo,
              size_t out_frames,
              double target_ratio,
              const SpeakerDspConfig& cfg);

  uint64_t underrun_count() const { return underruns_; }
  uint64_t recovery_count() const { return recoveries_; }
  double smoothed_ratio() const { return current_ratio_; }

 private:
  float read_hermite(size_t ch, double pos) const;
  void update_clarity_filters(double sample_rate, ClarityPreset preset);

  std::vector<float> ring_l_;
  std::vector<float> ring_r_;
  size_t capacity_mask_ = 0;
  size_t capacity_ = 0;

  uint64_t write_pos_ = 0;
  double read_pos_ = 0.0;
  double current_ratio_ = 1.0;
  double sample_rate_out_ = 48000.0;

  float smoothed_gain_ = 1.0f;
  ClarityPreset last_preset_ = ClarityPreset::Off;
  BiquadFilter eq_l_;
  BiquadFilter eq_r_;

  // Crossfade state for click-free catastrophic stall recovery
  bool crossfading_ = false;
  double fade_old_pos_ = 0.0;
  size_t fade_samples_left_ = 0;
  size_t fade_total_samples_ = 240;  // 5 ms @ 48 kHz

  uint64_t underruns_ = 0;
  uint64_t recoveries_ = 0;
};

// Optional microphone/loopback acoustic latency calibration using a known
// deterministic log-chirp probe and normalized cross-correlation.
struct CalibrationResult {
  bool valid = false;
  double delay_ms = 0.0;
  double peak_correlation = 0.0;
  std::string message;
};

class AcousticCalibrator {
 public:
  // Generates a deterministic Hann-windowed exponential chirp probe (mono float).
  static std::vector<float> generate_probe(uint32_t sample_rate,
                                           double duration_s = 0.35,
                                           double f0_hz = 220.0,
                                           double f1_hz = 4400.0);

  // Measures delay of `probe` inside `recorded` via normalized cross-correlation
  // up to `max_delay_ms`. Returns CalibrationResult with valid=true when
  // peak_correlation >= min_correlation.
  static CalibrationResult measure_delay(const std::vector<float>& probe,
                                         const std::vector<float>& recorded,
                                         uint32_t sample_rate,
                                         double max_delay_ms = 500.0,
                                         double min_correlation = 0.35);
};

// 512-point Radix-2 FFT + perceptual 64-bar spectrum + spectral flux beat detector.
class FftAnalyzer {
 public:
  static constexpr int kFftSize = 512;
  static constexpr int kSpectrumBins = 64;

  FftAnalyzer();
  void push_stereo(const float* interleaved_stereo, size_t frames, bool is_silent);
  void update(double now_ms);

  float spectrum[kSpectrumBins]{};
  float wave_l[256]{};
  float wave_r[256]{};
  float sub_bass = 0.0f;
  float low_mid = 0.0f;
  float vocal_mid = 0.0f;
  float high_treble = 0.0f;
  float beat_pulse = 0.0f;
  int beat_count = 0;
  float estimated_bpm = 0.0f;
  float peak_l = 0.0f;
  float peak_r = 0.0f;
  bool is_receiving_audio = false;

 private:
  static void radix2_fft(float* re, float* im, int n);

  float ring_l_[kFftSize]{};
  float ring_r_[kFftSize]{};
  float hann_[kFftSize]{};
  float fft_re_[kFftSize]{};
  float fft_im_[kFftSize]{};
  int write_pos_ = 0;
  double last_audio_ms_ = -10000.0;
  double last_beat_ms_ = 0.0;
  float avg_bass_energy_ = 0.05f;
};

// YIN fundamental frequency detector for karaoke vocal pitch feedback.
struct PitchEstimate {
  bool voiced = false;
  float frequency_hz = 0.0f;
  int midi_note = 0;
  float cents_off = 0.0f;
  float confidence = 0.0f;
  float rms_level = 0.0f;
  std::string note_name;  // e.g. "A4", "--" when unvoiced
};

class YinPitchDetector {
 public:
  explicit YinPitchDetector(uint32_t sample_rate = 48000, size_t window_size = 2048);
  void set_sample_rate(uint32_t sample_rate);
  PitchEstimate detect(const float* mono_samples, size_t count) const;

 private:
  uint32_t sample_rate_ = 48000;
  size_t window_size_ = 2048;
  mutable std::vector<double> diff_;
  mutable std::vector<double> cmndf_;
};

// Real-time stereo dual-grain Hann-windowed pitch shifter with zero heap
// allocations inside process(). Keeps output frame count == input frame count
// so song duration is completely independent of pitch adjustment.
class StereoPitchShifter {
 public:
  static constexpr size_t kBufFrames = 4096;  // power of 2
  static constexpr size_t kWindowFrames = 2048;

  StereoPitchShifter();
  void reset();
  void process(const float* in_stereo, float* out_stereo, size_t frames, double pitch_ratio);

 private:
  float read_interp(size_t ch, double delay_samples) const;

  std::vector<float> buf_l_;
  std::vector<float> buf_r_;
  size_t write_pos_ = 0;
  double phase_ = 0.0;
};

// Clean stereo Schroeder/Freeverb-inspired reverb for live microphone effects.
enum class MicFxMode {
  Clean = 0,
  Studio = 1,
  Arena = 2,
  Echo = 3
};

class MicProcessor {
 public:
  void init(uint32_t sample_rate);
  void set_mode(MicFxMode mode);
  void set_gain(float gain);          // 0.0 .. 2.0
  void set_reverb_mix(float mix);     // 0.0 .. 1.0
  void set_noise_gate(float thresh);  // 0.0 .. 0.1

  // Processes mono mic input into interleaved stereo float output.
  void process(const float* mono_in, float* stereo_out, size_t frames);

 private:
  struct Comb {
    std::vector<float> buf;
    size_t idx = 0;
    float filter_store = 0.0f;
    float feedback = 0.8f;
    float damp = 0.2f;
    float process(float in);
  };
  struct Allpass {
    std::vector<float> buf;
    size_t idx = 0;
    float feedback = 0.5f;
    float process(float in);
  };

  uint32_t sample_rate_ = 48000;
  MicFxMode mode_ = MicFxMode::Studio;
  float gain_ = 1.0f;
  float reverb_mix_ = 0.25f;
  float gate_thresh_ = 0.005f;
  float gate_env_ = 0.0f;

  Comb combs_l_[4];
  Comb combs_r_[4];
  Allpass ap_l_[2];
  Allpass ap_r_[2];
  std::vector<float> predelay_;
  size_t predelay_idx_ = 0;
};

}  // namespace studio::audio
