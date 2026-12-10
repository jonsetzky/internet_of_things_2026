# Opens the ESP32 serial monitor at 115200 baud. Usage: .\scripts\monitor.ps1 PORT (or set $env:PORT).
param([string]$Port = $env:PORT)

if (-not $Port) {
    Write-Host 'Usage: .\scripts\monitor.ps1 PORT, for example COM4. Run arduino-cli board list to find it.'
    exit 1
}
arduino-cli monitor --port $Port --config baudrate=115200
exit $LASTEXITCODE
