#pragma once

#include <string>

namespace studio::karaoke {

struct VocalProcessResult {
  bool ok = false;
  std::string method;  // "ffmpeg-centre-reduction" or "builtin-lr4-centre-reduction"
  std::string output_path;
  std::string error;
};

// Returns the improved phase-aligned FFmpeg filtergraph (honest centre-vocal
// reduction with normalize=0 and soft limiter, never claiming AI stem separation).
std::string build_ffmpeg_karaoke_filtergraph();

// Runs honest centre-vocal reduction on a local audio file and writes a 32-bit float
// (or 16-bit PCM) WAV instrumental file to `dst_wav_path`.
// Uses pure C++17 Linkwitz-Riley 4th-order 150 Hz crossover + mid-side suppression +
// RMS gain compensation. Never copies original audio on failure.
VocalProcessResult process_centre_vocal_reduction_builtin(const std::string& src_audio_path,
                                                          const std::string& dst_wav_path);

#ifdef _WIN32
// Runs FFmpeg via CreateProcessW (no shell!) with explicit timeout and output validation.
// If FFmpeg fails or produces no valid output, returns ok=false (never copies original).
VocalProcessResult process_centre_vocal_reduction_ffmpeg(const std::string& ffmpeg_exe,
                                                         const std::string& src_audio_path,
                                                         const std::string& dst_audio_path,
                                                         int timeout_ms = 120000);
#endif

}  // namespace studio::karaoke
