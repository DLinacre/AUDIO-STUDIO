$ErrorActionPreference = "Stop"

$ReleaseBase = "https://github.com/DLinacre/AUDIO-STUDIO/releases/download/v1.1.1-dev"
$SetupName = "LIN4CRE-AudioStudio-Setup.exe"
$SumsName = "SHA256SUMS.txt"

$WorkDir = Join-Path $env:TEMP "LIN4CRE-AudioStudio-Installer"
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

$SetupPath = Join-Path $WorkDir $SetupName
$SumsPath = Join-Path $WorkDir $SumsName

Write-Host "Downloading $SetupName (v1.1.1-dev)..." -ForegroundColor Cyan
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Invoke-WebRequest -Uri "$ReleaseBase/$SetupName" -OutFile $SetupPath -UseBasicParsing
Invoke-WebRequest -Uri "$ReleaseBase/$SumsName" -OutFile $SumsPath -UseBasicParsing

$ActualHash = (Get-FileHash -LiteralPath $SetupPath -Algorithm SHA256).Hash.ToLowerInvariant()
$SumsContent = Get-Content -LiteralPath $SumsPath -Raw
if ($SumsContent -notmatch "$ActualHash\s+LIN4CRE-AudioStudio-Setup\.exe") {
    throw "SHA-256 verification failed for $SetupName (got $ActualHash)."
}

Write-Host "SHA-256 verified ($ActualHash). Launching installer..." -ForegroundColor Green
Start-Process -FilePath $SetupPath
