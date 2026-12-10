# Builds and runs every experiment host test. Set $env:CXX to pick a compiler other than g++.
$cxx = if ($env:CXX) { $env:CXX } else { 'g++' }
Push-Location (Join-Path $PSScriptRoot '..')
try {
    New-Item -ItemType Directory -Force build/tests | Out-Null
    foreach ($test in Get-ChildItem tests/*_test.cpp) {
        $exe = Join-Path (Resolve-Path build/tests) "$($test.BaseName).exe"
        & $cxx -std=c++11 -Wall -Wextra -Werror $test.FullName -o $exe
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        & $exe
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
    }
} finally {
    Pop-Location
}
