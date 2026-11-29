# LIN4CRE Audio Studio

**LIN4CRE Audio Studio** unifies three LIN4CRE projects into a single native C++17 Windows x64 desktop application (`AudioStudio.exe`):

1. **Multi-Speaker Audio Synchronization** (from `LIN4CRE/dual-audio-synchronizer`): Hardware `IAudioClock` + QPC crystal-drift tracking, continuous Cubic Hermite ASRC across mixed sample rates (`44.1 kHz` / `48 kHz` / `96 kHz`), WASAPI shared event-driven audio (`Pcm16`, `Pcm24`, `Pcm32`, `Float32`, surround downmix), natural unity-gain stereo bypass by default, OS/WinRT AEP + `ContainerId` Bluetooth discovery (`bt_watcher.ps1` + `BluetoothFindFirstRadio`), Reference+Target O(N log N) FFT acoustic chirp calibration with Undo, and automatic Bluetooth/sleep recovery (`WS_POPUP` top-level `RegisterDeviceNotificationW`).
2. **Desktop Wallpaper Lyrics & SMTC** (from `LIN4CRE/Youtube-Lyrics`): Windows SMTC media tracking, polite rate-limited LRCLIB client (`Retry-After` aware) with strict artist/title/duration/edition matching, Enhanced LRC word/syllable interpolation, and transparent click-through `Progman`/`WorkerW` wallpaper rendering with truthful diagnostic reporting.
3. **Karaoke Studio, Library & Party Queue** (from `LIN4CRE/karaoke-pulse`): Single authoritative transport clock driving original/instrumental mix, live microphone FX & YIN pitch detection, lock-free async WAV recording with dropped-frame tracking, honest Linkwitz-Riley 150 Hz + Mid-Side **Centre-Vocal Reduction** (never copying original audio on failure), persistent music library & party queue, and a security-hardened `127.0.0.1` web UI host.
4. **Optional Local AI Audio Copilot**: Works 100% offline using built-in deterministic diagnostics, with optional local Ollama / `llama.cpp` (`qwen3.5:0.8b` / `qwen3:1.7b`), Windows SAPI speech, and optional Windows local `whisper.cpp` transcription (120s watchdog, clearly labeled unverified until reviewed).

---

## Unified Sections

1. **Now Playing** — Authoritative transport clock, speed/pitch, vocal balance, live 64-band FFT spectrum, and synchronized lyrics.
2. **Audio Routing** — Multi-speaker WASAPI endpoints, explicit latency breakdown (`WASAPI + Bluetooth + User Offset + Drift`), channel mode, optional Hearing Clarity DSP (OFF by default), and stereo sync test chime.
3. **Desktop Lyrics** — Transparent click-through wallpaper overlay control, honest attachment diagnostics, LRCLIB search, and global/per-song sync offsets.
4. **Karaoke Studio** — Centre-vocal reduction, live mic pitch & FX, and WAV recording.
5. **Library & Queue** — Local WAV/MP3/FLAC import, persistent library, party queue, and metadata-only curated reference catalog.
6. **Audio Copilot** — Live diagnostic explanations and user-confirmed safe 1-click repairs.
7. **Diagnostics & Settings** — Live hardware drift, buffer depth, underruns, recovery counters, and UI themes.

---

## Building & Testing

### Linux (Automated Tests + UI Smoke + Windows x64 Cross-Compilation)
```bash
node --check ui/app.js && node tests/ui_smoke_test.mjs   # Headless DOM/UI smoke test (jsdom)
bash scripts/test.sh                                      # Runs all 3 ASan + UBSan C++ test suites
bash scripts/build.sh                                     # Runs tests, compiles dist/AudioStudio.exe, packages dist/LIN4CRE-AudioStudio-win64.zip
```

### Windows 10/11 (Native Build & Headless Probe)
```powershell
.\scripts\build.ps1
.\scripts\verify_windows.ps1 -WithChime -Interactive
```

`AudioStudio.exe --verify-windows` distinguishes missing headless/runner hardware (`UNAVAILABLE`) from genuine application errors (`FAIL`) and never claims physical speaker, microphone, Bluetooth, SMTC, or desktop-overlay acceptance without manual confirmation. See [docs/WINDOWS_VERIFICATION.md](docs/WINDOWS_VERIFICATION.md) and [docs/ARCHITECTURE_AUDIO_SYNC.md](docs/ARCHITECTURE_AUDIO_SYNC.md) for the exact test matrix and synchronization design.

---

## Security & Privacy

- Embedded HTTP server binds strictly to `127.0.0.1` with a fail-closed 256-bit OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX) per-session `X-Studio-Token` — refusing startup if the OS CSPRNG fails.
- Enforces `Host` validation, `Origin` / `Sec-Fetch-Site` rejection (no wildcard CORS), strict path-traversal rejection, and concurrency limits.
- Zero telemetry, zero mandatory cloud accounts, and non-destructive migration of existing `Youtube-Lyrics` / `DualAudioSynchronizer` user settings.

---

## License

MIT License — see [LICENSE](LICENSE) and [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
