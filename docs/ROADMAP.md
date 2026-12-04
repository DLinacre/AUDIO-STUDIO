# LIN4CRE Audio Studio — Product & Engineering Roadmap (v1.0 → v2.0)

This roadmap charts the path from the initial `1.0.0-dev` foundation to `2.0.0`. Every milestone keeps the core design principles intact: **zero mandatory cloud accounts**, **natural unity-gain sound by default**, **honest hardware telemetry**, **fail-closed localhost security**, and **SHA-256 verified updates**.

---

## v1.0.0-dev — Core Foundation *(Shipped)*
- **Multi-Speaker WASAPI ASRC Engine:** Timer-driven loopback mirror + silent keepalive stream, `AUTOCONVERTPCM` fallback, continuous PI clock-drift compensation across mixed `44.1 / 48 / 96 kHz` hardware clocks, and Reference+Target acoustic microphone delay calibration with Undo.
- **Desktop Wallpaper Lyrics (`WorkerW`):** Transparent click-through rendering behind desktop icons, Windows SMTC media-session tracking, rate-limited LRCLIB lookup, and manual `.lrc` / offset editor.
- **Karaoke & Local Library:** Local `.wav` / `.mp3` / `.flac` import, independent pitch shifting & speed scaling, Linkwitz-Riley 150 Hz centre-vocal reduction, live YIN pitch monitor, mic FX presets, async WAV recording, and optional local Whisper / Ollama / `llama.cpp`.
- **Standalone Distribution:** Statically linked x64 Windows binary (zero runtime DLLs), Inno Setup installer (`LIN4CRE-AudioStudio-Setup.exe`), FIPS 180-4 SHA-256 auto-updater, and Vercel portal.

---

## v1.1.0 — Speaker Scenes, Master Trim & Studio Ergonomics *(Shipped in `v1.1.0-dev` / `v1.1.1-dev`)*
**Goal:** Make everyday multi-speaker switching, level matching, and local track importing effortless.

- **Speaker Scenes / Room Presets:** Save, apply, and delete named routing configurations (e.g., *Desk Only*, *Living Room Party*, *Late Night*) capturing enabled speakers, per-speaker volumes, delay offsets, channel modes, soft-limiter state, and `Follow Windows Default`.
- **Master Trim Across All Modes:** Apply Master Volume & Master Mute cleanly in **Windows Audio Mirror** mode as well as **Studio Player**, persisted across restarts.
- **Per-Speaker Clip Protection (`soft_limiter`):** Expose the DSP soft saturator/limiter toggle per speaker card for safe loud multi-speaker playback.
- **Native Windows Audio File Picker:** One-click **Browse...** button (`GetOpenFileNameW`) in **Music Library** for `.wav`, `.mp3`, and `.flac` files—no manual path typing required.
- **Keyboard Shortcuts:** `Space` (play/pause), `M` (master mute), and `← / →` (±5s seek) in the Studio UI.

---

## v1.2.0 — Physical Hardware Sign-Off & Bluetooth Profile Guardrails *(Software features shipped in `1.2.0-dev`; `W1–W7` sign-off pending)*
**Goal:** Add Bluetooth Hands-Free guardrails, persistent Bluetooth latency memory, and per-speaker live metering, then complete physical Windows 10/11 hardware verification (`W1–W7`) before switching to `stable`.

- **Bluetooth Hands-Free (HFP) Auto-Guard:** Detect when Windows activates low-bandwidth mono HFP (`16 kHz`) alongside A2DP stereo on the same headset/speaker and offer one-click guidance / auto-exclusion (`fix_hfp_guard`) to prevent robotic audio.
- **Persistent Bluetooth Latency Memory:** Remember calibrated or user-entered wireless latency keyed by Bluetooth `container_id` / `aep_id` / normalized device name (`bt_latency_profiles`) so reconnecting headphones automatically restores alignment (`bt_latency_source = "memory"`).
- **Per-Speaker Live Level Meters:** Real-time atomic peak meters (`peak_left`, `peak_right`) in both the Now Playing sidebar and every speaker card in **Speakers & Sync**.
- **Windows Hardware Acceptance (`W1–W7`):** Sign off real-world wired + USB + Bluetooth sync, sleep/wake recovery, live `WorkerW` wallpaper lyrics, and acoustic delay calibration on physical Windows 10/11 machines, switching `RELEASE_CHANNEL` to `stable`.

---

## v1.3.0 — Per-Speaker Parametric EQ, Sub/LFE Crossover & Live VU Meters
**Goal:** Turn any collection of mismatched speakers into a balanced, room-tuned sound system.

- **5-Band Parametric EQ per Output:** Custom low-shelf, peaking, and high-shelf filters per speaker with importable presets (*Flat*, *Desk Warmth*, *Vocal Presence*, *Night Mode*).
- **Speaker Crossover Routing (Sub / Satellite):** Optional configurable Linkwitz-Riley high-pass / low-pass crossover per speaker so a desktop speaker or bass unit can handle lows while satellite speakers handle mids/highs.
- **L/R Balance Pan & Polarity Invert:** Fix off-center room placement or out-of-phase speaker wiring directly per endpoint.
- **Per-Speaker Live Level Meters:** Real-time mini peak/clip meters on every speaker card in **Speakers & Sync**.

---

## v1.4.0 — Karaoke Pro: Dual Microphones & Enhanced LRC Word Highlighting
**Goal:** Elevate karaoke nights and desktop lyrics visual polish.

- **Dual Simultaneous Microphone Inputs:** Mix two USB/XLR microphones independently with per-mic gain, EQ, reverb send, and optional auto-ducking over music.
- **Enhanced LRC (`<mm:ss.xx>`) Word-by-Word Sweep:** Smooth syllable/word highlight progression in both the Web Studio lyrics stage and the `WorkerW` desktop overlay.
- **Multi-Monitor Desktop Lyrics Picker:** Choose primary monitor, all monitors, or a specific display, plus live drag-and-drop vertical position / margin adjustment.
- **Playlist & Auto-Queue Continuity:** Auto-advance through the party queue with optional crossfade between tracks.

---

## v1.5.0 — Opt-In LAN Party Remote & Optional Local AI Stems
**Goal:** Let guests queue songs from their phones on home Wi-Fi and support optional higher-grade stem separation.

- **Opt-In LAN Companion Remote (Disabled by Default):** User-toggled local-network server mode with QR-code pairing and short-lived session PINs so guests on the same Wi-Fi can browse the library, add tracks to the Party Queue, and view live lyrics without touching host settings.
- **Optional Local AI Stem Separation Plugin:** Allow users with an optional GPU/ONNX runtime pack (e.g., Demucs / MDX-Net) to generate cleaner vocal/instrumental stems offline while keeping built-in real-time Linkwitz-Riley vocal reduction zero-dependency.

---

## v2.0.0 — Per-App Audio Routing Matrix, Native WebView2 Shell & Spatial Audio
**Goal:** Full desktop audio routing control in a unified native application.

- **Per-App Windows Audio Session Routing (`IAudioSessionManager2`):** Route individual Windows apps to specific speakers—for example, Spotify/browser to Living Room speakers while keeping Discord/Game chat exclusively in headphones.
- **Embedded Native WebView2 Shell:** Replace the external `msedge --app` window with a single unified native Windows WebView2 window, customizable global media/hotkeys, and smooth minimize-to-tray behavior.
- **Synchronized Room Groups & Spatial Virtualization:** Named multi-room groups with group master faders, optional binaural/headphone crossfeed & room virtualization, and code-signed Windows installer (`2.0.0` stable).
