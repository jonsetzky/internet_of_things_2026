# Uploads the last build to the ESP32. Usage: .\scripts\upload.ps1 PORT (or set $env:PORT).
param([string]$Port = $env:PORT)

if (-not $Port) {
    Write-Host 'Usage: .\scripts\upload.ps1 PORT, for example COM4. Run arduino-cli board list to find it.'
    exit 1
}
Push-Location (Join-Path $PSScriptRoot '..')
try {
    arduino-cli upload --fqbn 'esp32:esp32:esp32:PartitionScheme=huge_app' --port $Port --input-dir build/esp32 firmware
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
