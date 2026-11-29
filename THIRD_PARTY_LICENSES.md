# Third-Party Dependencies & Licence Inventory

All bundled components in LIN4CRE Audio Studio are permissive and compatible with the MIT License.

| Component | Source / Author | License | Usage |
| --- | --- | --- | --- |
| `dr_wav.h`, `dr_mp3.h`, `dr_flac.h` | David Reid (`mackron/dr_libs`) | Public Domain (Unlicense) / MIT-0 | In-process WAV, MP3, and FLAC audio decoding (`third_party/dr_libs/`) |
| `Youtube-Lyrics` core & Win32 desktop layer | LIN4CRE (`LIN4CRE/Youtube-Lyrics`) | MIT | Core JSON/LRC/track-matching/layout engine and Win32 WorkerW/Progman desktop layer |
| `Dual Audio Synchronizer` concepts & visualizers | LIN4CRE (`LIN4CRE/dual-audio-synchronizer`) | MIT | Multi-speaker concepts & DSP visualizer concepts (audio engine completely rewritten) |
| `KaraokePulse` UI & catalog | LIN4CRE (`LIN4CRE/karaoke-pulse`) | MIT | Karaoke UI workflows, curated track catalog, scoring & pitch ribbon |
| Zig / MinGW-w64 (build-time toolchain only) | Zig Software Foundation | MIT / Zlib / Apache-2.0 | Cross-compilation toolchain used to build Windows x64 binaries |
| Optional External User Tools (not bundled) | FFmpeg (LGPL/GPL), yt-dlp (Unlicense), Ollama / llama.cpp (MIT), whisper.cpp (MIT) | Respective open-source licences | Invoked only if installed/selected by the user; never silently bundled with incompatible GPL builds |
