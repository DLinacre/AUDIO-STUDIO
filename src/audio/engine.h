#pragma once

#include "dsp.h"
#include "formats.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace studio::audio {

enum class EngineMode {
  LoopbackMirror = 0,   // Captures primary WASAPI loopback and mirrors to secondary outputs
  StudioTransport = 1   // Plays unified Karaoke/Player transport to all selected outputs
};

enum class VocalMixMode {
  Original = 0,
  CentreVocalReduced = 1,
  GuideVocals = 2,
  InstrumentalMix = 3
};

enum class EndpointState {
  Standby = 0,
  Initializing = 1,
  Active = 2,
  Recovering = 3,
  Disconnected = 4,
  Error = 5
};

enum class CalibrationState {
  Idle = 0,
  PreparingMic = 1,
  Capturing = 2,
  Processing = 3,
  Measured = 4,
  Failed = 5,
  Cancelled = 6
};

enum class CalibrationPhase {
  Idle = 0,
  PreparingMic = 1,
  MeasuringReference = 2,
  MeasuringTarget = 3,
  Processing = 4,
  Completed = 5,
  Failed = 6,
  Cancelled = 7
};

const char* endpoint_state_name(EndpointState s);
const char* calibration_state_name(CalibrationState s);
const char* calibration_phase_name(CalibrationPhase p);

struct CalibrationStatus {
  CalibrationState state = CalibrationState::Idle;
  CalibrationPhase phase = CalibrationPhase::Idle;
  std::string reference_endpoint_id;
  std::string target_endpoint_id;
  std::string mic_device_id;
  bool mic_ready = false;
  bool valid = false;
  double delay_ms = 0.0;                 // signed: target_arrival_ms - reference_arrival_ms
  double reference_arrival_ms = 0.0;
  double target_arrival_ms = 0.0;
  double reference_correlation = 0.0;
  double target_correlation = 0.0;
  double peak_correlation = 0.0;
  std::string recommended_delay_endpoint_id;
  double recommended_delay_ms = 0.0;
  bool applied = false;
  bool can_undo = false;
  std::string message;
};

struct OutputEndpointConfig {
  std::string id;
  std::string name;
  bool is_primary = false;
  bool is_bluetooth = false;
  bool is_hands_free = false;
  bool is_connected = true;
  bool enabled = false;
  SpeakerDspConfig dsp;
  double bluetooth_latency_ms = 0.0;
  std::string bt_latency_source = "none";
  double user_offset_ms = 0.0;
  std::string bt_profile_label;
  std::string container_id;
  std::string aep_id;
  bool measured_delay_valid = false;
  double measured_relative_delay_ms = 0.0;
  std::string measured_reference_id;
};

struct OutputEndpointDiagnostics {
  std::string id;
  std::string name;
  bool is_primary = false;
  bool is_bluetooth = false;
  bool is_hands_free = false;
  bool is_connected = true;
  bool enabled = false;
  EndpointState state = EndpointState::Standby;
  AudioFormat format;
  uint64_t clock_frequency_hz = 0;
  double drift_ppm = 0.0;
  double buffer_depth_ms = 0.0;
  uint64_t underruns = 0;
  uint64_t overruns = 0;
  uint64_t dropped_frames = 0;
  uint64_t recovery_events = 0;
  double resampling_ratio = 1.0;
  float peak_left = 0.0f;
  float peak_right = 0.0f;
  LatencyBreakdown latency;
  SpeakerDspConfig dsp;
  std::string bt_profile_label;
  std::string container_id;
  std::string aep_id;
  std::string last_error;
};

struct EngineDiagnostics {
  EngineMode mode = EngineMode::LoopbackMirror;
  bool paused = false;
  uint32_t sample_rate = 48000;
  std::string primary_device_id;
  std::string primary_device_name;
  AudioFormat primary_format;
  double primary_drift_ppm = 0.0;
  double primary_latency_ms = 0.0;
  double cpu_usage_pct = 0.0;
  float peak_left = 0.0f;
  float peak_right = 0.0f;
  uint64_t total_capture_frames = 0;
  uint64_t engine_errors = 0;
  std::string last_engine_error;
  std::vector<OutputEndpointDiagnostics> endpoints;

  // Transport & Karaoke status
  bool transport_loaded = false;
  bool transport_playing = false;
  double transport_pos_ms = 0.0;
  double transport_duration_ms = 0.0;
  double playback_speed = 1.0;
  int pitch_semitones = 0;
  VocalMixMode vocal_mode = VocalMixMode::CentreVocalReduced;
  float vocal_mix_level = 0.0f;  // 0.0 = instrumental, 1.0 = original
  float master_volume = 1.0f;
  bool master_muted = false;

