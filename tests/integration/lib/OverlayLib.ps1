# Helpers for the dashboard overlay tests (steps 11.2, 11.6). Dot-sourced by those tests
# after TestLib.ps1:  . (Join-Path (Get-RepoRoot) 'tests\integration\lib\OverlayLib.ps1')
#
# The overlay under test is build\bin\<Config>\vrchatrecal_overlay.exe, started by the test
# (test mode sets driver_vrchatrecal.launch_overlay = false, so the driver doesn't start one;
# 18_overlay_lifecycle covers the driver-started overlay). Images for review are written to
# %LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\overlay-images\ (kept after the run,
# overwritten by the next one).

Add-Type -AssemblyName System.Drawing

$script:OverlayKey = 'vrchatrecal.dashboard'
$script:OverlayStarts = 0

function Get-OverlayExePath { return Join-Path (Get-RepoRoot) "build\bin\$($global:VrcrConfig)\vrchatrecal_overlay.exe" }

function Get-OverlayImageDir {
    $d = Join-Path $env:LOCALAPPDATA 'VRChatRecalibrator\steamvr-test\overlay-images'
    New-Item -ItemType Directory -Force $d | Out-Null
    return $d
}

# Clears the review folder (call once at the start of a test file that writes images).
function Reset-OverlayImageDir {
    $d = Get-OverlayImageDir
    Get-ChildItem $d -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
}

# Stops every vrchatrecal_overlay process (e.g. one the driver started).
function Stop-AllOverlays {
    $procs = @(Get-Process vrchatrecal_overlay -ErrorAction SilentlyContinue)
    foreach ($p in $procs) { try { $p.Kill() } catch { } }
    foreach ($p in $procs) { try { $p.WaitForExit(5000) | Out-Null } catch { } }
}

# Lines of an overlay log file (shared read; the overlay keeps it open).
function Get-OverlayLogLines([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return , @() }
    $fs = New-Object System.IO.FileStream($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]'ReadWrite, Delete')
    try {
        $sr = New-Object System.IO.StreamReader($fs)
        $lines = @()
        while ($null -ne ($l = $sr.ReadLine())) { $lines += $l }
        return , $lines
    } finally { $fs.Dispose() }
}

# Waits until a line of the overlay's log matches $Pattern; throws (with the log) on timeout or
# if the overlay exited.
function Wait-OverlayLog($Overlay, [string]$Pattern, [double]$TimeoutSeconds = 20) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $lines = Get-OverlayLogLines $Overlay.Log
        $hit = @($lines | Where-Object { $_ -match $Pattern })
        if ($hit.Count -gt 0) { return $hit[0] }
        if ($Overlay.Process.HasExited) {
            throw "overlay exited (code $($Overlay.Process.ExitCode)) before '$Pattern'. Log:`n$($lines -join "`n")"
        }
        if ((Get-Date) -gt $deadline) {
            throw "overlay log: no '$Pattern' within $TimeoutSeconds s. Log:`n$($lines -join "`n")"
        }
        Start-Sleep -Milliseconds 200
    }
}

