#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

mkdir -p .build

echo "=== [1/3] Priority 1: Audio Engine & ASRC Hardware Clock Tests (ASan + UBSan) ==="
g++ -std=c++17 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  src/audio/formats.cpp src/audio/dsp.cpp src/audio/engine.cpp src/audio/bluetooth_discovery.cpp \
  src/core/core.cc tests/audio_engine_test.cpp \
  -lpthread -o .build/audio_engine_test
.build/audio_engine_test

echo "=== [2/3] Priority 2: Lyrics Core, LRC, Matching & Rate Limiter Tests (ASan + UBSan) ==="
g++ -std=c++17 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  src/core/core.cc tests/core_test.cc \
  -o .build/core_test
.build/core_test

echo "=== [3/3] Priority 3 & 4: Karaoke, Library, Security, Updater & Copilot Integration Tests (ASan + UBSan) ==="
g++ -std=c++17 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  src/audio/formats.cpp src/audio/dsp.cpp src/audio/engine.cpp src/audio/bluetooth_discovery.cpp \
  src/core/core.cc src/core/updater.cpp src/karaoke/vocal_processor.cpp src/library/library.cpp \
  src/copilot/copilot.cpp src/server/studio_server.cpp src/win/desktop_lyrics.cpp \
  tests/studio_integration_test.cpp \
  -lpthread -o .build/studio_integration_test
.build/studio_integration_test

echo "=== ALL AUTOMATED TEST SUITES PASSED ==="
