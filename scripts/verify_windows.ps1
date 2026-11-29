param(
    [switch]$WithChime,
    [switch]$Interactive,
    [string]$JsonOut = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
if (Test-Path (Join-Path $Root "AudioStudio.exe")) {
    $ExePath = Join-Path $Root "AudioStudio.exe"
} else {
    $ExePath = Join-Path $Root "dist\AudioStudio.exe"
}

if (-not (Test-Path $ExePath)) {
    throw "AudioStudio.exe not found. Run scripts\build.ps1 or extract LIN4CRE-AudioStudio-win64.zip first."
}

$OutDir = Split-Path -Parent $ExePath
$ReportFile = Join-Path $OutDir "windows_verification_report.txt"
$ProbeJsonFile = "$ReportFile.json"
if ([string]::IsNullOrWhiteSpace($JsonOut)) {
    $JsonOut = Join-Path $OutDir "windows_verification_results.json"
}

$ArgsList = @("--verify-windows", "--report", $ReportFile)
if ($WithChime) { $ArgsList += "--with-chime" }

Write-Host "Running Windows probe (WASAPI enumeration, localhost HTTP server, WorkerW, local AI discovery)..."
Write-Host "NOTE: Device enumeration / server startup NEVER count as an audible audio pass or W1-W7 acceptance."
$proc = Start-Process -FilePath $ExePath -ArgumentList $ArgsList -Wait -PassThru -NoNewWindow
if (Test-Path $ReportFile) {
    Write-Host ""
    Get-Content $ReportFile
}

$probeData = $null
if (Test-Path $ProbeJsonFile) {
    $probeData = Get-Content $ProbeJsonFile -Raw | ConvertFrom-Json
}

$manualChecks = [ordered]@{
    W1_multi_speaker_sync    = @{ status = "NOT TESTED"; prompt = "Did wired + Bluetooth speakers play the Sync Test Chime with 0 underruns?" }
    W2_mixed_sample_rates    = @{ status = "NOT TESTED"; prompt = "Did mixed 44.1 kHz + 48 kHz outputs remain synchronized without pitch warble?" }
    W3_bt_sleep_recovery     = @{ status = "NOT TESTED"; prompt = "Did Bluetooth disconnect/reconnect and Sleep/Wake recover automatically?" }
    W4_smtc_media_detection  = @{ status = "NOT TESTED"; prompt = "Did Windows SMTC detect Spotify/YouTube/Apple Music playback with accurate lyric timing?" }
    W5_desktop_lyrics_visual = @{ status = "NOT TESTED"; prompt = "Did Desktop Lyrics attach behind desktop icons (or honestly report WorkerW failure)?" }
    W6_karaoke_mic_recording = @{ status = "NOT TESTED"; prompt = "Did Karaoke Studio Centre-Vocal Reduction, Mic Pitch, Pitch/Speed & WAV recording work?" }
    W7_local_ai_copilot      = @{ status = "NOT TESTED"; prompt = "Did optional Local AI Copilot (Ollama/llama.cpp or Offline Diagnostics) answer accurately?" }
}

if ($Interactive) {
    Write-Host ""
    Write-Host "=== Interactive Windows Hardware Verification Checklist (W1-W7) ==="
    Write-Host "Enter: p = PASS, f = FAIL, u = UNAVAILABLE, s = skip (NOT TESTED)"
    foreach ($key in @($manualChecks.Keys)) {
        $ans = (Read-Host "$key`: $($manualChecks[$key].prompt) [p/f/u/s]").Trim().ToLowerInvariant()
        $st = switch ($ans) {
            "p" { "PASS" }
            "pass" { "PASS" }
            "y" { "PASS" }
            "f" { "FAIL" }
            "fail" { "FAIL" }
            "n" { "FAIL" }
            "u" { "UNAVAILABLE" }
            "unavail" { "UNAVAILABLE" }
            default { "NOT TESTED" }
        }
        $manualChecks[$key].status = $st
    }
}

$probesOut = [ordered]@{}
if ($null -ne $probeData -and $null -ne $probeData.probes) {
    foreach ($p in $probeData.probes.PSObject.Properties) {
        $probesOut[$p.Name] = $p.Value
    }
} else {
    $probesOut["probe_execution"] = if ($proc.ExitCode -eq 0) { "PASS" } else { "FAIL" }
}

$manualOut = [ordered]@{}
foreach ($key in $manualChecks.Keys) {
    $manualOut[$key] = $manualChecks[$key].status
}

$summary = [ordered]@{
    timestamp_utc = (Get-Date).ToUniversalTime().ToString("o")
    exe_path      = $ExePath
    probe_exit    = $proc.ExitCode
    note          = "Automated probes do not mark W1-W7 passed; manual confirmation is required."
    probes        = $probesOut
    manual_checks = $manualOut
}
$summary | ConvertTo-Json -Depth 5 | Set-Content -Path $JsonOut -Encoding UTF8

Write-Host ""
Write-Host "=== Machine-Readable Summary ($JsonOut) ==="
foreach ($k in $probesOut.Keys) { Write-Host ("  [PROBE]  {0,-28} : {1}" -f $k, $probesOut[$k]) }
foreach ($k in $manualOut.Keys) { Write-Host ("  [MANUAL] {0,-28} : {1}" -f $k, $manualOut[$k]) }

exit $proc.ExitCode
