# LIN4CRE Audio Studio

Play music across multiple Windows speakers in sync, show transparent lyrics on your desktop wallpaper, and sing karaoke with live microphone controls — all in one standalone Windows 64-bit desktop app with no separate runtimes to install.

**Current status:** Pre-release (`1.2.1-dev` / `development`). Automated unit, integration, UI smoke, cross-compile, native Windows build, and headless launch checks pass. Physical Windows 10/11 hardware testing with real speakers, Bluetooth devices, and microphones is still pending. See the [Roadmap to v2.0](docs/ROADMAP.md) for upcoming milestones.

---

## Downloads & Setup (Windows 10 / 11 64-bit)

- **[Download Windows Installer (`LIN4CRE-AudioStudio-Setup.exe`)](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.2.1-dev/LIN4CRE-AudioStudio-Setup.exe)** *(Recommended)* — Guided Windows installer with zero extra DLLs or runtimes required. Installs `AudioStudio.exe` and all UI/script assets cleanly and adds Start Menu & Desktop shortcuts.
- **[Setup & Download Website (Vercel)](https://lin4cre-audio-studio.vercel.app)** — Web download portal, changelog, honesty matrix & 3-step Windows setup guide.
- **[Download Windows x64 Portable ZIP (`LIN4CRE-AudioStudio-win64.zip`)](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.2.1-dev/LIN4CRE-AudioStudio-win64.zip)** — Portable archive (extract the full folder before launching `AudioStudio.exe`).
- **[Download SHA-256 Checksums (`SHA256SUMS.txt`)](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.2.1-dev/SHA256SUMS.txt)** &middot; **[Auto-Updater Metadata (`version.json`)](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.2.1-dev/version.json)**
- **[Product Roadmap (v1.0 → v2.0)](docs/ROADMAP.md)** &middot; **[Changelog](CHANGELOG.md)**
- **[♥ Show Support on PayPal (`paypal.me/dlinacre16`)](https://www.paypal.me/dlinacre16)** — Free forever: no ads, no paid tier, no account, nothing locked.
- **[View All Releases](https://github.com/DLinacre/AUDIO-STUDIO/releases)**
- **[View Build and Test Results](https://github.com/DLinacre/AUDIO-STUDIO/actions)**

### Verified In-App Auto-Updater
Audio Studio includes a built-in updater in **Diagnostics & Settings** (and the System Tray menu):
- Queries GitHub Releases for `version.json` on startup (and on demand),
- Downloads `LIN4CRE-AudioStudio-Setup.exe` only from official `https://github.com/DLinacre/AUDIO-STUDIO/releases/download/...` URLs,
- Verifies exact byte length and FIPS 180-4 **SHA-256** digest before running silent upgrade (`/SILENT /SUPPRESSMSGBOXES /NORESTART`) and relaunching, deleting any partial or mismatched download.

---

## Screenshots

These screenshots were captured directly from the live `AudioStudio.exe` interface running in headless Windows CI (where no physical speakers, Bluetooth adapter, or Explorer desktop wallpaper layer are attached, so those status badges honestly report unavailable/standby states).

![LIN4CRE Audio Studio Now Playing interface showing transport controls, lyrics stage, vocal deck, and status rail](docs/screenshots/01-now-playing.png)
*Main Now Playing view with transport controls, synchronized lyrics stage, pitch/speed/vocal balance sliders, and live status rail.*

---

## What Audio Studio Actually Does

LIN4CRE Audio Studio combines three tools into a single native Windows application:

1. **Multi-Speaker Audio Routing:** Sends audio to multiple wired, USB, and Bluetooth speakers simultaneously while continuously correcting clock drift across different sample rates (`44.1 kHz`, `48 kHz`, `96 kHz`).
2. **Desktop Wallpaper Lyrics:** Displays time-synced lyrics transparently behind your desktop icons (`Progman` / `WorkerW`) using Windows media session detection (SMTC) or the built-in player.
3. **Karaoke & Local Library:** Plays local `.wav`, `.mp3`, and `.flac` files with independent pitch shifting and playback speed, built-in centre-vocal reduction, live microphone effects with pitch readout, and WAV recording.

---

## Main Features in Plain English

### Synchronized Multi-Speaker Playback & Calibration
- **Two routing modes:** **System Loopback Mirror** captures whatever Windows is currently playing and mirrors it to extra speakers; **Studio Transport** plays tracks directly from Audio Studio so faster wired speakers can be delayed to line up with slower Bluetooth speakers.
- **Natural sound by default:** Starts with flat unity-gain stereo bypass (no forced EQ or mono blending). Optional Hearing Clarity EQ and channel modes (`Stereo`, `Mono`, `Left Only`, `Right Only`) are available per speaker.
- **Microphone delay calibration:** Plays a short isolated test chirp to a reference speaker and a target speaker, measures the remaining timing difference with a microphone, and lets you apply or undo the offset with one click.

![Audio Routing tab showing engine mode toggles, Bluetooth discovery banner, and Reference/Target microphone calibration controls](docs/screenshots/02-audio-routing.png)
*Audio Routing tab with engine mode controls, Bluetooth auto-discovery status, and Reference/Target microphone calibration.*

### Desktop Lyrics & Media Tracking
- **Follows Windows media or the built-in player:** Works with external media apps (via Windows SMTC) or local tracks played in Audio Studio.
- **LRCLIB search & manual `.lrc` editor:** Look up synced lyrics or paste your own `.lrc` / plain text lyrics and adjust per-song or global timing offsets (`-100ms` / `+100ms`).
- **Transparent overlay honesty:** Click-through wallpaper rendering refuses to fall back to an opaque window if Windows Explorer or third-party wallpaper software blocks `WorkerW`.

![Desktop Lyrics tab showing Windows Desktop Wallpaper Overlay settings and LRCLIB search/editor](docs/screenshots/03-desktop-lyrics.png)
*Desktop Lyrics settings, transparent wallpaper overlay status, and LRCLIB lookup/manual editor.*

### Karaoke Studio & Local Library
- **Independent pitch and speed:** Change key (`-6` to `+6` semitones) without changing song tempo, or adjust playback speed (`0.75x` to `1.25x`).
- **Honest vocal reduction:** Uses phase-aligned Linkwitz-Riley 150 Hz crossover + mid-side reduction to suppress centred vocals while preserving bass. It never silently substitutes the original audio if processing fails.
- **Live microphone & WAV recording:** Add Clean/Studio/Arena/Radio presets, monitor live musical note pitch, and record performances to WAV.
- **Optional local tools:** Supports an optional user-installed `whisper-cli.exe` for offline lyric drafts and an optional local Ollama / `llama.cpp` endpoint (or 100% offline diagnostics) in Audio Copilot.

![Karaoke Studio tab showing live microphone pitch monitor, mic FX presets, WAV recording, and vocal reduction/Whisper options](docs/screenshots/04-karaoke-studio.png)
*Karaoke Studio with microphone effects, live pitch monitor, WAV recording, and optional local Whisper configuration.*

---

## Requirements and Compatibility

- **Operating System:** Windows 10 or Windows 11 (64-bit / x64)
- **Browser / UI Host:** Built-in Windows Microsoft Edge / WebView2 (opens automatically on `127.0.0.1`)
- **Audio Hardware:** Any standard Windows WASAPI speakers/headphones (wired, USB, or Bluetooth). A microphone is only required if you use Karaoke Mic input or Microphone Delay Calibration.
- **Runtime Dependencies:** None required (all audio DSP, HTTP server, and UI assets are self-contained inside the portable ZIP).

---

## Installation

### Option 1: Windows Installer (Recommended)
1. Download **[LIN4CRE-AudioStudio-Setup.exe](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.0-dev/LIN4CRE-AudioStudio-Setup.exe)** (or open the **[Vercel setup page](https://lin4cre-audio-studio.vercel.app)**).
2. Double-click `LIN4CRE-AudioStudio-Setup.exe`. If Windows Defender SmartScreen warns about an unsigned pre-release executable, click **More info** -> **Run anyway**.
3. Follow the Setup wizard to install everything automatically and create Desktop & Start Menu shortcuts.

### Option 2: Portable ZIP
1. Download **[LIN4CRE-AudioStudio-win64.zip](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.0-dev/LIN4CRE-AudioStudio-win64.zip)**.
2. *(Optional)* Verify checksums against **[SHA256SUMS.txt](https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.0.0-dev/SHA256SUMS.txt)** in PowerShell:
   ```powershell
   Get-FileHash .\LIN4CRE-AudioStudio-Setup.exe -Algorithm SHA256
   Get-FileHash .\LIN4CRE-AudioStudio-win64.zip -Algorithm SHA256
   ```
3. Right-click the ZIP file, choose **Extract All...**, and extract the full folder before opening `AudioStudio.exe` (do not run it directly inside Windows Explorer's unextracted ZIP preview).

---

## First Launch

1. Open the extracted folder and double-click **`Launch Audio Studio.bat`** (or **`AudioStudio.exe`**).
2. If Windows SmartScreen warns about an unsigned pre-release executable, click **More info** -> **Run anyway** (the binary is not code-signed with an EV certificate).
3. Audio Studio adds a tray icon to the Windows notification area and opens the control interface in a local app window (`http://127.0.0.1:<port>/?token=...`).
4. Keep the tray icon running while listening; right-click the tray icon to reopen the interface or exit cleanly.

---

## Basic Usage Guide

1. **Sync two or more speakers:**
   - Open **Audio Routing** and click **Scan Bluetooth & Audio Devices**.
   - Enable the outputs you want to hear together.
   - For aligned playback between wired and Bluetooth speakers, switch to **Studio Transport**, import or queue a song in **Music Library**, and either enter the Bluetooth speaker delay or run **Measure Relative Delay** with a microphone placed evenly between both speakers.
2. **Show lyrics on your desktop:**
   - Open **Desktop Lyrics** and choose **Behind Desktop Icons (Click-Through)**.
   - Play a song in Spotify/browser/Audio Studio, or search **LRCLIB** directly on that tab.
3. **Sing karaoke:**
   - Import a `.wav`, `.mp3`, or `.flac` track in **Music Library** and click **Create Instrumental**.
   - Switch to **Karaoke Studio** to enable your microphone, pick an FX preset, and record WAV audio.
4. **Inspect health & change themes:**
   - Open **Diagnostics** to view real-time hardware drift (`ppm`), buffer depth, underrun counters, switch UI themes (`Cosmic Neon`, `Velvet Gold`, `Midnight Minimal`, `Light Studio`), or export a scrubbed diagnostic report.

![Diagnostics & Settings tab showing live hardware clock telemetry table, report export, and UI theme selector](docs/screenshots/05-diagnostics-settings.png)
*Diagnostics & Settings tab with live per-endpoint telemetry, scrubbed report export, and UI theme selector.*

---

## Troubleshooting

- **Bluetooth speaker plays slightly behind wired speakers in System Loopback Mirror mode:** Windows outputs audio to your default primary device before Audio Studio's loopback capture sees it, so the OS primary output cannot be delayed retroactively in Mirror mode. Switch to **Studio Transport** for multi-speaker delay alignment.
- **No sound or missing speakers after waking Windows from sleep:** Click **Scan Bluetooth & Audio Devices** in **Audio Routing**, or check **Diagnostics** for endpoint state (`Disconnected` / `Recovering`).
- **Desktop lyrics overlay reports `failed` or `unavailable`:** Third-party live wallpaper apps (such as Wallpaper Engine) or headless/server Windows sessions can block Windows `WorkerW` creation. Audio Studio intentionally reports this honestly instead of covering your desktop with an opaque window.
- **Microphone delay calibration fails:** Make sure your microphone has Windows privacy permission enabled, is not muted, and is positioned where it can clearly pick up both speakers during the two test chirps.

---

## Known Limitations & Hardware Status

- **Physical Windows hardware acceptance (`W1–W7`) is not yet completed:** Automated Linux tests and headless Windows CI builds/probes pass, but real-world audible multi-speaker sync, Bluetooth sleep/wake recovery, live SMTC tracking, physical `WorkerW` wallpaper attachment, and live microphone/karaoke recording still need local testing on a physical Windows 10/11 PC. See [docs/WINDOWS_VERIFICATION.md](docs/WINDOWS_VERIFICATION.md).
- **Bluetooth air latency is not exposed by Windows drivers:** Windows reports software buffer latency, not internal Bluetooth headphone codec/RF delay, so Bluetooth delay defaults to `0.0 ms` until measured acoustically or set manually.
- **Centre-vocal reduction is DSP mid-side filtering, not AI stem separation:** Heavily panned backing vocals or reverb may remain partially audible.
- **Localhost security:** The embedded HTTP server binds strictly to `127.0.0.1` with a fail-closed 256-bit OS CSPRNG session token (`BCryptGenRandom` on Windows, `/dev/urandom` on POSIX), strict `Host`/`Origin`/`Sec-Fetch-Site` checks, and zero telemetry.

---

## Build & Verification (Developers)

### Linux (Automated Tests + UI Smoke + Windows x64 Cross-Compile)
```bash
node --check ui/app.js && node tests/ui_smoke_test.mjs
bash scripts/test.sh
bash scripts/build.sh
```

### Windows 10 / 11 (Native Build & Hardware Probe)
```powershell
.\scripts\build.ps1
.\scripts\verify_windows.ps1 -WithChime -Interactive
```

Technical details are documented in [docs/ARCHITECTURE_AUDIO_SYNC.md](docs/ARCHITECTURE_AUDIO_SYNC.md), [docs/WINDOWS_VERIFICATION.md](docs/WINDOWS_VERIFICATION.md), [docs/AUDIT_AND_PLAN.md](docs/AUDIT_AND_PLAN.md), and [CHANGELOG.md](CHANGELOG.md).

---

## Links & License

- **Releases:** https://github.com/DLinacre/AUDIO-STUDIO/releases
- **Source Code:** https://github.com/DLinacre/AUDIO-STUDIO
- **Issues & Bug Reports:** https://github.com/DLinacre/AUDIO-STUDIO/issues
- **CI Workflows:** https://github.com/DLinacre/AUDIO-STUDIO/actions
- **License:** MIT License — see [LICENSE](LICENSE) and [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
