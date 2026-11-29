#include "formats.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace studio::audio {

namespace {

inline float clamp_unit(float x) {
  if (!std::isfinite(x)) return 0.0f;
  if (x > 1.0f) return 1.0f;
  if (x < -1.0f) return -1.0f;
  return x;
}

inline float read_sample_as_float(const uint8_t* ptr, const AudioFormat& fmt) {
  switch (fmt.format) {
    case SampleFormat::Float32: {
      float v = 0.0f;
      std::memcpy(&v, ptr, sizeof(float));
      return std::isfinite(v) ? v : 0.0f;
    }
    case SampleFormat::Pcm16: {
      int16_t v = 0;
      std::memcpy(&v, ptr, sizeof(int16_t));
      return static_cast<float>(v) / 32768.0f;
    }
    case SampleFormat::Pcm24: {
      // Little-endian signed 24-bit packed (unsigned assembly avoids UB on shift)
      uint32_t u = static_cast<uint32_t>(ptr[0]) |
                   (static_cast<uint32_t>(ptr[1]) << 8) |
                   (static_cast<uint32_t>(ptr[2]) << 16);
      if (u & 0x00800000u) u |= 0xFF000000u;
      int32_t v = static_cast<int32_t>(u);
      return static_cast<float>(v) / 8388608.0f;
    }
    case SampleFormat::Pcm32: {
      int32_t v = 0;
      std::memcpy(&v, ptr, sizeof(int32_t));
      // Valid bits are MSB-aligned in Windows WAVEFORMATEXTENSIBLE containers.
      if (fmt.valid_bits_per_sample > 0 && fmt.valid_bits_per_sample < 32) {
        uint32_t shift = 32u - fmt.valid_bits_per_sample;
        uint32_t u = (static_cast<uint32_t>(v) >> shift) << shift;
        v = static_cast<int32_t>(u);
      }
      return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    default:
      return 0.0f;
  }
}

inline void write_float_as_sample(float x, uint8_t* ptr, const AudioFormat& fmt) {
  if (!std::isfinite(x)) x = 0.0f;
  switch (fmt.format) {
    case SampleFormat::Float32: {
      std::memcpy(ptr, &x, sizeof(float));
      break;
    }
    case SampleFormat::Pcm16: {
      float c = clamp_unit(x);
      long v = std::lround(static_cast<double>(c) * 32767.0);
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      int16_t s = static_cast<int16_t>(v);
      std::memcpy(ptr, &s, sizeof(int16_t));
      break;
    }
    case SampleFormat::Pcm24: {
      float c = clamp_unit(x);
      long long v = std::llround(static_cast<double>(c) * 8388607.0);
      if (v > 8388607LL) v = 8388607LL;
      if (v < -8388608LL) v = -8388608LL;
      uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(v));
      ptr[0] = static_cast<uint8_t>(u & 0xFFu);
      ptr[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
      ptr[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
      break;
    }
    case SampleFormat::Pcm32: {
      float c = clamp_unit(x);
      long long v = std::llround(static_cast<double>(c) * 2147483647.0);
      if (v > 2147483647LL) v = 2147483647LL;
      if (v < -2147483648LL) v = -2147483648LL;
      int32_t s = static_cast<int32_t>(v);
      if (fmt.valid_bits_per_sample > 0 && fmt.valid_bits_per_sample < 32) {
        uint32_t mask = ~((1u << (32u - fmt.valid_bits_per_sample)) - 1u);
        s = static_cast<int32_t>(static_cast<uint32_t>(s) & mask);
      }
      std::memcpy(ptr, &s, sizeof(int32_t));
      break;
    }
    default:
      break;
  }
}

struct ChannelMap {
  int left_idx = 0;
  int right_idx = 1;
  int center_idx = -1;
  int back_left_idx = -1;
  int back_right_idx = -1;
  int side_left_idx = -1;
  int side_right_idx = -1;
  int back_center_idx = -1;
};

ChannelMap build_channel_map(const AudioFormat& fmt) {
  ChannelMap map;
  if (fmt.channels == 1) {
    map.left_idx = 0;
    map.right_idx = 0;
    return map;
  }
  uint32_t mask = fmt.channel_mask;
  if (mask == 0) {
    // No mask supplied: assume first two channels are L, R.
    map.left_idx = 0;
    map.right_idx = (fmt.channels >= 2) ? 1 : 0;
    return map;
  }

  int idx = 0;
  map.left_idx = -1;
  map.right_idx = -1;
  for (uint32_t bit = 1; bit != 0 && idx < fmt.channels; bit <<= 1) {
    if ((mask & bit) == 0) continue;
    switch (bit) {
      case kSpeakerFrontLeft:  map.left_idx = idx; break;
      case kSpeakerFrontRight: map.right_idx = idx; break;
      case kSpeakerFrontCenter: map.center_idx = idx; break;
      case kSpeakerBackLeft:   map.back_left_idx = idx; break;
      case kSpeakerBackRight:  map.back_right_idx = idx; break;
      case kSpeakerSideLeft:   map.side_left_idx = idx; break;
      case kSpeakerSideRight:  map.side_right_idx = idx; break;
      case kSpeakerBackCenter: map.back_center_idx = idx; break;
      default: break;
    }
    ++idx;
  }
  if (map.left_idx < 0) map.left_idx = 0;
  if (map.right_idx < 0) map.right_idx = (fmt.channels >= 2) ? 1 : 0;
  return map;
}

}  // namespace

const char* sample_format_name(SampleFormat fmt) {
  switch (fmt) {
    case SampleFormat::Pcm16: return "16-bit PCM";
    case SampleFormat::Pcm24: return "24-bit PCM";
    case SampleFormat::Pcm32: return "32-bit PCM";
    case SampleFormat::Float32: return "32-bit IEEE Float";
    default: return "Unknown";
  }
}

bool convert_to_stereo_float(const uint8_t* src,
                             size_t frames,
                             const AudioFormat& fmt,
                             float* dst_stereo) {
  if (!fmt.is_valid() || !dst_stereo) return false;
  if (frames == 0) return true;
  if (!src) return false;

  const uint32_t bps = fmt.bytes_per_sample();
  const uint32_t stride = fmt.block_align();

  // Fast path: 2-channel Float32
  if (fmt.channels == 2 && fmt.format == SampleFormat::Float32) {
    std::memcpy(dst_stereo, src, frames * 2 * sizeof(float));
    for (size_t i = 0; i < frames * 2; ++i) {
      if (!std::isfinite(dst_stereo[i])) dst_stereo[i] = 0.0f;
    }
    return true;
  }

  // Fast path: 1-channel Float32
  if (fmt.channels == 1 && fmt.format == SampleFormat::Float32) {
    const float* fsrc = reinterpret_cast<const float*>(src);
    for (size_t i = 0; i < frames; ++i) {
      float v = std::isfinite(fsrc[i]) ? fsrc[i] : 0.0f;
      dst_stereo[i * 2] = v;
      dst_stereo[i * 2 + 1] = v;
    }
    return true;
  }

  const ChannelMap map = build_channel_map(fmt);
  const bool has_surround = (map.center_idx >= 0 || map.back_left_idx >= 0 ||
                             map.back_right_idx >= 0 || map.side_left_idx >= 0 ||
                             map.side_right_idx >= 0 || map.back_center_idx >= 0);

  constexpr float kCenterGain = 0.70710678f;    // -3.0 dB
  constexpr float kSurroundGain = 0.59566214f;  // -4.5 dB

  for (size_t i = 0; i < frames; ++i) {
    const uint8_t* frame = src + i * stride;
    float l = read_sample_as_float(frame + map.left_idx * bps, fmt);
    float r = (map.right_idx == map.left_idx)
                  ? l
                  : read_sample_as_float(frame + map.right_idx * bps, fmt);

    if (has_surround) {
      if (map.center_idx >= 0) {
        float c = read_sample_as_float(frame + map.center_idx * bps, fmt) * kCenterGain;
        l += c;
        r += c;
      }
      if (map.back_left_idx >= 0)
        l += read_sample_as_float(frame + map.back_left_idx * bps, fmt) * kSurroundGain;
      if (map.back_right_idx >= 0)
        r += read_sample_as_float(frame + map.back_right_idx * bps, fmt) * kSurroundGain;
      if (map.side_left_idx >= 0)
        l += read_sample_as_float(frame + map.side_left_idx * bps, fmt) * kSurroundGain;
      if (map.side_right_idx >= 0)
        r += read_sample_as_float(frame + map.side_right_idx * bps, fmt) * kSurroundGain;
      if (map.back_center_idx >= 0) {
        float bc = read_sample_as_float(frame + map.back_center_idx * bps, fmt) * (kSurroundGain * 0.70710678f);
        l += bc;
        r += bc;
      }
    }

    dst_stereo[i * 2] = l;
    dst_stereo[i * 2 + 1] = r;
  }
  return true;
}

bool convert_from_stereo_float(const float* src_stereo,
                               size_t frames,
                               const AudioFormat& fmt,
                               uint8_t* dst) {
  if (!fmt.is_valid() || !dst) return false;
  if (frames == 0) return true;
  if (!src_stereo) return false;

  const uint32_t bps = fmt.bytes_per_sample();
  const uint32_t stride = fmt.block_align();

  // Fast path: 2-channel Float32
  if (fmt.channels == 2 && fmt.format == SampleFormat::Float32) {
    std::memcpy(dst, src_stereo, frames * 2 * sizeof(float));
    return true;
  }

  if (fmt.channels == 1) {
    for (size_t i = 0; i < frames; ++i) {
      float mono = 0.5f * (src_stereo[i * 2] + src_stereo[i * 2 + 1]);
      write_float_as_sample(mono, dst + i * stride, fmt);
    }
    return true;
  }

  const ChannelMap map = build_channel_map(fmt);
  std::memset(dst, 0, frames * stride);

  for (size_t i = 0; i < frames; ++i) {
    uint8_t* frame = dst + i * stride;
    float l = src_stereo[i * 2];
    float r = src_stereo[i * 2 + 1];
    write_float_as_sample(l, frame + map.left_idx * bps, fmt);
    if (map.right_idx != map.left_idx) {
      write_float_as_sample(r, frame + map.right_idx * bps, fmt);
    }
  }
  return true;
}

}  // namespace studio::audio