  // Mic & pitch
  bool mic_enabled = false;
  bool recording_active = false;
  uint64_t recording_dropped_frames = 0;
  std::string recording_path;
  PitchEstimate mic_pitch;

  // Spectrum
  bool receiving_audio = false;
  float sub_bass = 0.0f;
  float low_mid = 0.0f;
  float vocal_mid = 0.0f;
  float high_treble = 0.0f;
  float beat_pulse = 0.0f;
  float estimated_bpm = 0.0f;
  std::vector<float> spectrum;
};

// Decoded stereo float track buffer at engine sample rate.
struct DecodedTrack {
  std::string track_id;
  std::string title;
  uint32_t sample_rate = 48000;
  std::vector<float> original_stereo;      // interleaved L, R
  std::vector<float> instrumental_stereo;  // interleaved L, R (may be empty if unavailable)
  bool has_instrumental = false;

  size_t frame_count() const { return original_stereo.size() / 2; }
  double duration_ms() const {
    return sample_rate > 0 ? (static_cast<double>(frame_count()) * 1000.0 / sample_rate) : 0.0;
  }
};

// Loads WAV, MP3, or FLAC into interleaved stereo float, resampling to `target_sr`.
bool decode_audio_file(const std::string& path,
                       uint32_t target_sr,
                       std::vector<float>& out_stereo,
                       std::string* err_out = nullptr);

// Generates a built-in stereo test tone / sync chime directly inside the audio engine
// so multi-speaker phase alignment can be verified without external audio apps.
std::vector<float> generate_sync_test_chime(uint32_t sample_rate);

// Core portable AudioEngine: owns transport timeline, per-endpoint isolated resamplers,
// clock trackers, PI sync controllers, microphone FX/pitch, async WAV writer, and
// acoustic mic calibration.
class AudioEngine {
 public:
  AudioEngine();
  ~AudioEngine();

  // Mode, sample rate & pause (lock-free fast getters for audio threads)
  void set_mode(EngineMode mode);
  EngineMode mode() const;
  void set_paused(bool paused);
  bool is_paused() const;
  uint32_t engine_sample_rate() const;

  // Endpoint configuration
  void set_follow_windows_default(bool follow);
  bool follow_windows_default() const;
  void set_primary_device(const std::string& id);
  std::string selected_primary_device() const;
  void upsert_endpoint_config(const OutputEndpointConfig& cfg);
  std::vector<OutputEndpointConfig> get_endpoint_configs() const;
  void remove_endpoint(const std::string& id);

  // Studio Transport & Karaoke controls (one authoritative clock!)
  bool load_track(const std::string& track_id,
                  const std::string& title,
                  const std::string& original_path,
                  const std::string& instrumental_path = "");
  void unload_track();
  void transport_play();
  void transport_pause();
  void transport_seek_ms(double pos_ms);
  void set_playback_speed(double speed);
  void set_pitch_semitones(int semitones);
  void set_vocal_mix(VocalMixMode mode, float mix_level);
  void set_master_volume(float vol, bool muted);
  void trigger_sync_test_tone();
  void trigger_calibration_probe();

  // Real microphone-based Reference-vs-Target acoustic calibration workflow
  bool start_calibration(const std::string& reference_endpoint_id,
                         const std::string& target_endpoint_id,
                         const std::string& mic_device_id = "",
                         std::string* err_out = nullptr);
  // Called by mic capture backend ONLY after the requested mic stream is opened & running.
  void confirm_calibration_mic_ready(const std::string& actual_mic_id,
                                     bool ok,
                                     const std::string& err_msg = "");
  bool apply_calibration(std::string* err_out = nullptr);
  bool undo_calibration(std::string* err_out = nullptr);
  void cancel_calibration();
  CalibrationStatus get_calibration_status() const;
  bool is_calibrating() const;
  std::string active_calibration_mic_id() const;
  std::string active_calibration_output_id() const;
  bool is_calibration_output_active_for(const std::string& id) const;

  // Microphone & recording controls
  void set_mic_enabled(bool enabled);
  bool is_mic_enabled() const;
  void set_mic_params(MicFxMode mode, float gain, float reverb_mix, float gate_thresh);
  bool start_recording(const std::string& wav_path, std::string* err_out = nullptr);
  void stop_recording();

