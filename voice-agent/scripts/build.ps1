# Compiles the firmware into build/esp32.
Push-Location (Join-Path $PSScriptRoot '..')
try {
    arduino-cli compile --fqbn 'esp32:esp32:esp32:PartitionScheme=huge_app' --build-path build/esp32 firmware -v
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
