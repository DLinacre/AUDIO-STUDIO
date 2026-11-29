# Changelog

All notable changes to **LIN4CRE Audio Studio** are documented in this file.
Release channel remains `development` (`VERSION=1.0.0-dev`) until physical Windows 10/11 hardware verification (`W1–W7`) is completed.

## [1.0.0-dev] - 2026-11-29 (Final Release Readiness Correction Pass)

### Security
- **Fail-closed OS CSPRNG session tokens (`src/server/studio_server.{h,cpp}`, `src/main.cpp`)**: Removed the `std::random_device` fallback; session token generation strictly requires OS CSPRNG (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX), failing closed with a clear startup diagnostic and refusing HTTP startup/API requests if CSPRNG fails.

### Audio Engine & Acoustic Calibration
- **QPC-anchored mic & render calibration timing (`src/audio/engine.{h,cpp}`, `src/audio/wasapi_backend.cpp`)**: Anchored calibration measurement to actual first probe emission QPC (`qpc_ns`) and `IAudioCaptureClient::GetBuffer` `pu64QPCPosition`, preserving `AUDCLNT_BUFFERFLAGS_SILENT` mic packet cadence and discarding stale pre-probe packets.
- **Residual alignment compensation & additive Apply / scoped Undo**: Calibration now accounts for normal-playback software scheduling/latency compensation (`StudioTransport` and `LoopbackMirror`) so measured offsets represent true residual alignment, supports positive and negative relative delays, adds residual offsets onto pre-existing user offsets without zeroing unrelated settings, and restricts Undo strictly to calibration timing fields on the two measured endpoints.

### Windows Verification, CI & Documentation
- **Honest tiered probe reporting (`src/main.cpp`, `.github/workflows/ci.yml`)**: `--verify-windows` now separates active vs inactive WASAPI render endpoints, active capture devices, connected vs paired-disconnected Bluetooth peripherals, and `bt_watcher` status (`watcher_running`, `initial_enumeration_complete`), classifying missing cloud-runner hardware as `UNAVAILABLE` (not `PASS`) while failing CI on genuine errors or non-zero exit codes.
- **Documentation sync**: Updated `docs/AUDIT_AND_PLAN.md` and `README.md` to match the current architecture and security/calibration behavior.
