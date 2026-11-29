#include "vocal_processor.h"

#include "../audio/dsp.h"
#include "../audio/engine.h"
#include "../../third_party/dr_libs/dr_wav.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace studio::karaoke {

std::string build_ffmpeg_karaoke_filtergraph() {
  // Linkwitz-Riley 4th-order (p=2) crossover @ 150 Hz keeps bass mono punch intact,
  // reduces centre vocals in the upper band, avoids amix 50% level drop (normalize=0),
  // and prevents clipping with alimiter.
  return "[0:a]asplit=2[low][high];"
         "[low]lowpass=f=150:p=2[low_clean];"
         "[high]highpass=f=150:p=2,stereotools=mlev=0.05:slev=1.15[high_mid_cut];"
         "[low_clean][high_mid_cut]amix=inputs=2:normalize=0:weights=1.0 1.0,"
         "alimiter=limit=0.95[out]";
}

VocalProcessResult process_centre_vocal_reduction_builtin(const std::string& src_audio_path,
                                                          const std::string& dst_wav_path) {
  VocalProcessResult res;
  res.method = "builtin-lr4-centre-reduction";

  if (src_audio_path.empty() || dst_wav_path.empty()) {
    res.error = "Source or destination path is empty.";
    return res;
  }

  constexpr uint32_t kSr = 48000;
  std::vector<float> stereo;
  std::string dec_err;
  if (!studio::audio::decode_audio_file(src_audio_path, kSr, stereo, &dec_err) || stereo.empty()) {
    res.error = dec_err.empty() ? "Failed to decode source audio file." : dec_err;
    return res;
  }

  size_t frames = stereo.size() / 2;

  // Cascaded 2nd-order Butterworth filters -> 4th-order Linkwitz-Riley crossover at 150 Hz
  studio::audio::BiquadFilter lp_l1, lp_l2, lp_r1, lp_r2;
  studio::audio::BiquadFilter hp_l1, hp_l2, hp_r1, hp_r2;
  constexpr double kCrossoverHz = 150.0;
  constexpr double kButterQ = 0.70710678;

  lp_l1.configure_lowpass(kSr, kCrossoverHz, kButterQ);
  lp_l2.configure_lowpass(kSr, kCrossoverHz, kButterQ);
  lp_r1.configure_lowpass(kSr, kCrossoverHz, kButterQ);
  lp_r2.configure_lowpass(kSr, kCrossoverHz, kButterQ);

  hp_l1.configure_highpass(kSr, kCrossoverHz, kButterQ);
  hp_l2.configure_highpass(kSr, kCrossoverHz, kButterQ);
  hp_r1.configure_highpass(kSr, kCrossoverHz, kButterQ);
  hp_r2.configure_highpass(kSr, kCrossoverHz, kButterQ);

  std::vector<float> out_stereo(frames * 2, 0.0f);
  double orig_sq = 0.0;
  double out_sq = 0.0;

  for (size_t i = 0; i < frames; ++i) {
    float l = stereo[i * 2];
    float r = stereo[i * 2 + 1];
    orig_sq += static_cast<double>(l) * l + static_cast<double>(r) * r;

    float low_l = lp_l2.process(lp_l1.process(l));
    float low_r = lp_r2.process(lp_r1.process(r));

    float high_l = hp_l2.process(hp_l1.process(l));
    float high_r = hp_r2.process(hp_r1.process(r));

    // Mid-side decomposition on upper band: suppress centre-panned vocals while
    // retaining stereo side instruments + subtle mid glue (0.06)
    float mid = 0.5f * (high_l + high_r);
    float side = 0.5f * (high_l - high_r);
    float proc_mid = mid * 0.06f;
    float proc_side = side * 1.15f;

    float ol = low_l + (proc_mid + proc_side);
    float or_ = low_r + (proc_mid - proc_side);
    out_stereo[i * 2] = ol;
    out_stereo[i * 2 + 1] = or_;
    out_sq += static_cast<double>(ol) * ol + static_cast<double>(or_) * or_;
  }

  // RMS gain compensation (capped cleanly to prevent over-amplifying quiet tracks)
  if (out_sq > 1e-9 && orig_sq > 1e-9) {
    float comp = static_cast<float>(std::clamp(std::sqrt(orig_sq / out_sq), 0.75, 1.85));
    for (float& s : out_stereo) {
      s *= comp;
      if (s > 0.96f) s = 0.96f + 0.04f * std::tanh((s - 0.96f) * 8.0f);
      else if (s < -0.96f) s = -0.96f + 0.04f * std::tanh((s + 0.96f) * 8.0f);
    }
  }

  drwav_data_format fmt{};
  fmt.container = drwav_container_riff;
  fmt.format = DR_WAVE_FORMAT_PCM;
  fmt.channels = 2;
  fmt.sampleRate = kSr;
  fmt.bitsPerSample = 16;

  drwav writer{};
  if (!drwav_init_file_write(&writer, dst_wav_path.c_str(), &fmt, nullptr)) {
    res.error = "Unable to open output WAV path for writing: " + dst_wav_path;
    return res;
  }

  std::vector<int16_t> pcm16(out_stereo.size());
  for (size_t i = 0; i < out_stereo.size(); ++i) {
    float c = std::clamp(out_stereo[i], -1.0f, 1.0f);
    pcm16[i] = static_cast<int16_t>(std::lround(c * 32767.0f));
  }
  drwav_uint64 written = drwav_write_pcm_frames(&writer, frames, pcm16.data());
  drwav_uninit(&writer);

  if (written != frames) {
    std::remove(dst_wav_path.c_str());
    res.error = "Short write while generating instrumental WAV.";
    return res;
  }

  res.ok = true;
  res.output_path = dst_wav_path;
  return res;
}

