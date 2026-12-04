# Changelog

All notable changes to **LIN4CRE Audio Studio** are documented in this file.
Release channel remains `development` (`VERSION=1.2.1-dev`) until physical Windows 10/11 hardware verification (`W1–W7`) is completed. See [`docs/ROADMAP.md`](docs/ROADMAP.md) for the path to `v2.0.0`.

## [1.2.1-dev] - 2026-12-04 (Full-Folder & Multi-File Music Library Import)

### Added
- **Full-Folder Music Library Import (`src/library/library.{h,cpp}`, `src/server/studio_server.cpp`, `ui/`)**:
  - Added **Add Folder...** (`POST /api/library/pick-folder` via native Windows `IFileOpenDialog` `FOS_PICKFOLDERS` + `POST /api/library/import-folder`) with **Include subfolders** toggle (`recursive`, on by default).
  - Automatically skips tracks already in the library (`skipped_existing`), sorts tracks deterministically, preserves folder-path auto-detection if pasted directly into the path box, and upgrades **Browse File...** (`POST /api/library/pick-file`) to support selecting multiple audio files at once.
- **Windows Unicode Audio Path Fix (`src/audio/engine.cpp`, `src/library/library.cpp`)**:
  - Switched WAV, MP3, and FLAC decoding (`dr_wav`, `dr_mp3`, `dr_flac`) and filesystem path conversion on Windows to UTF-16 wide APIs so songs and folders with accents or non-ASCII characters import cleanly.

## [1.2.0-dev] - 2026-11-29 (Bluetooth HFP Auto-Guard, BT Latency Memory & Live Speaker Meters)

### Added
- **Bluetooth Hands-Free (HFP) Auto-Guard (`src/copilot/copilot.cpp`, `src/main.cpp`, `src/library/library.{h,cpp}`, `ui/`)**:
  - Added `hfp_auto_guard` setting (enabled by default) and the safe repair action `fix_hfp_guard` (**Switch to Stereo**) to automatically disable low-bandwidth `16 kHz` mono Hands-Free outputs and enable their matching Bluetooth Stereo (`A2DP`) sibling by `container_id` or device name.
  - Added an inline HFP warning banner in **Speakers & Sync** and a `HFP Auto-Guard` toggle next to `Follow Windows Default Output`.
- **Persistent Bluetooth Latency Memory (`src/library/library.{h,cpp}`, `src/server/studio_server.cpp`, `src/main.cpp`)**:
  - Persisted Bluetooth latency & alignment offsets in `settings.json` (`bt_latency_profiles`) keyed by normalized `container_id`, `aep_id`, and Bluetooth device name.
  - Automatically restores saved alignment (`bt_latency_source: "memory"`) on startup or when Bluetooth headphones reconnect under a new Windows WASAPI endpoint ID, displaying a **BT Memory Restored** badge in the UI.
- **Per-Speaker Live Output Level Meters (`src/audio/engine.{h,cpp}`, `src/server/studio_server.cpp`, `ui/`)**:
  - Added lock-free per-speaker `peak_left` / `peak_right` metering updated on every audio render pull and displayed live on every speaker card in **Speakers & Sync** and the **Now Playing** right rail.

## [1.1.1-dev] - 2026-11-29 (Bluetooth Clock Stability & Zero-Setup Troubleshooter)

### Fixed
- **Bluetooth Clock Jitter & Secondary Speaker Underruns (`src/audio/dsp.cpp`, `src/audio/engine.cpp`, `src/audio/wasapi_backend.cpp`)**:
  - Tightened `AudioClockTracker::push_sample()` window (`>= 1.0s`) and quartz drift bounds (`+/- 1,500 ppm` / `0.9985..1.0015`) so bursty Bluetooth A2DP `IAudioClock::GetPosition` ticks (previously seen as `-4609 ppm`) no longer poison the primary reference rate and starve secondary speakers (`3,678+` underruns).
  - Increased resampler target buffer headroom from `20 ms` to `45 ms` whenever either the primary capture source or target speaker is Bluetooth, and preserved exact idle fallback silence duration in `run_capture_loop`.
