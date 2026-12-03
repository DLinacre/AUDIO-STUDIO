#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

PYTHON_BIN="${PYTHON_BIN:-/tmp/venv/bin/python}"
if ! "$PYTHON_BIN" -c "import ziglang" 2>/dev/null; then
  PYTHON_BIN="$(command -v python3)"
fi

bash scripts/test.sh

mkdir -p .build/win dist

echo "=== Compiling Windows x64 Resources ==="
"$PYTHON_BIN" -m ziglang rc src/win/app.rc .build/win/app.res

echo "=== Cross-Compiling Windows x64 GUI Binary (dist/AudioStudio.exe) ==="
"$PYTHON_BIN" -m ziglang c++ -target x86_64-windows-gnu -std=c++17 -O2 -Wall -Wextra -Werror \
  src/audio/formats.cpp src/audio/dsp.cpp src/audio/engine.cpp \
  src/audio/bluetooth_discovery.cpp src/audio/wasapi_backend.cpp \
  src/core/core.cc src/core/updater.cpp src/karaoke/vocal_processor.cpp src/library/library.cpp \
  src/copilot/copilot.cpp src/server/studio_server.cpp src/win/desktop_lyrics.cpp \
  src/main.cpp .build/win/app.res \
  -DNOMINMAX -Wl,--subsystem,windows \
  -lole32 -luuid -lavrt -lwinmm -lwinhttp -lgdiplus -lgdi32 -luser32 -lws2_32 -ldwmapi -lshell32 -lcomdlg32 -lsapi -lbthprops -lbcrypt \
  -o dist/AudioStudio.exe

echo "=== Verifying PE32+ x86-64 Windows GUI Header ==="
"$PYTHON_BIN" - <<'PY'
import os, struct, sys
p = "dist/AudioStudio.exe"
sz = os.path.getsize(p)
with open(p, "rb") as f:
    b = f.read(512)
pe_off = struct.unpack_from("<I", b, 0x3C)[0]
sig = b[pe_off:pe_off+4]
machine = struct.unpack_from("<H", b, pe_off+4)[0]
opt_magic = struct.unpack_from("<H", b, pe_off+24)[0]
subsys = struct.unpack_from("<H", b, pe_off+24+68)[0]
assert sig == b"PE\x00\x00", f"Bad PE signature: {sig}"
assert machine == 0x8664, f"Expected x86-64 (0x8664), got 0x{machine:x}"
assert opt_magic == 0x20B, f"Expected PE32+ (0x20b), got 0x{opt_magic:x}"
assert subsys == 2, f"Expected Windows GUI subsystem (2), got {subsys}"
print(f"Verified PE32+ x86-64 GUI executable: {p} ({sz} bytes)")
PY

PKG_DIR="dist/LIN4CRE-AudioStudio-win64"
rm -rf "$PKG_DIR"
mkdir -p "$PKG_DIR/ui" "$PKG_DIR/data" "$PKG_DIR/src/win" "$PKG_DIR/docs" "$PKG_DIR/scripts"
cp dist/AudioStudio.exe "$PKG_DIR/"
cp -r ui/* "$PKG_DIR/ui/"
cp data/catalog.json "$PKG_DIR/data/"
cp src/win/smtc.ps1 "$PKG_DIR/src/win/"
cp src/win/bt_watcher.ps1 "$PKG_DIR/src/win/"
cp scripts/verify_windows.ps1 "$PKG_DIR/scripts/"
cp LICENSE THIRD_PARTY_LICENSES.md README.md VERSION RELEASE_CHANNEL "$PKG_DIR/"
cp docs/WINDOWS_VERIFICATION.md docs/ARCHITECTURE_AUDIO_SYNC.md docs/ROADMAP.md "$PKG_DIR/docs/"

cat > "$PKG_DIR/Launch Audio Studio.bat" <<'BAT'
@echo off
cd /d "%~dp0"
start "" "%~dp0AudioStudio.exe"
BAT

(
  cd "$PKG_DIR"
  sha256sum AudioStudio.exe "Launch Audio Studio.bat" ui/* data/catalog.json src/win/* scripts/verify_windows.ps1 docs/* LICENSE THIRD_PARTY_LICENSES.md README.md VERSION RELEASE_CHANNEL > SHA256SUMS.txt
)

"$PYTHON_BIN" - <<'PY'
import os, zipfile
pkg = "dist/LIN4CRE-AudioStudio-win64"
out_zip = "dist/LIN4CRE-AudioStudio-win64.zip"
with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    for root, _, files in os.walk(pkg):
        for fn in sorted(files):
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, "dist")
            zf.write(full, rel)
print(f"Packaged {out_zip} ({os.path.getsize(out_zip)} bytes)")
PY
