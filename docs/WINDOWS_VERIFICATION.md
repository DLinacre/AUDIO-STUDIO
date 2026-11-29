# Windows Hardware Verification Matrix

## 1. Automated Tests Verified in Linux Build Environment

All of the following tests were compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined` and executed cleanly with zero memory errors or undefined behavior:

1. **Priority 1 / 3 / 4 — Audio Engine, Pitch/Speed, & Mic Calibration (`.build/audio_engine_test`)**
   - Multi-format conversions (`Pcm16`, `Pcm24`, `Pcm32` 24-in-32, `Float32`, 5.1 surround downmix).
   - Default natural unity-gain stereo bypass (zero boost, zero EQ, zero mono blending).
   - 600-second simulated hardware clock drift & mixed sample-rate ASRC (`+140 ppm @ 48 kHz` and `-185 ppm @ 44.1 kHz`, 0 underruns, 0 stall recoveries).
   - Multi-threaded concurrent 44.1 / 48 / 96 kHz render + Studio Transport + async WAV recording ring/writer thread (`rec_thread_`).
   - Independent WSOLA + resample pitch shifting (`0`, `+5st`, `-4st`, duration-invariant `1000.0 ms`) and independent `1.25x` speed scaling.
   - Real mic Reference+Target acoustic calibration state machine (`preparing_mic` -> `measuring_reference` -> `measuring_target` -> `measured`, QPC emission/capture anchoring, silent-packet preservation, residual alignment accounting for `sw_delay`, positive & negative delay direction, additive Apply + scoped Undo preserving DSP/pre-existing offsets, O(N log N) FFT normalized cross-correlation, isolated probe routing, honest silent-mic failure, and cancel).
   - `BluetoothDiscoveryManager` WinRT AEP JSON ingestion, `ContainerId` reconciliation across Win10 split A2DP/HFP vs Win11 unified endpoints, non-audio peripheral classification, and zero brand-name false positives.
   - Bluetooth 250 ms stall recovery with click-free crossfade and dynamic hotplug / Hands-Free flagging.

2. **Priority 2 — Lyrics Core, Matching & Rate Limiting (`.build/core_test`)**
   - 60,490 checks covering LRC & Enhanced LRC parsing, edition/variant filtering, LRCLIB/lyrics.ovh candidate scoring, `OffsetStore` persistence, desktop state machine (`Progman`/`WorkerW`), `Retry-After` parsing, and `LrclibRateLimiter`.

3. **Priority 2 / 3 / 5 / 6 — SMTC Timing, Karaoke, AI Backends & Security (`.build/studio_integration_test`)**
   - Linkwitz-Riley 4th-order 150 Hz crossover + Mid-Side centre-vocal reduction and honest failure behavior.
   - Portable Windows SMTC JSON timing ingestion (`playing` interpolation, `paused`/`changing`/`stale`/`upd==0` freeze without inventing playback, `stopped`/`none`/track-change immediate lyric clearing, untimed `synced=false` safety, global + per-track offsets).
   - Local AI backend URL validation (loopback-only enforcement), Ollama & `llama.cpp` request/response parsing, offline `diagnostic_only`, clean unreachable fallback, and whitelisted repair enforcement.
   - Localhost HTTP security (`127.0.0.1` bind, `Host` validation, `Origin`/`Sec-Fetch-Site` rejection, 64-hex OS CSPRNG `X-Studio-Token` authentication, fail-closed OS CSPRNG failure refusal, Reference+Target calibration routes, non-Windows Whisper 503 honesty, URL-encoded `%2e%2e` & sibling-prefix path traversal rejection, zero `innerHTML` in `ui/app.js`).

4. **Headless Frontend UI Smoke Test (`tests/ui_smoke_test.mjs`)**
   - Node.js + `jsdom` DOM verification across all 7 navigation tabs, incremental `#railDevicesList` checkbox focus preservation across polling, honest `"No active output"` / `"Disconnected"` / `"Rate unknown"` fallbacks, Reference+Target calibration selectors, Whisper Linux-unavailable notice, recording dropped-frame warning banner, and API error handling with 0 JS exceptions.

