#pragma once

#include "dsp.h"
#include "formats.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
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

const char* endpoint_state_name(EndpointState s);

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
  double user_offset_ms = 0.0;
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
  LatencyBreakdown latency;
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

// Core portable AudioEngine: owns transport timeline, multi-speaker resamplers,
// clock trackers, PI sync controllers, microphone FX/pitch, and diagnostics.
class AudioEngine {
 public:
  AudioEngine();
  ~AudioEngine();

  // Mode & pause
  void set_mode(EngineMode mode);
  EngineMode mode() const;
  void set_paused(bool paused);
  bool is_paused() const;

  // Endpoint configuration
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

  // Microphone & recording controls
  void set_mic_enabled(bool enabled);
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
  // Used by both WASAPI secondary/primary render threads and automated offline tests!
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
                           bool* out_is_silent);

  // Generates `frames` from the authoritative Studio Transport clock (at `sample_rate_`),
  // mixes mic/test-tone if active, feeds FFT & recording, and distributes to all enabled
  // endpoint resamplers. Called by the engine master clock / render loop.
  void step_studio_transport(size_t frames, uint64_t qpc_ns);

  // Live microphone input hook (mono float at engine sample_rate)
  void push_mic_audio(const float* mono_samples, size_t frames);

  // Diagnostics snapshot (thread-safe copy)
  EngineDiagnostics get_diagnostics() const;
  void set_cpu_usage(double pct);
  void record_engine_error(const std::string& err);

 private:
  struct EndpointSlot {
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
  };

  EndpointSlot* find_or_create_slot_locked(const std::string& id);
  void distribute_stereo_to_slots_locked(const float* stereo, size_t frames, uint32_t source_sr, bool is_silent);
  void render_transport_mix_locked(float* out_stereo, size_t frames);

  mutable std::mutex mu_;
  EngineMode mode_ = EngineMode::LoopbackMirror;
  bool paused_ = false;
  uint32_t engine_sr_ = 48000;

  std::string selected_primary_id_;
  std::string active_primary_id_;
  std::string active_primary_name_;
  AudioFormat primary_format_;
  AudioClockTracker primary_clock_;
  double primary_latency_ms_ = 0.0;
  uint64_t total_capture_frames_ = 0;
  uint64_t engine_errors_ = 0;
  std::string last_engine_error_;
  double cpu_usage_pct_ = 0.0;

  std::vector<std::unique_ptr<EndpointSlot>> slots_;

  // Transport state (single authoritative timeline!)
  std::unique_ptr<DecodedTrack> track_;
  bool transport_playing_ = false;
  double transport_cursor_frames_ = 0.0;
  double playback_speed_ = 1.0;
  int pitch_semitones_ = 0;
  VocalMixMode vocal_mode_ = VocalMixMode::CentreVocalReduced;
  float vocal_mix_level_ = 0.0f;
  float master_volume_ = 1.0f;
  bool master_muted_ = false;

  // One-shot test chime / calibration overlay buffer
  std::vector<float> overlay_stereo_;
  size_t overlay_cursor_ = 0;

  // Mic & recording
  bool mic_enabled_ = false;
  MicProcessor mic_proc_;
  YinPitchDetector pitch_detector_{48000, 2048};
  PitchEstimate last_pitch_;
  std::vector<float> mic_ring_;  // processed stereo mic queue for mixing into output
  std::vector<float> mic_pitch_buf_;
  bool recording_active_ = false;
  std::string recording_path_;
  void* wav_writer_ = nullptr;  // drwav* opaque pointer

  FftAnalyzer fft_;
  std::vector<float> scratch_stereo_;
};

}  // namespace studio::audio
