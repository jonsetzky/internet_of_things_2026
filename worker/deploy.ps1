<#
.SYNOPSIS
Deploys the payload-ingest Worker's code from this folder.

.DESCRIPTION
Uses your `npx wrangler login` session. Run it from anywhere.

  .\worker\deploy.ps1           Deploy the code and the settings in wrangler.jsonc.
  .\worker\deploy.ps1 -DryRun   Build and validate only. Uploads nothing.

Variables and the DEVICE_KEY secret are set in the Cloudflare dashboard. A deploy keeps them.
#>
param(
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$wrangler = Join-Path $PSScriptRoot 'node_modules\.bin\wrangler.cmd'

function Invoke-Wrangler {
    & $wrangler @args
    if ($LASTEXITCODE -ne 0) { throw "wrangler $($args -join ' ') failed with exit code $LASTEXITCODE." }
}

if (-not (Get-Command npm -ErrorAction SilentlyContinue)) { throw 'Node.js (npm) is not on PATH.' }
if (-not (Test-Path $wrangler)) {
    Write-Host 'Installing wrangler...'
    & npm ci
    if ($LASTEXITCODE -ne 0) { throw 'npm ci failed.' }
}

if ($DryRun) {
    Invoke-Wrangler deploy --dry-run
    return
}

$whoami = & $wrangler whoami 2>&1 | Out-String
if ($whoami -notmatch 'You are logged in') { throw 'Not logged in. Run: npx wrangler login' }

Invoke-Wrangler deploy