# Starts the overlay with its own log file and a texture dump (--dump-png). -Clicks: --test-click
# targets (widget ids from overlay/ui.h or "x,y"); they run once the page is visible
# (Show-OverlayDashboard). Waits until the overlay is connected to the driver (or, with
# -TestImage, has set its texture). Returns @{ Process; Log; DumpPng }.
function Start-Overlay {
    param([string[]]$Clicks = @(), [switch]$TestImage, [switch]$NoWait, [string[]]$Extra = @())
    $script:OverlayStarts++
    $dir = Get-OverlayImageDir
    $log = Join-Path $dir ("overlay-{0:D2}.log" -f $script:OverlayStarts)
    $dump = Join-Path $dir 'overlay-dump.png'
    Remove-Item -Force -ErrorAction SilentlyContinue $log, $dump
    $argList = @('--log', "`"$log`"", '--dump-png', "`"$dump`"")
    if ($TestImage) { $argList += '--test-image' }
    $argList += $Extra
    foreach ($c in $Clicks) { $argList += @('--test-click', $c) }
    $p = Start-Process -FilePath (Get-OverlayExePath) -ArgumentList $argList -PassThru
    $null = $p.Handle # keeps ExitCode available after exit
    $o = [pscustomobject]@{ Process = $p; Log = $log; DumpPng = $dump }
    if (-not $NoWait) {
        Wait-OverlayLog $o 'SetOverlayTexture: ' 30 | Out-Null
        if (-not $TestImage) { Wait-OverlayLog $o 'driver connected' 15 | Out-Null }
    }
    return $o
}

function Stop-Overlay($Overlay) {
    if ($null -eq $Overlay) { return }
    if (-not $Overlay.Process.HasExited) {
        try { $Overlay.Process.Kill() } catch { }
    }
    $Overlay.Process.WaitForExit(5000) | Out-Null
}

# Runs vrprobe with overlay arguments; returns @{ ExitCode; Json }.
function Invoke-VrProbeOverlay([string[]]$Arguments) {
    $out = [IO.Path]::GetTempFileName()
    try {
        & (Get-VrProbePath) @Arguments --out $out
        $rc = $LASTEXITCODE
        $json = $null
        $text = [IO.File]::ReadAllText($out)
        if ($text.Trim()) { $json = $text | ConvertFrom-Json }
        return [pscustomobject]@{ ExitCode = $rc; Json = $json }
    } finally {
        Remove-Item -Force -ErrorAction SilentlyContinue $out
    }
}

function Get-OverlayState {
    $r = Invoke-VrProbeOverlay @('overlay', $script:OverlayKey)
    return $r.Json
}

# Opens the SteamVR dashboard on our overlay (vrprobe show-dashboard) and waits until it is the
# active dashboard overlay.
function Show-OverlayDashboard {
    $r = Invoke-VrProbeOverlay @('show-dashboard', $script:OverlayKey, '--timeout', '10')
    if ($r.ExitCode -ne 0) { throw "vrprobe show-dashboard failed (exit $($r.ExitCode)): $($r.Json | ConvertTo-Json -Compress)" }
    return $r.Json
}

# Presses and releases the system button of a testrig controller (closes the dashboard).
function Send-SystemButton([string]$Serial = 'testrig-left') {
    Send-TestRig @("set_input $Serial /input/system/click 1") | Out-Null
    Start-Sleep -Milliseconds 200
    Send-TestRig @("set_input $Serial /input/system/click 0") | Out-Null
}

# Closes the dashboard with the system button if it is open; throws if it stays open.
function Close-Dashboard {
    $s = Get-OverlayState
    if (-not $s.dashboard_visible) { return }
    Send-SystemButton
    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-OverlayState).dashboard_visible) {
        if ((Get-Date) -gt $deadline) { throw 'the testrig system button did not close the SteamVR dashboard' }
        Start-Sleep -Milliseconds 200
    }
}

# Saves the overlay's image as <OverlayImageDir>\<Name>.png. Uses what SteamVR holds
# (vrprobe overlay --png = GetOverlayImageData); if SteamVR can't return the image of a texture
# overlay, falls back to the overlay's own texture dump (--dump-png) with a warning.
# Returns @{ Path; Source; Error }.
function Save-OverlayImage([string]$Name, $Overlay) {
    $png = Join-Path (Get-OverlayImageDir) "$Name.png"
    Remove-Item -Force -ErrorAction SilentlyContinue $png
    Start-Sleep -Milliseconds 500 # a few frames at 30 Hz after the last change
    $r = Invoke-VrProbeOverlay @('overlay', $script:OverlayKey, '--png', $png)
    if ($r.ExitCode -eq 0 -and (Test-Path $png)) {
        return [pscustomobject]@{ Path = $png; Source = 'GetOverlayImageData'; Error = '' }
    }
    $err = if ($r.Json) { $r.Json.error } else { "vrprobe exit $($r.ExitCode)" }
    if ($Overlay -and (Test-Path $Overlay.DumpPng)) {
        Start-Sleep -Milliseconds 1200 # the dump is refreshed at most once per second
        Copy-Item -Force $Overlay.DumpPng $png
        Write-Host "    WARNING: GetOverlayImageData failed ($err); $Name.png is the overlay's own texture dump" -ForegroundColor Yellow
        return [pscustomobject]@{ Path = $png; Source = 'dump-png'; Error = $err }
    }
    throw "could not save the overlay image ($err)"
}

# Pixel of a PNG at relative position (FX, FY) in [0, 1]: @{ R; G; B; A; Width; Height }.
function Get-PngPixel([string]$Path, [double]$FX, [double]$FY) {
    $b = New-Object System.Drawing.Bitmap $Path
    try {
        $x = [int][Math]::Floor($FX * ($b.Width - 1)); $y = [int][Math]::Floor($FY * ($b.Height - 1))
        $c = $b.GetPixel($x, $y)
        return [pscustomobject]@{ R = $c.R; G = $c.G; B = $c.B; A = $c.A; Width = $b.Width; Height = $b.Height }
    } finally { $b.Dispose() }
}

function Assert-PixelNear($Pixel, [int[]]$Rgb, [int]$Tolerance, [string]$What) {
    $ok = [Math]::Abs($Pixel.R - $Rgb[0]) -le $Tolerance -and [Math]::Abs($Pixel.G - $Rgb[1]) -le $Tolerance -and
        [Math]::Abs($Pixel.B - $Rgb[2]) -le $Tolerance
    if (-not $ok) { throw "assertion failed: $What is ($($Pixel.R), $($Pixel.G), $($Pixel.B)), expected ($($Rgb -join ', '))" }
}
