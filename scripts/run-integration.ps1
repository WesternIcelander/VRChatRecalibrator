<#
.SYNOPSIS
    Runs the SteamVR integration tests (tests/integration/NN_*.ps1) in test mode.

.DESCRIPTION
    1. Builds (scripts/build.ps1 -Package) unless -NoBuild.
    2. scripts/steamvr-test.ps1 start (refuses if SteamVR is in use: exit 2).
    3. Runs every test script (dot-sourced helpers from tests/integration/lib/TestLib.ps1).
       A test fails by throwing.
    4. Always: scripts/steamvr-test.ps1 stop, then checks that steamvr.vrsettings and
       chaperone_info.vrchap are byte-identical to the backup and that neither test
       driver is registered in openvrpaths.vrpath (test "post_stop_restore").
    Exit code: 0 all passed, 1 failures, 2 refused (SteamVR in use).

.PARAMETER Filter
    Only run tests whose file name matches one of these wildcards (e.g. 01_*).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/run-integration.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug',
    [string[]]$Filter = @(),
    [switch]$NoBuild,
    [switch]$KeepOtherDrivers
)

$ErrorActionPreference = 'Stop'
$RepoRoot = Split-Path -Parent $PSScriptRoot
$SteamVrTest = Join-Path $PSScriptRoot 'steamvr-test.ps1'
$Filter = @($Filter | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$global:VrcrConfig = $Config
$global:VrcrKeepOtherDrivers = [bool]$KeepOtherDrivers
$global:VrcrTestrigSettings = @{}  # tests may restart test mode with other testrig settings (Restart-TestMode)
$global:VrcrSessionExtra = $false  # driver/testhook/extra settings changed by a test (Restart-TestMode)

function Invoke-SteamVrTest([string[]]$ScriptArgs) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File $SteamVrTest @ScriptArgs | Out-Host
    return $LASTEXITCODE
}

if (-not $NoBuild) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build.ps1') -Config $Config -Package | Out-Host
    if ($LASTEXITCODE -ne 0) { Write-Host 'build failed' -ForegroundColor Red; exit 1 }
}

$tests = @(Get-ChildItem (Join-Path $RepoRoot 'tests\integration') -Filter '*.ps1' | Where-Object { $_.Name -match '^\d\d_' } | Sort-Object Name)
if ($tests.Count -eq 0) { Write-Host 'no tests found' -ForegroundColor Red; exit 1 }
if ($Filter.Count -gt 0) {
    $tests = @($tests | Where-Object { $n = $_.Name; @($Filter | Where-Object { $n -like $_ }).Count -gt 0 })
    if ($tests.Count -eq 0) { Write-Host "no tests match $($Filter -join ', ')" -ForegroundColor Red; exit 1 }
}

$startArgs = @('start', '-Config', $Config)
if ($KeepOtherDrivers) { $startArgs += '-KeepOtherDrivers' }
$rc = Invoke-SteamVrTest $startArgs
if ($rc -eq 2) { Write-Host 'REFUSED: SteamVR is in use.' -ForegroundColor Red; exit 2 }

# Snapshot of the backups to compare against after stop (stop moves them to last-run\).
$stateDir = Join-Path $env:LOCALAPPDATA 'VRChatRecalibrator\steamvr-test'
$expected = @()
$registered = @()
$appConfig = $null
$driverDirs = @()
if ($rc -eq 0) {
    $state = [IO.File]::ReadAllText((Join-Path $stateDir 'state.json')) | ConvertFrom-Json
    $expected = @($state.backups)
    $registered = @($state.registered)
    $appConfig = $state.vrappconfig
    $driverDirs = @($state.driverConfigDirs)
}

