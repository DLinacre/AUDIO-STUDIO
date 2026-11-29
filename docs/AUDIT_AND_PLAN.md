# LIN4CRE Audio Studio — Technical Audit & Integration Plan

## 1. Source Baseline & Recorded Commits

Audited on Linux x86_64 sandbox (`Ubuntu/Debian`, `g++`, `node v22.22.3`, `python 3.11.2`, `zig 0.17.1` cross-toolchain).
No Windows desktop shortcuts (`C:\Users\David\Desktop\*.lnk`) or Windows audio hardware are present in this Linux sandbox; all three source repositories were cloned from GitHub and inspected directly.

| Project | Repository | Branch | Commit ID | License |
| --- | --- | --- | --- | --- |
| Dual Audio Synchronizer | `https://github.com/LIN4CRE/dual-audio-synchronizer` | `main` | `074db8e` (v2.0.0) | MIT |
| Youtube-Lyrics | `https://github.com/LIN4CRE/Youtube-Lyrics` | `main` | `9ab861d` (1.9.0-dev) | MIT |
| KaraokePulse | `https://github.com/LIN4CRE/karaoke-pulse` | `main` | `e03a3b7` (v1.0.0) | MIT |

Canonical target repository: `DLinacre/AUDIO-STUDIO` (`LIN4CRE/AudioStudio`), branch `arena/5f4ef91d-audio-studio` from `36d28f1`.

---

## 2. Technical Audit Findings

### 2.1 Dual Audio Synchronizer (`src/DualAudioStudio.cs`)
1. **Fatal discontinuity in `ElasticSyncBuffer::RenderOutput`**: Every packet recomputes `startFrame = writeFrame - (delayFrames + inFrames)` and interpolates `inFrames` into `outFrames` using `step = (inFrames - 1) / (outFrames - 1)`. Whenever `outFrames != inFrames` (which happens on every drift correction!), the read cursor resets on the next packet, dropping or duplicating a sample boundary. This produces clicks, phasing, and step pitch jumps. Furthermore, when `DelayMs == 0` and `inFrames != outFrames`, `Hermite4pt` reads `i2` past `writeFrame` into stale ring buffer history.
2. **Packet dropping on spikes**: When `padding > maxSpikeFrames`, `AudioLoop` sets `outFrames = 0` and discards the entire captured packet while advancing the ring buffer write pointer, creating audible dropouts.
3. **No genuine hardware-clock synchronization**: `IAudioClock::GetPosition` and `IAudioClock::GetFrequency` are never queried. Drift is inferred solely from `IAudioClient::GetCurrentPadding` (queue depth) with bang-bang `+1/-1` frame triggers (`AvgBufferMs > 13.5f` or `padding < lowUnderrunFrames`).
4. **WASAPI initialization & COM leaks**:
   - Shared-mode event-driven loopback passes `200000` (20 ms) instead of `0` buffer duration where required, and leaks `primaryClient`, `pPrimary`, `pClient`, and `pMixFormat` (never calls `CoTaskMemFree` or `Release`).
   - `InitSecondarySpeaker` opens secondary devices in timer-driven 80 ms mode with `pMixFormat` of the *primary* device.
   - `AudioLoop` blindly casts `pData` to `float*`, assuming 32-bit IEEE float. Any 16-bit PCM, 24-bit PCM, 32-bit PCM, or `WAVEFORMATEXTENSIBLE` stream is reinterpreted as float garbage.
   - Multichannel (>2ch) streams have channels `>= 2` zeroed out without channel-mask awareness.
   - No `IMMNotificationClient` or sleep/resume (`PBT_APMRESUMEAUTOMATIC`) recovery; `Console.Beep` is used as the "sync test chime", bypassing the multi-speaker engine completely.
5. **Unnatural defaults**: `VoiceClarityMode` defaults to `ClarityPreset.BalancedVocal` (+3.5 dB @ 2.8 kHz EQ + 50% mono blend), degrading stereo imaging and introducing comb-filtering before the user enables any effect.