  // Simulation / Backend hooks (called by WASAPI backend on Windows or test harness on Linux)
  void update_primary_capture_info(const std::string& id,
                                   const std::string& name,
                                   const AudioFormat& fmt,
                                   double endpoint_latency_ms);
  void push_primary_clock_sample(uint64_t device_pos, uint64_t clock_freq, uint64_t qpc_ns);
  void push_loopback_audio(const uint8_t* raw_data,
                           size_t frames,
                           const AudioFormat& fmt,
                           bool is_silent,
                           uint64_t qpc_ns);

  // Pulls `frames` of synchronized audio for a given output endpoint (in its native AudioFormat).
  // Uses per-endpoint locking and preallocated scratch buffers (zero heap allocation in steady state).
  void update_endpoint_runtime(const std::string& id,
                               EndpointState state,
                               const AudioFormat& fmt,
                               double endpoint_latency_ms,
                               uint64_t clock_pos,
                               uint64_t clock_freq,
                               uint64_t qpc_ns,
                               double current_hw_padding_ms,
                               const std::string& error_msg = "");
  void record_endpoint_recovery(const std::string& id);
  bool pull_endpoint_audio(const std::string& id,
                           size_t frames,
                           double dt_s,
                           uint8_t* out_raw,
                           const AudioFormat& out_fmt,
                           bool* out_is_silent,
                           uint64_t qpc_ns = 0);

  // Generates `frames` from the authoritative Studio Transport clock (at `engine_sr_`),
  // mixes mic/test-tone if active, feeds FFT & non-blocking recording ring, and distributes
  // to all enabled endpoint resamplers.
  void step_studio_transport(size_t frames, uint64_t qpc_ns);

  // Live microphone input hook (mono float at engine sample_rate, optional QPC timestamp of sample 0)
  void push_mic_audio(const float* mono_samples, size_t frames, uint64_t qpc_ns = 0);

  // Diagnostics snapshot (thread-safe copy)
  EngineDiagnostics get_diagnostics() const;
  void set_cpu_usage(double pct);
  void record_engine_error(const std::string& err);

 private:
  struct EndpointSlot {
    static constexpr size_t kRenderScratchFrames = 16384;

    EndpointSlot() : render_scratch(kRenderScratchFrames * 2, 0.0f) {}

    mutable std::mutex mu;
    OutputEndpointConfig cfg;
    EndpointState state = EndpointState::Standby;
    AudioFormat format;
    AudioClockTracker clock;
    ClockSyncController controller;
    ContinuousResampler resampler{262144};
    double endpoint_latency_ms = 0.0;
    double hw_padding_ms = 0.0;
    uint64_t recovery_events = 0;
    uint64_t dropped_frames = 0;
    std::string last_error;
    bool primed = false;
    bool format_configured = false;
    std::atomic<float> peak_l_atomic{0.0f};
    std::atomic<float> peak_r_atomic{0.0f};
    std::vector<float> render_scratch;  // preallocated; zero heap alloc during pull!
  };

  std::shared_ptr<EndpointSlot> find_or_create_slot(const std::string& id);
  std::shared_ptr<EndpointSlot> find_slot(const std::string& id) const;
  std::vector<std::shared_ptr<EndpointSlot>> snapshot_slots() const;

  void distribute_stereo_to_slots(const float* stereo, size_t frames, uint32_t source_sr, bool is_silent, const std::string& primary_id);
  void render_transport_mix_locked(float* out_stereo, size_t frames);
  void write_recording_ring(const float* stereo, size_t frames);
  void rec_writer_loop();

  static constexpr size_t kScratchFrames = 16384;
  static constexpr size_t kMicRingFrames = 8192;   // ~170ms @ 48kHz circular ring
  static constexpr size_t kRecRingFrames = 65536;  // ~1.36s @ 48kHz background WAV ring

  std::atomic<int> mode_atomic_{static_cast<int>(EngineMode::LoopbackMirror)};
  std::atomic<bool> paused_atomic_{false};
  std::atomic<bool> follow_windows_default_atomic_{true};
  std::atomic<float> master_volume_atomic_{1.0f};
  std::atomic<bool> master_muted_atomic_{false};
  std::atomic<uint32_t> engine_sr_atomic_{48000};
  std::atomic<bool> calibrating_atomic_{false};
  std::atomic<bool> mic_enabled_atomic_{false};
  std::atomic<double> cpu_usage_atomic_{0.0};
  std::atomic<uint64_t> total_capture_frames_atomic_{0};
  std::atomic<uint64_t> engine_errors_atomic_{0};

