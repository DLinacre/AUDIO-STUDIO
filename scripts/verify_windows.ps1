param(
    [switch]$WithChime,
    [switch]$Interactive
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path (Join-Path $Root "AudioStudio.exe"))) {
    $ExePath = Join-Path $Root "dist\AudioStudio.exe"
} else {
    $ExePath = Join-Path $Root "AudioStudio.exe"
}

if (-not (Test-Path $ExePath)) {
    throw "AudioStudio.exe not found. Run scripts\build.ps1 or extract LIN4CRE-AudioStudio-win64.zip first."
}

$ReportFile = Join-Path (Split-Path -Parent $ExePath) "windows_verification_report.txt"
$ArgsList = @("--verify-windows", "--report", $ReportFile)
if ($WithChime) { $ArgsList += "--with-chime" }

Write-Host "Running automated Windows WASAPI / Desktop Lyrics / Localhost Server probe..."
$proc = Start-Process -FilePath $ExePath -ArgumentList $ArgsList -Wait -PassThru -NoNewWindow
if (Test-Path $ReportFile) {
    Write-Host ""
    Get-Content $ReportFile
}

if ($proc.ExitCode -ne 0) {
    Write-Warning "Automated probe exited with code $($proc.ExitCode). Check WASAPI endpoints above."
}

if ($Interactive) {
    Write-Host ""
    Write-Host "=== Interactive Windows Hardware Verification Checklist (W1-W7) ==="
    $checks = @(
        @{ Id = "W1"; Prompt = "Did wired + Bluetooth speakers play the Sync Test Chime with 0 underruns?" },
        @{ Id = "W2"; Prompt = "Did mixed 44.1 kHz + 48 kHz outputs remain synchronized without pitch warble?" },
        @{ Id = "W3"; Prompt = "Did Bluetooth disconnect/reconnect and Sleep/Wake recover automatically?" },
        @{ Id = "W4"; Prompt = "Did Windows SMTC detect Spotify/YouTube/Apple Music playback?" },
        @{ Id = "W5"; Prompt = "Did Desktop Lyrics attach behind desktop icons (or honestly report WorkerW failure)?" },
        @{ Id = "W6"; Prompt = "Did Karaoke Studio Centre-Vocal Reduction, Mic Pitch, and WAV recording work?" },
        @{ Id = "W7"; Prompt = "Did optional Local AI Copilot (or Deterministic Diagnostics) answer accurately?" }
    )
    $results = @()
    foreach ($c in $checks) {
        $ans = Read-Host "$($c.Id): $($c.Prompt) [y/n/skip]"
        $results += "$($c.Id): $ans - $($c.Prompt)"
    }
    Add-Content -Path $ReportFile -Value "`nInteractive Hardware Checklist:`n$($results -join "`n")"
    Write-Host "Saved full verification report to $ReportFile"
}

exit $proc.ExitCode