- **Zero-Setup Offline Audio Troubleshooter (`src/copilot/copilot.cpp`, `src/library/library.h`, `ui/`)**:
  - Switched default Troubleshooter mode to `"diagnostic_only"` (`Offline · Ready`) so users never need Ollama or any external AI to diagnose setup or speaker issues.
  - Added plain-English setup and multi-speaker diagnosis (detecting paused engine, muted output, high buffer underruns on enabled speakers, dual-Bluetooth radio contention, offline speakers, and Hands-Free profile) with one-click **Re-Sync Audio Speakers** and **Play Test Chime** actions.
  - Moved optional local AI (`Ollama` / `llama.cpp`) settings into a collapsed **Optional: Connect Local AI** `<details>` panel and moved raw diagnostic telemetry into a collapsible **Technical Diagnostics** section.
  - Added an inline **Dual-Bluetooth / Dropout** guidance banner in **Speakers & Sync** and ensured the sidebar Bluetooth badge accurately shows active Bluetooth outputs (`N BT`).

## [1.1.0-dev] - 2026-11-29 (Speaker Scenes, Master Trim & Studio Ergonomics)

### Added
- **Speaker Scenes / Room Presets (`src/library/library.{h,cpp}`, `src/server/studio_server.cpp`, `ui/`)**: Save, apply, and delete named multi-speaker presets (`GET/POST /api/scenes`) capturing enabled speakers, per-speaker volumes, offsets, channel modes, clip protection, and `Follow Windows Default`, accessible both in **Speakers & Sync** and the **Now Playing** right rail.
- **Master Volume & Mute in Windows Audio Mirror (`src/audio/engine.{h,cpp}`)**: Applied lock-free `master_volume` and `master_muted` scaling in `LoopbackMirror` mode in addition to `StudioTransport`, with persistent master volume in `settings.json`.
- **Per-Speaker Clip Protection (`soft_limiter`)**: Exposed the DSP soft limiter switch (`soft_limiter`) per speaker card, persisted across restarts and speaker scenes.
- **Native Windows Audio File Picker (`POST /api/library/pick-file`)**: Added a **Browse...** button (`GetOpenFileNameW`) next to the audio file path input in **Music Library** for `.wav`, `.mp3`, and `.flac` files.
- **Keyboard Shortcuts**: Added `Space` (play/pause), `M` (master mute), `← / →` (±5s seek), and `P` (engine pause/resume) in the Studio UI.
- **Product Roadmap (`docs/ROADMAP.md`)**: Documented engineering milestones from `v1.1.0` through `v2.0.0`.

## [1.0.0-dev] - 2026-11-29 (Final Release Readiness Correction Pass)

### Security
- **Fail-closed OS CSPRNG session tokens (`src/server/studio_server.{h,cpp}`, `src/main.cpp`)**: Removed the `std::random_device` fallback; session token generation strictly requires OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX), failing closed with a clear startup diagnostic and refusing HTTP startup/API requests if CSPRNG fails.

### Audio Engine & Acoustic Calibration
- **QPC-anchored mic & render calibration timing (`src/audio/engine.{h,cpp}`, `src/audio/wasapi_backend.cpp`)**: Anchored calibration measurement to actual first probe emission QPC (`qpc_ns`) and `IAudioCaptureClient::GetBuffer` `pu64QPCPosition`, preserving `AUDCLNT_BUFFERFLAGS_SILENT` mic packet cadence and discarding stale pre-probe packets.
- **Residual alignment compensation & additive Apply / scoped Undo**: Calibration now accounts for normal-playback software scheduling/latency compensation (`StudioTransport` and `LoopbackMirror`) so measured offsets represent true residual alignment, supports positive and negative relative delays, adds residual offsets onto pre-existing user offsets without zeroing unrelated settings, and restricts Undo strictly to calibration timing fields on the two measured endpoints.

### Windows Verification, CI & Documentation
- **Honest tiered probe reporting (`src/main.cpp`, `.github/workflows/ci.yml`)**: `--verify-windows` now separates active vs inactive WASAPI render endpoints, active capture devices, connected vs paired-disconnected Bluetooth peripherals, and `bt_watcher` status (`watcher_running`, `initial_enumeration_complete`), classifying missing cloud-runner hardware as `UNAVAILABLE` (not `PASS`) while failing CI on genuine errors or non-zero exit codes.
- **Documentation sync**: Updated `docs/AUDIT_AND_PLAN.md` and `README.md` to match the current architecture and security/calibration behavior.
