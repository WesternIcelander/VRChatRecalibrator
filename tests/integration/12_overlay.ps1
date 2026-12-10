# Dashboard overlay end to end (steps 11.4 - 11.6), driven with --test-click (debug builds):
# - no-snapshot page; Record T-pose clicked in the overlay -> floor sent, countdown, snapshot saved,
# - settings clicked in the overlay (auto-end timer, timer +5 s) reach the driver (set_config),
#   persist in config.json and are shown again after an overlay restart,
# - Fake T-pose clicked -> ARMED; closing the dashboard with the testrig system button -> ACTIVE
#   (the overlay reports the dashboard close),
# - Cancel clicked -> IDLE,
# - a second overlay instance exits at once (exit code 4).
# Images of every state (Claude reviews them) go to
# %LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\overlay-images\ (see OverlayLib.ps1).
# Restarts test mode (fresh data folder = no snapshot) with delayed controller creation, so
# trigger detection is available as in normal use.

. (Join-Path (Get-RepoRoot) 'tests\integration\lib\OverlayLib.ps1')
if ($global:VrcrConfig -ne 'Debug') {
    Write-Host '    skipped: --test-click needs a debug build of the overlay' -ForegroundColor Yellow
    return
}
Stop-AllOverlays
Reset-OverlayImageDir
Restart-TestMode @{ device_creation_delay_ms = 3000 }
Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
Wait-ProbeMatchesPreset 'standing_tpose' 15 | Out-Null
Wait-DriverStatus { param($s) $s.triggers.available -eq $true } 20 'trigger detection available' | Out-Null
$s = (Wait-IpcStatus 10).status
Assert-True (-not $s.snapshot.exists) 'fresh test data folder: no snapshot'
Set-DriverConfig @{ record_countdown_seconds = 3; record_window_ms = 300; auto_end = 'triggers'; timer_seconds = 10 } | Out-Null
$images = @()
$o = $null

try {
    # --- no snapshot, then Record T-pose clicked in the overlay (one click: nothing to overwrite)
    $o = Start-Overlay -Clicks @('record')
    Show-OverlayDashboard | Out-Null
    $s = (Wait-IpcStatus 10).status
    Assert-True ([bool]$s.dashboard_open) 'driver knows the dashboard is open (reported by the overlay)'
    $images += Save-OverlayImage 'no_snapshot' $o  # may already show the countdown if the click was quick
    $rec = Wait-DriverState 'recording' 10
    Assert-True ([bool]$rec.floor_known) 'floor transform sent by the overlay'
    $images += Save-OverlayImage 'recording_countdown' $o
    $idle = Wait-DriverState 'idle' 10
    Assert-True ($idle.last_message -match 'recording done') "recording via the overlay succeeded: $($idle.last_message)"
    Assert-True ([bool]$idle.snapshot.exists) 'snapshot exists after recording'
    $log = Get-OverlayLogLines $o.Log
    Assert-True (@($log | Where-Object { $_ -match 'test-click: record at' }).Count -eq 1) 'record clicked'
    Assert-True (@($log | Where-Object { $_ -match 'floor sent \(before record\)' }).Count -eq 1) 'floor sent before record (overlay.log)'
    Assert-True (@($log | Where-Object { $_ -match 'sent record: ok' }).Count -eq 1) 'record accepted (overlay.log)'
    $images += Save-OverlayImage 'idle' $o
    Stop-Overlay $o; $o = $null

    # --- settings clicked in the overlay
    $o = Start-Overlay -Clicks @('auto_end_timer', 'timer_plus')
    Show-OverlayDashboard | Out-Null
    $s = Wait-DriverStatus { param($s) $s.config.auto_end -eq 'timer' -and $s.config.timer_seconds -eq 15 } 10 'auto_end timer, timer 15 s'
    $cfg = [IO.File]::ReadAllText((Get-TestConfigPath)) | ConvertFrom-Json
    Assert-True ($cfg.auto_end -eq 'timer' -and $cfg.timer_seconds -eq 15) "config.json saved: $($cfg | ConvertTo-Json -Compress)"
    Stop-Overlay $o; $o = $null
    # ... still shown after an overlay restart
    $o = Start-Overlay
    Show-OverlayDashboard | Out-Null
    $s = (Wait-IpcStatus 10).status
    Assert-True ($s.config.auto_end -eq 'timer' -and $s.config.timer_seconds -eq 15) 'settings persist across overlay restarts'
    $images += Save-OverlayImage 'settings_timer' $o
    Stop-Overlay $o; $o = $null
    Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 10 } | Out-Null

    # --- Fake T-pose clicked -> ARMED; system button closes the dashboard -> ACTIVE
    Send-TestRig @('preset lying_back') | Out-Null
    $o = Start-Overlay -Clicks @('arm')
    Show-OverlayDashboard | Out-Null
    $armed = Wait-DriverState 'armed' 10
    Assert-True ([bool]$armed.dashboard_open) 'dashboard open while armed'
    $images += Save-OverlayImage 'armed' $o
    $log = Get-OverlayLogLines $o.Log
    Assert-True (@($log | Where-Object { $_ -match 'floor sent \(before arm\)' }).Count -eq 1) 'floor sent before arm (overlay.log)'
    Send-SystemButton
    $active = Wait-DriverState 'active' 5
    Assert-True ($active.last_message -eq 'ARMED -> ACTIVE (dashboard closed)') "ACTIVE by the dashboard close: $($active.last_message)"
    Assert-True (-not (Get-OverlayState).dashboard_visible) 'dashboard closed by the system button'
    $log = Get-OverlayLogLines $o.Log
    Assert-True (@($log | Where-Object { $_ -match 'dashboard closed' }).Count -ge 1) 'overlay reported the dashboard close (overlay.log)'
    # Reopening the dashboard while ACTIVE doesn't change the state.
    Show-OverlayDashboard | Out-Null
    Assert-True ((Wait-IpcStatus 10).status.state -eq 'active') 'still ACTIVE with the dashboard reopened'
    $images += Save-OverlayImage 'active' $o
    Stop-Overlay $o; $o = $null

    # --- Cancel clicked -> IDLE
    $o = Start-Overlay -Clicks @('cancel')
    Show-OverlayDashboard | Out-Null
    $idle = Wait-DriverState 'idle' 10
    Assert-True ($idle.last_message -match '^ACTIVE -> IDLE \(cancel') "cancelled from the overlay: $($idle.last_message)"
    Wait-ProbeMatchesPreset 'lying_back' 5 | Out-Null

    # --- second instance exits at once
    $secondLog = Join-Path (Get-OverlayImageDir) 'overlay-second.log'
    $second = Start-Process -FilePath (Get-OverlayExePath) -ArgumentList @('--log', "`"$secondLog`"") -PassThru
    $null = $second.Handle # keeps ExitCode available after exit
    Assert-True ($second.WaitForExit(5000)) 'second overlay instance exits'
    Assert-True ($second.ExitCode -eq 4) "second instance exit code 4 (got $($second.ExitCode))"
    Assert-True (-not $o.Process.HasExited) 'first instance still running'

    Close-Dashboard
} finally {
    Stop-Overlay $o
    Send-TestRig @('preset standing_tpose') -AllowError | Out-Null
}

Write-Host '    overlay images for review:'
foreach ($i in $images) { Write-Host "      $($i.Path) ($($i.Source))" }