$results = @()
try {
    if ($rc -ne 0) {
        $results += [pscustomobject]@{ Name = 'steamvr_start'; Passed = $false; Error = "steamvr-test start exit $rc"; Seconds = 0 }
    } else {
        foreach ($t in $tests) {
            Write-Host "=== $($t.Name)" -ForegroundColor Cyan
            $sw = [Diagnostics.Stopwatch]::StartNew()
            $err = $null
            try {
                # Each test gets a fresh scope with the helpers.
                & {
                    param($TestPath)
                    $ErrorActionPreference = 'Stop'
                    . (Join-Path $RepoRoot 'tests\integration\lib\TestLib.ps1')
                    . $TestPath
                } $t.FullName
            } catch {
                $err = "$_"
            }
            $results += [pscustomobject]@{ Name = $t.BaseName; Passed = ($null -eq $err); Error = $err; Seconds = [Math]::Round($sw.Elapsed.TotalSeconds, 1) }
            if ($err) { Write-Host "    FAIL: $err" -ForegroundColor Red } else { Write-Host '    pass' -ForegroundColor Green }
        }
    }
} finally {
    $stopRc = Invoke-SteamVrTest @('stop')
    $problems = @()
    if ($stopRc -ne 0) { $problems += "steamvr-test stop exit $stopRc" }
    foreach ($b in $expected) {
        $hash = $null
        if (Test-Path -LiteralPath $b.target) { $hash = (Get-FileHash -LiteralPath $b.target -Algorithm SHA256).Hash }
        if ($hash -ne $b.hash) { $problems += "$($b.target) differs from the backup" }
    }
    if ($rc -eq 0 -and $appConfig) {
        # vrappconfig\ (autolaunch flags): same files with the same bytes, nothing added.
        $want = @{}
        foreach ($f in @($appConfig.files)) { if ($f) { $want[[string]$f.name] = [string]$f.hash } }
        $have = @()
        if (Test-Path -LiteralPath $appConfig.dir) { $have = @(Get-ChildItem -LiteralPath $appConfig.dir -File -Force) }
        foreach ($f in $have) {
            if (-not $want.ContainsKey($f.Name)) { $problems += "$($f.FullName) was created during the run" }
            elseif ((Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash -ne $want[$f.Name]) { $problems += "$($f.FullName) differs from the backup" }
        }
        foreach ($n in $want.Keys) { if (-not ($have | Where-Object { $_.Name -eq $n })) { $problems += "$(Join-Path $appConfig.dir $n) is missing" } }
    }
    foreach ($d in $driverDirs) {
        if ($d -and -not [bool]$d.existed -and (Test-Path -LiteralPath $d.path)) { $problems += "$($d.path) was left behind" }
    }
    $sv = @(Get-Process -Name vrserver, vrmonitor, vrcompositor, vrstartup -ErrorAction SilentlyContinue)
    if ($sv.Count -gt 0) { $problems += "SteamVR still running: $(($sv | ForEach-Object { "$($_.ProcessName)($($_.Id))" }) -join ', ')" }
    $paths = [IO.File]::ReadAllText((Join-Path $env:LOCALAPPDATA 'openvr\openvrpaths.vrpath')) | ConvertFrom-Json
    foreach ($r in $registered) {
        foreach ($e in @($paths.external_drivers)) {
            if ($e -and [IO.Path]::GetFullPath($e).TrimEnd('\') -ieq [IO.Path]::GetFullPath($r).TrimEnd('\')) {
                $problems += "still registered: $r"
            }
        }
    }
    $results += [pscustomobject]@{ Name = 'post_stop_restore'; Passed = ($problems.Count -eq 0); Error = ($problems -join '; '); Seconds = 0 }
}

Write-Host ''
Write-Host '=== Results' -ForegroundColor Cyan
foreach ($r in $results) {
    if ($r.Passed) { Write-Host ("  PASS  {0} ({1}s)" -f $r.Name, $r.Seconds) -ForegroundColor Green }
    else { Write-Host ("  FAIL  {0}: {1}" -f $r.Name, $r.Error) -ForegroundColor Red }
}
$failed = @($results | Where-Object { -not $_.Passed }).Count
Write-Host ("{0} passed, {1} failed" -f ($results.Count - $failed), $failed)
if ($failed -gt 0) { exit 1 }
exit 0
