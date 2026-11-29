# Windows Hardware Verification Matrix

## 1. Automated Tests Verified in Linux Build Environment

All of the following tests were compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined` and executed cleanly with zero memory errors or undefined behavior:

1. **Priority 1 — Audio Engine & Hardware Clock Sync (`.build/audio_engine_test`)**
   - Multi-format conversions (`Pcm16`, `Pcm24`, `Pcm32` 24-in-32, `Float32`, 5.1 surround downmix).
   - Default natural unity-gain stereo bypass (zero boost, zero EQ, zero mono blending).
   - 600-second simulated hardware clock drift & mixed sample-rate ASRC (`+140 ppm @ 48 kHz` and `-185 ppm @ 44.1 kHz`, 0 underruns, 0 stall recoveries).
   - Acoustic cross-correlation delay measurement (`67.50 ms` measured vs `67.50 ms` true, correlation `0.980`).
   - Studio Transport dual-stem playback, WAV recording, FFT spectrum & YIN pitch detection (`440.02 Hz` A4).
   - Bluetooth 250 ms stall recovery with click-free crossfade.

2. **Priority 2 — Lyrics Core, Matching & Rate Limiting (`.build/core_test`)**
   - 60,490 checks covering LRC & Enhanced LRC parsing, edition/variant filtering, LRCLIB/lyrics.ovh candidate scoring, `OffsetStore` persistence, desktop state machine (`Progman`/`WorkerW`), `Retry-After` parsing, and `LrclibRateLimiter`.

3. **Priority 3 & 4 — Karaoke, Library, HTTP Security & Copilot (`.build/studio_integration_test`)**
   - Linkwitz-Riley 4th-order 150 Hz crossover + Mid-Side centre-vocal reduction (>12 dB vocal suppression while preserving bass and stereo instrumentation) and honest failure behavior (never copies original audio on error).
   - Local WAV import, persistent library/queue/history/settings, curated online reference catalog, and path-traversal validation.
   - Localhost HTTP security (`127.0.0.1` bind, `Host` validation, strict `Origin`/`Sec-Fetch-Site` rejection, `X-Studio-Token` authentication, path traversal rejection).
   - Deterministic Audio Copilot diagnostic Q&A and user-confirmed safe repair execution.

4. **Windows x64 Cross-Compilation (`dist/AudioStudio.exe`)**
   - Verified clean PE32+ x86-64 Windows GUI compilation (`subsystem=2`, `machine=0x8664`) linking WASAPI, AVRT, WinHTTP, GDI+, WinSock2, DWM, Shell32, and SAPI.

---

## 2. Local Windows Hardware Tests (UNVERIFIED on Linux — Run Locally on Windows 10/11)

Because this build sandbox runs Linux without physical Windows audio hardware, Windows Desktop Window Manager, or Windows SMTC sessions, the following tests **must** be executed locally on a Windows 10/11 PC before tagging a final public release.

### Quick Automated Hardware Probe on Windows 10/11
Extract `LIN4CRE-AudioStudio-win64.zip` (or run from repo root after `scripts\build.ps1`) and run:
```powershell
.\scripts\verify_windows.ps1 -WithChime -Interactive
```
This runs `AudioStudio.exe --verify-windows --with-chime`, verifies real WASAPI render/capture enumeration, `127.0.0.1` server binding, `Progman`/`WorkerW` wallpaper status, Windows SAPI / local Ollama discovery, plays a sync test chime, and records your W1–W7 results into `windows_verification_report.txt`.

### Detailed Hardware Test Matrix

| # | Test Case | Exact Steps on Windows 10/11 | Expected Result |
|---|-----------|-----------------------------|-----------------|
| W1 | **WASAPI Multi-Speaker Sync (Wired + Bluetooth)** | Launch `AudioStudio.exe`, enable Realtek/USB wired speaker + Bluetooth A2DP speaker in **Audio Routing**, click **Play Sync Test Chime**. | Both speakers play cleanly without clicks/crackles; no underruns increment in **Diagnostics & Settings** over 15+ minutes. |
| W2 | **Mixed Sample Rate Playback** | Set wired endpoint to `48 kHz` and second DAC/BT endpoint to `44.1 kHz` in Windows Sound Settings, play music. | Continuous ASRC tracks drift cleanly without pitch warble or gradual echo drift. |
| W3 | **Bluetooth Disconnect / Reconnect & Sleep/Wake** | Power off Bluetooth speaker mid-playback, wait 10s, power back on; also test Windows Sleep -> Wake. | Endpoint transitions `Active -> Disconnected -> Recovering -> Active` automatically with zero app crash. |
| W4 | **Windows SMTC Media Detection** | Play a song in Spotify, Edge/Chrome YouTube, or Apple Music with **Auto** or **SMTC** follow mode enabled. | Now Playing and LRCLIB lookup update automatically to the active track. |
| W5 | **Desktop Wallpaper Lyrics Overlay** | Minimize all windows to view the Windows desktop; check **Desktop Lyrics** status badge. | Lyrics render transparently and click-through behind desktop icons (`attached`). If Explorer/wallpaper software blocks `WorkerW`, status reports `failed` with exact diagnostic detail (never silently opening an opaque window). |
| W6 | **Karaoke Studio End-to-End** | Import a local `.mp3`/`.wav`/`.flac` in **Library & Queue**, click **Create Instrumental**, load onto Transport, toggle Microphone + WAV Recording. | Instrumental plays sample-synchronously with Original slider, YIN pitch responds to voice, and saved WAV plays back cleanly. |
| W7 | **Optional Local AI Copilot (Ollama)** | Install/start local Ollama (`ollama pull qwen3.5:0.8b`), enable Copilot in **Audio Copilot**, ask a diagnostic question. | Copilot connects to `127.0.0.1:11434`, explains live diagnostics accurately, and only applies repairs after confirmation. |