### 2.2 Youtube-Lyrics (`src/core/`, `src/win/`, `engineering/`)
1. **Verified strengths**: Clean C++17 portable `src/core/core.{h,cc}` with strict JSON parser, LRC & Enhanced LRC parser, track edition/variant detection (`Studio/Live/Remix/Instrumental/Karaoke`), LRCLIB candidate scoring & duration sanity checks, and testable `DesktopMachine` state machine (`off/attaching/attached/restoring/recovering/failed`).
2. **Win32 Desktop Layer (`src/win/desktop.cc`)**: Properly supports both Windows 11 24H2 (`Progman` child `WorkerW` + `SHELLDLL_DefView`) and classic `WorkerW` layouts, refuses opaque wallpaper fallback, checks DPI awareness context, and recovers from Explorer restarts.
3. **Honest readiness state**: `engineering/READINESS-2.0.md` and `WINDOWS_TEST_MATRIX.md` confirm that Windows runtime checks have not yet been executed on a physical Windows machine. We preserve all portable logic, extend LRCLIB `User-Agent` + `429 Retry-After` rate-limit compliance, and carry forward honest diagnostic reporting and the Windows test matrix.

### 2.3 KaraokePulse (`server.js`, `public/app.js`, `public/index.html`)
1. **Competing playback clocks**: `public/app.js` uses two separate `<audio>` elements (`karaokeAudio` + `originalAudio`) connected to Web Audio API. Seeking, speed, or buffering causes progressive drift between original and instrumental stems.
2. **Broken vocal removal & dishonest fallback**:
   - `server.js` runs `[0:a]asplit=2[low][high];[low]lowpass=f=160[low_clean];[high]highpass=f=160,stereotools=mlev=0.015625:slev=1.35[high_karaoke];[low_clean][high_karaoke]amix=inputs=2:weights=1.1 1.0[out]` — default `amix` normalization attenuates levels, 160 Hz crossover introduces phase shifts, and centre suppression is mislabelled as stem isolation.
   - On FFmpeg failure (`server.js` line 553), it silently runs `fs.copyFileSync(originalFile, karaokeFile)` and pretends vocal removal succeeded.
3. **Security vulnerabilities**:
   - Unrestricted `cors()` and `Access-Control-Allow-Origin: *` on `/media`.
   - `app.listen(PORT)` binds to all interfaces instead of `127.0.0.1`.
   - `DELETE /api/library/:id` constructs file paths directly from `req.params.id` without sanitization (path traversal risk).
   - No concurrency limits, request timeouts, or child-process cancellation for `yt-dlp` / `ffmpeg`.
   - No `User-Agent` or `Retry-After` handling on LRCLIB calls.

---

## 3. Unified Architecture (`LIN4CRE Audio Studio`)

Single native C++17 Windows x64 application (`AudioStudio.exe`, zero mandatory Node.js / .NET / Docker runtime dependencies):

1. **Core Audio & Transport Engine (`src/audio/`)**:
   - Genuine `IAudioClock::GetPosition` / `GetFrequency` + QPC correlated hardware-clock tracking (`AudioClockTracker`).
   - Continuous phase-accumulator 4-point Cubic Hermite ASRC (`ContinuousResampler`) driven by a smooth PI feedback controller (`ClockSyncController`).
   - Full Windows format conversion (`PCM16`, `PCM24`, `PCM32`, `Float32`, `WAVEFORMATEXTENSIBLE`, channel masks).
   - True unity-gain stereo bypass by default; optional Biquad Clarity EQ, Mono/L/R routing, and Soft Limiter.
   - Separate latency accounting (clock drift ppm, endpoint latency, Bluetooth buffer latency, user offset) + QPC-anchored two-phase Reference+Target O(N log N) FFT acoustic cross-correlation calibration (`src/audio/engine.{h,cpp}`, `src/audio/dsp.cpp`).
   - Unified studio transport (`AudioEngine::step_studio_transport`) driving one authoritative playback clock for Karaoke stems (Original + Centre-Vocal-Reduced/Instrumental + Guide), Mic input (gain, gate, Schroeder stereo reverb, YIN pitch detection, lock-free WAV recording ring), and 512-pt FFT spectrum.
   - Real Windows WASAPI backend (`src/audio/wasapi_backend.{h,cpp}`) with shared event-driven init, `IAudioCaptureClient` QPC + silent-packet preservation, `IMMNotificationClient` hotplug/Bluetooth recovery, sleep/resume recovery, and WinRT AEP + `ContainerId` Bluetooth discovery (`src/audio/bluetooth_discovery.{h,cpp}`, `src/win/bt_watcher.ps1`).