5. **Windows x64 Cross-Compilation (`dist/AudioStudio.exe` & `dist/LIN4CRE-AudioStudio-win64.zip`) & Native Windows CI (`windows-latest`)**
   - Verified clean PE32+ x86-64 Windows GUI compilation (`subsystem=2`, `machine=0x8664`, `-Wall -Wextra -Werror`) linking WASAPI, AVRT, WinHTTP, GDI+, WinSock2, DWM, Shell32, SAPI, `bthprops`, and `bcrypt`, plus GitHub Actions native Windows `scripts/build.ps1` + `--verify-windows` headless probe.

---

## 2. Local Windows Hardware Tests (UNVERIFIED on Linux — Run Locally on Windows 10/11)

Because this build sandbox runs Linux without physical Windows audio hardware, Windows Desktop Window Manager, or Windows SMTC sessions, the following tests **must** be executed locally on a Windows 10/11 PC before tagging a final public release.

### Quick Automated Hardware Probe on Windows 10/11
Extract `LIN4CRE-AudioStudio-win64.zip` (or build on Windows via `.\scripts\build.ps1`) and run:
```powershell
.\scripts\verify_windows.ps1 -WithChime -Interactive
```
This runs `AudioStudio.exe --verify-windows --with-chime`, emits machine-readable `PASS` / `FAIL` / `NOT TESTED` / `UNAVAILABLE` statuses to `windows_verification_results.json` and `windows_verification_report.txt`, and never marks audio or manual `W1–W7` checks as passed without explicit interactive confirmation.

### Detailed Hardware Test Matrix

| # | Test Case | Exact Steps on Windows 10/11 | Expected Result |
|---|-----------|-----------------------------|-----------------|
| W1 | **WASAPI Multi-Speaker Sync (Wired + Bluetooth)** | Launch `Launch Audio Studio.bat` or `AudioStudio.exe`, enable Realtek/USB wired speaker + Bluetooth A2DP speaker in **Audio Routing**, click **Play Sync Test Chime** or run **Measure Mic Offset**. | Both speakers play cleanly without clicks/crackles; no underruns increment in **Diagnostics & Settings**. |
| W2 | **Mixed Sample Rate Playback** | Set wired endpoint to `48 kHz` and second DAC/BT endpoint to `44.1 kHz` in Windows Sound Settings, play music. | Continuous ASRC tracks drift cleanly without pitch warble or gradual echo drift. |
| W3 | **Bluetooth Disconnect / Reconnect & Sleep/Wake** | Power off Bluetooth speaker mid-playback, wait 10s, power back on; also test Windows Sleep -> Wake. | Endpoint transitions `Active -> Disconnected -> Recovering -> Active` automatically with zero app crash. |
| W4 | **Windows SMTC Media Detection & Timing** | Play a song in Spotify, Edge/Chrome YouTube, or Apple Music with **Auto** or **SMTC** follow mode enabled; pause, seek, and switch tracks. | Now Playing and lyric timing track SMTC playback accurately, freeze on pause, and clear immediately on stop or track change. |
| W5 | **Desktop Wallpaper Lyrics Overlay** | Minimize all windows to view the Windows desktop; check **Desktop Lyrics** status badge. | Lyrics render transparently and click-through behind desktop icons (`attached`). If Explorer/wallpaper software blocks `WorkerW`, status reports `failed` with exact diagnostic detail. |
| W6 | **Karaoke Studio End-to-End** | Import a local `.mp3`/`.wav`/`.flac` in **Music Library**, click **Create Instrumental**, load onto Transport, test Pitch/Speed, toggle Microphone + WAV Recording. | Instrumental plays sample-synchronously, Pitch shifts without altering duration, YIN pitch responds to voice, and saved WAV plays back cleanly. |
| W7 | **Optional Local AI Copilot (Ollama / llama.cpp / Offline)** | Test Offline Diagnostic Only, then test local Ollama (`http://127.0.0.1:11434`) or `llama.cpp` (`http://127.0.0.1:8080`) in **Audio Copilot**. | Copilot connects to configured local endpoint, explains live diagnostics accurately, falls back cleanly when stopped, and only applies whitelisted repairs after confirmation. |
