#pragma once

#include <cstddef>
#include <cstdint>

namespace studio::audio {

enum class SampleFormat {
  Unknown = 0,
  Pcm16,
  Pcm24,
  Pcm32,
  Float32
};

// Standard Windows dwChannelMask speaker positions.
constexpr uint32_t kSpeakerFrontLeft            = 0x00000001u;
constexpr uint32_t kSpeakerFrontRight           = 0x00000002u;
constexpr uint32_t kSpeakerFrontCenter          = 0x00000004u;
constexpr uint32_t kSpeakerLowFrequency         = 0x00000008u;
constexpr uint32_t kSpeakerBackLeft             = 0x00000010u;
constexpr uint32_t kSpeakerBackRight            = 0x00000020u;
constexpr uint32_t kSpeakerFrontLeftOfCenter    = 0x00000040u;
constexpr uint32_t kSpeakerFrontRightOfCenter   = 0x00000080u;
constexpr uint32_t kSpeakerBackCenter           = 0x00000100u;
constexpr uint32_t kSpeakerSideLeft             = 0x00000200u;
constexpr uint32_t kSpeakerSideRight            = 0x00000400u;
constexpr uint32_t kSpeakerStereoMask           = kSpeakerFrontLeft | kSpeakerFrontRight;

struct AudioFormat {
  uint32_t sample_rate = 48000;
  uint16_t channels = 2;
  uint16_t bits_per_sample = 32;
  uint16_t valid_bits_per_sample = 32;
  uint32_t channel_mask = kSpeakerStereoMask;
  SampleFormat format = SampleFormat::Float32;
  bool is_extensible = false;

  uint32_t bytes_per_sample() const {
    return bits_per_sample / 8u;
  }

  uint32_t block_align() const {
    return static_cast<uint32_t>(channels) * bytes_per_sample();
  }

  bool is_valid() const {
    if (sample_rate < 8000 || sample_rate > 384000) return false;
    if (channels == 0 || channels > 16) return false;
    switch (format) {
      case SampleFormat::Pcm16: return bits_per_sample == 16;
      case SampleFormat::Pcm24: return bits_per_sample == 24;
      case SampleFormat::Pcm32: return bits_per_sample == 32;
      case SampleFormat::Float32: return bits_per_sample == 32;
      default: return false;
    }
  }
};

const char* sample_format_name(SampleFormat fmt);

// Converts arbitrary Windows PCM/Float multichannel audio into interleaved
// stereo float32 frames (2 floats per frame: L, R).
// Preserves clean L/R stereo when channels == 2 or FL+FR are present,
// cleanly sums mono/center/surround according to channel_mask without clipping.
bool convert_to_stereo_float(const uint8_t* src,
                             size_t frames,
                             const AudioFormat& fmt,
                             float* dst_stereo);

// Converts interleaved stereo float32 frames into the target device format.
// Clamps to [-1.0, 1.0] for integer PCM targets.
// For >2ch devices, maps L/R to Front Left/Front Right (per channel_mask) and
// cleanly zeroes remaining surround/LFE channels unless mono-only device.
bool convert_from_stereo_float(const float* src_stereo,
                               size_t frames,
                               const AudioFormat& fmt,
                               uint8_t* dst);

}  // namespace studio::audio
