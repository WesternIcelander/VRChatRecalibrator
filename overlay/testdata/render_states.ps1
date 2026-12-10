<#
.SYNOPSIS
    Renders the dashboard page for every fake status in overlay/testdata/ to PNG
    (offline mode of vrchatrecal_overlay.exe: no SteamVR, no driver), for review.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File overlay/testdata/render_states.ps1 -OutDir $env:TEMP\vrcr-ui
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutDir,
    [ValidateSet('Debug', 'Release')][string]$Config = 'Debug'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$exe = Join-Path $root "build\bin\$Config\vrchatrecal_overlay.exe"
New-Item -ItemType Directory -Force $OutDir | Out-Null
$failed = 0
foreach ($f in Get-ChildItem $PSScriptRoot -Filter '*.json') {
    $png = Join-Path $OutDir ($f.BaseName + '.png')
    $p = Start-Process -FilePath $exe -ArgumentList @('--render-png', "`"$png`"", '--fake-status', "`"$($f.FullName)`"",
        '--log', "`"$(Join-Path $OutDir 'render.log')`"") -Wait -PassThru -NoNewWindow
    if ($p.ExitCode -ne 0) { Write-Host "FAILED $($f.Name) (exit $($p.ExitCode))" -ForegroundColor Red; $failed++ }
    else { Write-Host $png }
}
exit $(if ($failed) { 1 } else { 0 })
