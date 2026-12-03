$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

New-Item -ItemType Directory -Force -Path ".build\win", "dist" | Out-Null

if (-not [string]::IsNullOrWhiteSpace($env:CXX)) {
    $CXX = $env:CXX
} elseif (Get-Command g++ -ErrorAction SilentlyContinue) {
    $CXX = "g++"
} elseif (Get-Command clang++ -ErrorAction SilentlyContinue) {
    $CXX = "clang++"
} else {
    throw "No g++ or clang++ found in PATH. Install MSYS2 MinGW64 / LLVM or use scripts/build.sh with Zig."
}

$RC = if (Get-Command windres -ErrorAction SilentlyContinue) { "windres" } elseif (Get-Command llvm-rc -ErrorAction SilentlyContinue) { "llvm-rc" } else { $null }
$ResArgs = @()
if ($RC -eq "windres") {
    $ErrorActionPreference = "Continue"
    & windres src\win\app.rc -O coff -o .build\win\app.res
    $rcExit = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    if ($rcExit -ne 0) { throw "windres failed with exit code $rcExit" }
    $ResArgs = @(".build\win\app.res")
} elseif ($RC -eq "llvm-rc") {
    $ErrorActionPreference = "Continue"
    & llvm-rc /fo .build\win\app.res src\win\app.rc
    $rcExit = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    if ($rcExit -ne 0) { throw "llvm-rc failed with exit code $rcExit" }
    $ResArgs = @(".build\win\app.res")
}

$ErrorActionPreference = "Continue"
& $CXX -std=c++17 -O2 -Wall -Wextra -Werror `
  src\audio\formats.cpp src\audio\dsp.cpp src\audio\engine.cpp `
  src\audio\bluetooth_discovery.cpp src\audio\wasapi_backend.cpp `
  src\core\core.cc src\core\updater.cpp src\karaoke\vocal_processor.cpp src\library\library.cpp `
  src\copilot\copilot.cpp src\server\studio_server.cpp src\win\desktop_lyrics.cpp `
  src\main.cpp @ResArgs `
  -DNOMINMAX -mwindows -static -static-libgcc -static-libstdc++ `
  -lole32 -luuid -lavrt -lwinmm -lwinhttp -lgdiplus -lgdi32 -luser32 -lws2_32 -ldwmapi -lshell32 -lcomdlg32 -lsapi -lbthprops -lbcrypt `
  -o dist\AudioStudio.exe
$cxxExit = $LASTEXITCODE
$ErrorActionPreference = "Stop"
if ($cxxExit -ne 0) { throw "$CXX failed with exit code $cxxExit" }

if (Get-Command objdump -ErrorAction SilentlyContinue) {
    $dllImports = (& objdump -p dist\AudioStudio.exe | Select-String "DLL Name:") -join "`n"
    Write-Host "Imported DLLs:`n$dllImports"
    if ($dllImports -match "libstdc\+\+|libgcc|libwinpthread|msys-") {
        throw "AudioStudio.exe must be statically linked without MinGW runtime DLL dependencies!"
    }
}

$PkgDir = Join-Path $Root "dist\LIN4CRE-AudioStudio-win64"
if (Test-Path $PkgDir) { Remove-Item -Recurse -Force $PkgDir }
New-Item -ItemType Directory -Force -Path `
    (Join-Path $PkgDir "ui"), `
    (Join-Path $PkgDir "data"), `
    (Join-Path $PkgDir "src\win"), `
    (Join-Path $PkgDir "docs"), `
    (Join-Path $PkgDir "scripts") | Out-Null

Copy-Item "dist\AudioStudio.exe" -Destination $PkgDir
Copy-Item "ui\*" -Destination (Join-Path $PkgDir "ui") -Recurse
Copy-Item "data\catalog.json" -Destination (Join-Path $PkgDir "data")
Copy-Item "src\win\smtc.ps1" -Destination (Join-Path $PkgDir "src\win")
Copy-Item "src\win\bt_watcher.ps1" -Destination (Join-Path $PkgDir "src\win")
Copy-Item "scripts\verify_windows.ps1" -Destination (Join-Path $PkgDir "scripts")
Copy-Item "docs\WINDOWS_VERIFICATION.md", "docs\ARCHITECTURE_AUDIO_SYNC.md", "docs\ROADMAP.md" -Destination (Join-Path $PkgDir "docs")
Copy-Item "LICENSE", "THIRD_PARTY_LICENSES.md", "README.md", "VERSION", "RELEASE_CHANNEL" -Destination $PkgDir

$LaunchBat = @"
@echo off
cd /d "%~dp0"
start "" "%~dp0AudioStudio.exe"
"@
Set-Content -Path (Join-Path $PkgDir "Launch Audio Studio.bat") -Value $LaunchBat -Encoding ASCII

$HashFiles = Get-ChildItem -Path $PkgDir -Recurse -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } | Sort-Object FullName
$HashLines = foreach ($f in $HashFiles) {
    $rel = $f.FullName.Substring($PkgDir.Length + 1).Replace('\', '/')
    $h = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$h  $rel"
}
Set-Content -Path (Join-Path $PkgDir "SHA256SUMS.txt") -Value $HashLines -Encoding ASCII

$ZipPath = Join-Path $Root "dist\LIN4CRE-AudioStudio-win64.zip"
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path "$PkgDir" -DestinationPath $ZipPath -CompressionLevel Optimal

Write-Host "Built standalone package: $PkgDir"
Write-Host "Built archive: $ZipPath"
