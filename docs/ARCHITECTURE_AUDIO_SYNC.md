# LIN4CRE Audio Studio — Audio Synchronization & Bluetooth Architecture Notes

## 1. Engine Modes & Synchronization Guarantees

### Studio Transport Mode (Single Authoritative Clock)
- **What it guarantees**: Audio Studio owns the single authoritative playback timeline (`AudioEngine::step_studio_transport`). All wired, USB, and Bluetooth endpoints pull from synchronized per-endpoint ring buffers fed from that single source clock.
- **Delay Alignment**: Because Audio Studio controls when audio enters every enabled endpoint, it can pre-delay faster wired outputs to match slower Bluetooth or manual offsets (`max_pipeline_ms - endpoint_pipeline_ms`), plus continuously compensate crystal drift via Hermite 4-point ASRC (`ContinuousResampler` + PI loop).
- **Independent Pitch & Speed**: Speed (`0.75x–1.25x`) uses WSOLA time-scale modification (`StereoPitchShifter` / `WsolaTimeScaler`), while Pitch (`-12..+12` semitones) uses WSOLA time-stretching paired with Hermite resampling so song duration stays invariant across pitch shifts.

### System Loopback Mirror Mode (OS Mix Capture)
- **Physical & Windows OS Limits**: In `LoopbackMirror` mode, Windows is already playing the primary system output directly from external apps (browsers, Spotify, games) to the primary WASAPI endpoint. Audio Studio captures that mix via WASAPI loopback (`AUDCLNT_STREAMFLAGS_LOOPBACK`).
- **Why Primary Cannot Be Retroactively Delayed**: External apps write directly to the primary hardware buffer before Audio Studio's loopback capture sees the audio. Audio Studio therefore **cannot** delay the primary OS output behind a slower Bluetooth speaker in `LoopbackMirror` mode. Secondary mirrored endpoints follow the captured loopback clock with ASRC drift correction, and users needing exact multi-speaker delay alignment across mixed wired + Bluetooth outputs should switch to **Studio Transport**.

## 2. Bluetooth Latency & Hardware Clock Drift Uncertainty
- **Driver-Reported Latency vs Physical Air Latency**: Windows `IAudioClient::GetStreamLatency()` and `GetCurrentPadding()` report the software/WASAPI ring buffer latency, **not** the internal Bluetooth A2DP encoder/RF/headphone DSP buffer (typically 120–260 ms depending on SBC/AAC/aptX negotiation and RF conditions).
- **Hands-Free (HFP/AG) Profile**: Bluetooth Hands-Free Voice endpoints run narrowband mono speech codecs (`8–16 kHz`) and conflict with A2DP stereo playback when active. Audio Studio flags Hands-Free endpoints clearly (`is_hands_free`) and avoids auto-enabling them for music playback.
- **Acoustic Microphone Calibration**: Because Bluetooth codec latency is opaque to the OS API, Audio Studio provides real microphone acoustic calibration (`/api/routing/calibrate`): it emits a swept sine chirp on the selected target output, captures live audio from the chosen Windows microphone, computes normalized cross-correlation against the reference chirp, reports delay in ms + correlation confidence, fails honestly if the microphone cannot hear the signal, and only applies the measured offset on explicit user confirmation.