  // Primary loopback capture state
  mutable std::mutex primary_mu_;
  std::string selected_primary_id_;
  std::string active_primary_id_;
  std::string active_primary_name_;
  AudioFormat primary_format_;
  AudioClockTracker primary_clock_;
  double primary_latency_ms_ = 0.0;
  std::string last_engine_error_;
  std::vector<float> loopback_scratch_;

  // Endpoint table (brief lock only to refresh preallocated cache; per-slot mu protects each worker)
  mutable std::mutex slots_mu_;
  std::vector<std::shared_ptr<EndpointSlot>> slots_;
  std::vector<std::shared_ptr<EndpointSlot>> dist_slots_cache_;

  // Studio Transport & overlay state (single authoritative timeline!)
  mutable std::mutex transport_mu_;
  std::unique_ptr<DecodedTrack> track_;
  bool transport_playing_ = false;
  double transport_cursor_frames_ = 0.0;
  double playback_speed_ = 1.0;
  int pitch_semitones_ = 0;
  VocalMixMode vocal_mode_ = VocalMixMode::CentreVocalReduced;
  float vocal_mix_level_ = 0.0f;
  float master_volume_ = 1.0f;
  bool master_muted_ = false;
  StereoPitchShifter pitch_shifter_;
  std::vector<float> transport_mix_scratch_;
  std::vector<float> transport_out_scratch_;
  std::vector<float> overlay_stereo_;
  size_t overlay_cursor_ = 0;

  // Mic & pitch state (preallocated circular ring, zero erase(begin())!)
  mutable std::mutex mic_mu_;
  bool mic_enabled_ = false;
  MicProcessor mic_proc_;
  YinPitchDetector pitch_detector_{48000, 2048};
  PitchEstimate last_pitch_;
  std::vector<float> mic_ring_buf_;  // interleaved stereo circular ring (kMicRingFrames * 2)
  size_t mic_ring_write_ = 0;
  size_t mic_ring_read_ = 0;
  std::vector<float> mic_proc_scratch_;
  std::vector<float> mic_pitch_buf_;
  size_t mic_pitch_count_ = 0;

  // Background WAV recorder (zero disk I/O inside audio thread!)
  mutable std::mutex rec_mu_;
  std::condition_variable rec_cv_;
  bool recording_active_ = false;
  bool rec_thread_stop_ = false;
  std::string recording_path_;
  void* wav_writer_ = nullptr;
  std::vector<float> rec_ring_buf_;  // interleaved stereo circular ring (kRecRingFrames * 2)
  size_t rec_ring_write_ = 0;
  size_t rec_ring_read_ = 0;
  std::atomic<uint64_t> rec_dropped_frames_atomic_{0};
  std::thread rec_thread_;

  // Acoustic mic calibration state (all correlation runs on cal_worker_thread_, NEVER on audio thread!)
  void cal_worker_loop();
  void restore_calibration_routing_locked();
  static constexpr size_t kMaxCalSamples = 48000 * 4;

  struct CalUndoEntry {
    std::string id;
    double user_offset_ms = 0.0;
    bool measured_delay_valid = false;
    double measured_relative_delay_ms = 0.0;
    std::string measured_reference_id;
  };

  mutable std::mutex cal_mu_;
  std::condition_variable cal_cv_;
  CalibrationStatus cal_status_;
  std::string cal_isolated_endpoint_id_;
  std::vector<float> cal_probe_;
  std::vector<float> cal_record_buf_;
  std::vector<float> cal_process_buf_;
  size_t cal_probe_emit_cursor_ = 0;
  bool cal_probe_emit_started_ = false;
  uint64_t cal_emit_qpc_ns_ = 0;
  bool cal_mic_qpc_set_ = false;
  uint64_t cal_mic_first_qpc_ns_ = 0;
  uint64_t cal_proc_emit_qpc_ns_ = 0;
  uint64_t cal_proc_mic_qpc_ns_ = 0;
  double cal_ref_sw_delay_ms_ = 0.0;
  double cal_tgt_sw_delay_ms_ = 0.0;
  uint32_t cal_sr_ = 48000;
  size_t cal_target_samples_ = 0;
  int64_t cal_started_ms_ = 0;
  int64_t cal_last_rx_ms_ = 0;
  bool cal_worker_stop_ = false;
  EngineMode cal_prev_mode_ = EngineMode::LoopbackMirror;
  bool cal_prev_paused_ = false;
  std::vector<OutputEndpointConfig> cal_prev_configs_;
  std::vector<CalUndoEntry> cal_undo_entries_;
  std::thread cal_worker_thread_;

  // FFT & spectrum analyzer
  mutable std::mutex fft_mu_;
  FftAnalyzer fft_;
};

}  // namespace studio::audio