2. **Lyrics & Media Session Engine (`src/core/`, `src/win/`)**:
   - Reuses & extends `Youtube-Lyrics` C++17 core (`src/core/core.h/cc`) with LRCLIB `User-Agent` (`LIN4CRE-AudioStudio/<ver>`), HTTP `429 Retry-After` backoff, Enhanced LRC, local `.lrc` overrides, per-track sync offsets, and honest timed-vs-estimated status.
   - Windows SMTC media session detection (`src/win/smtc.ps1`) + Win32 Desktop Wallpaper Lyrics layer (`src/win/desktop_lyrics.{h,cpp}` supporting `Progman`/`WorkerW`).
3. **Karaoke, Vocal Processing & Library (`src/karaoke/`, `src/library/`)**:
   - Honest clearly-labelled modes: Original, Centre-Vocal Reduction (`src/karaoke/vocal_reducer.{h,cpp}` — native phase-aligned 4th-order Linkwitz-Riley 150 Hz crossover + mid/side cancellation + gain compensation; never copies original over instrumental on failure), Guide Vocals, Instrumental Mix.
   - Local music library + queue + search/playback history + local audio import (WAV/MP3/FLAC via `dr_libs`) + rights-compliant media handling.
4. **Local AI Audio Copilot (`src/copilot/`)**:
   - Optional deterministic diagnostic analyzer + local LLM bridge (detects existing Ollama / `llama.cpp` without overwriting user models, CPU/GPU configurable, unloaded when idle) + optional Windows local `whisper.cpp` transcription helper (120s watchdog, clearly labelled unverified until reviewed) + Windows SAPI speech synthesis (optional, toggleable).
   - Safe, user-confirmed repair actions only (no arbitrary shell execution).
5. **Security-Hardened Local Host & Modern Dark UI (`src/server/`, `ui/`, `src/win/`)**:
   - Embedded HTTP server (`src/server/studio_server.{h,cpp}`) bound strictly to `127.0.0.1`, fail-closed OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX) per-session `X-Studio-Token`, strict `Host` & `Origin` / `Sec-Fetch-Site` validation, path canonicalization, and concurrency limits.
   - Single native Win32 host window (`src/main.cpp` — WebView2 / Edge `--app` / browser fallback) + single System Tray icon (`WS_POPUP` `RegisterDeviceNotificationW` for reliable `WM_DEVICECHANGE`/`WM_POWERBROADCAST`) + Desktop Lyrics overlay + 7 unified sections:
     1. Now Playing
     2. Audio Routing
     3. Desktop Lyrics
     4. Karaoke Studio
     5. Music Library & Queue
     6. Audio Copilot
     7. Diagnostics & Settings

---

## 4. Current Implementation & Verification Status

All core modules, security controls, and automated build/test pipelines are implemented on `arena/5f4ef91d-audio-studio` (`VERSION=1.0.0-dev`, `RELEASE_CHANNEL=development`):

1. **Automated Linux Suites (ASan + UBSan)**: `tests/audio_engine_test.cpp`, `tests/core_test.cpp`, and `tests/studio_integration_test.cpp` via `bash scripts/test.sh`, plus Node.js + `jsdom` frontend smoke tests (`tests/ui_smoke_test.mjs`).
2. **Windows x64 Packaging & Native Windows CI**: Cross-compiled `dist/AudioStudio.exe` and `dist/LIN4CRE-AudioStudio-win64.zip` (`scripts/build.sh`), native Windows `-Wall -Wextra -Werror` build (`scripts/build.ps1`), and headless CI runtime verification (`AudioStudio.exe --verify-windows`), which distinguishes missing cloud-runner audio/BT/desktop hardware (`UNAVAILABLE`) from genuine application failures (`FAIL`).
3. **Remaining Physical Hardware Gate**: Audible/visual end-to-end checks (`W1–W7` in [docs/WINDOWS_VERIFICATION.md](WINDOWS_VERIFICATION.md) and architecture notes in [docs/ARCHITECTURE_AUDIO_SYNC.md](ARCHITECTURE_AUDIO_SYNC.md)) require physical Windows 10/11 audio/Bluetooth/microphone/desktop hardware before promoting out of `development`.