#ifdef _WIN32
namespace {

std::wstring utf8_to_wide_vp(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::wstring quote_arg(const std::wstring& arg) {
  std::wstring out = L"\"";
  for (wchar_t c : arg) {
    if (c == L'"') out += L"\\\"";
    else out.push_back(c);
  }
  out += L"\"";
  return out;
}

}  // namespace

VocalProcessResult process_centre_vocal_reduction_ffmpeg(const std::string& ffmpeg_exe,
                                                         const std::string& src_audio_path,
                                                         const std::string& dst_audio_path,
                                                         int timeout_ms) {
  VocalProcessResult res;
  res.method = "ffmpeg-centre-reduction";

  if (ffmpeg_exe.empty() || src_audio_path.empty() || dst_audio_path.empty()) {
    res.error = "Invalid FFmpeg executable or file path.";
    return res;
  }

  std::wstring exe_w = utf8_to_wide_vp(ffmpeg_exe);
  std::wstring src_w = utf8_to_wide_vp(src_audio_path);
  std::wstring dst_w = utf8_to_wide_vp(dst_audio_path);
  std::wstring fg_w = utf8_to_wide_vp(build_ffmpeg_karaoke_filtergraph());

  std::wstring cmd = quote_arg(exe_w) +
                     L" -y -v error -i " + quote_arg(src_w) +
                     L" -filter_complex " + quote_arg(fg_w) +
                     L" -map " + quote_arg(L"[out]") +
                     L" -c:a pcm_s16le -ar 48000 -ac 2 " +
                     quote_arg(dst_w);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;

  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
  cmd_mut.push_back(L'\0');

  if (!CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                      nullptr, nullptr, &si, &pi)) {
    res.error = "Failed to launch FFmpeg process (error " + std::to_string(GetLastError()) + ").";
    return res;
  }

  DWORD wait = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(std::max(1000, timeout_ms)));
  DWORD exit_code = 1;
  if (wait == WAIT_TIMEOUT) {
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DeleteFileW(dst_w.c_str());
    res.error = "FFmpeg timed out during vocal reduction.";
    return res;
  }
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  if (exit_code != 0) {
    DeleteFileW(dst_w.c_str());
    res.error = "FFmpeg exited with error code " + std::to_string(exit_code) + ".";
    return res;
  }

  WIN32_FILE_ATTRIBUTE_DATA fad{};
  if (!GetFileAttributesExW(dst_w.c_str(), GetFileExInfoStandard, &fad) ||
      (fad.nFileSizeHigh == 0 && fad.nFileSizeLow < 1024)) {
    DeleteFileW(dst_w.c_str());
    res.error = "FFmpeg did not produce a valid instrumental output file.";
    return res;
  }

  res.ok = true;
  res.output_path = dst_audio_path;
  return res;
}
#endif

}  // namespace studio::karaoke
