$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

New-Item -ItemType Directory -Force -Path ".build\win", "dist" | Out-Null

if (Get-Command clang++ -ErrorAction SilentlyContinue) {
    $CXX = "clang++"
} elseif (Get-Command g++ -ErrorAction SilentlyContinue) {
    $CXX = "g++"
} else {
    throw "No clang++ or g++ found in PATH. Install MSYS2 MinGW64 / LLVM or use scripts/build.sh with Zig."
}

$RC = if (Get-Command windres -ErrorAction SilentlyContinue) { "windres" } elseif (Get-Command llvm-rc -ErrorAction SilentlyContinue) { "llvm-rc" } else { $null }
$ResArgs = @()
if ($RC -eq "windres") {
    & windres src\win\app.rc -O coff -o .build\win\app.res
    $ResArgs = @(".build\win\app.res")
}

& $CXX -std=c++17 -O2 -Wall -Wextra `
  src\audio\formats.cpp src\audio\dsp.cpp src\audio\engine.cpp src\audio\wasapi_backend.cpp `
  src\core\core.cc src\karaoke\vocal_processor.cpp src\library\library.cpp `
  src\copilot\copilot.cpp src\server\studio_server.cpp src\win\desktop_lyrics.cpp `
  src\main.cpp @ResArgs `
  -DNOMINMAX -mwindows `
  -lole32 -luuid -lavrt -lwinmm -lwinhttp -lgdiplus -lgdi32 -luser32 -lws2_32 -ldwmapi -lshell32 -lsapi `
  -o dist\AudioStudio.exe

Write-Host "Built dist\AudioStudio.exe successfully."
