# Ending fake mode with the controller triggers (steps 8.3, 8.4), testrig trigger input via set_input:
# - left/right mapping: status triggers.left/right follow the matching testrig controller,
# - triggers held while ACTIVE starts don't end it until both were released and pulled again,
# - one trigger alone doesn't end it; nothing happens while both are held,
# - both pulled, then both let go -> IDLE (triggers) trigger_confirm_delay_ms after the release (also for a quick press),
# - (click-only controllers: testrig reports value and click, so the click fallback is covered by
#   the unit tests and the offline harness),
# - timer mode ignores the triggers and ends after timer_seconds.
# Needs trigger components created after vrchatrecal's Init: restarts test mode with delayed
# controller creation unless detection is already available (e.g. after 08_trigger_load_order).

$s = (Wait-IpcStatus 20).status
if (-not $s.triggers.available) {
    Restart-TestMode @{ device_creation_delay_ms = 3000 }
}
Wait-DriverStatus { param($s) $s.triggers.available -eq $true } 20 'trigger detection available' | Out-Null
$start = Get-TestModeStart

function Set-Triggers([double]$Left, [double]$Right) {
    $inv = [Globalization.CultureInfo]::InvariantCulture
    $l = $Left.ToString($inv); $r = $Right.ToString($inv)
    Send-TestRig @("set_input testrig-left /input/trigger/value $l", "set_input testrig-right /input/trigger/value $r",
        "set_input testrig-left /input/trigger/click $(if ($Left -ge 0.8) { 1 } else { 0 })",
        "set_input testrig-right /input/trigger/click $(if ($Right -ge 0.8) { 1 } else { 0 })") | Out-Null
}
function Get-State { return (Wait-IpcStatus 10).status }
function Enter-Active {
    Assert-True ((Invoke-IpcCli @('--no-vr', 'dashboard', 'open')).ExitCode -eq 0) 'dashboard open'
    $r = Invoke-IpcCli @('arm')
    Assert-True ($r.ExitCode -eq 0) "arm accepted: $($r.Text)"
    $r = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
    Assert-True ($r.Response.status.state -eq 'active') "ACTIVE after dashboard close (got $($r.Response.status.state): $($r.Response.status.last_message))"
    return $r.Response.status
}

# --- mapping
Set-Triggers 0.9 0.1
Wait-DriverStatus { param($s) [Math]::Abs($s.triggers.left - 0.9) -lt 1e-4 -and [Math]::Abs($s.triggers.right - 0.1) -lt 1e-4 } 5 'left 0.9 / right 0.1' | Out-Null
Set-Triggers 0.2 0.6
Wait-DriverStatus { param($s) [Math]::Abs($s.triggers.left - 0.2) -lt 1e-4 -and [Math]::Abs($s.triggers.right - 0.6) -lt 1e-4 } 5 'left 0.2 / right 0.6' | Out-Null
$log = Get-DriverLogLines $start
Assert-True (@($log | Where-Object { $_ -match 'trigger: /input/trigger/value of testrig-left \[\d+\] \(role left\)' }).Count -ge 1) 'testrig-left value mapped to the left hand'
Assert-True (@($log | Where-Object { $_ -match 'trigger: /input/trigger/value of testrig-right \[\d+\] \(role right\)' }).Count -ge 1) 'testrig-right value mapped to the right hand'

# --- snapshot + triggers mode
Set-Triggers 0 0
Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
Wait-ProbeMatchesPreset 'standing_tpose' 10 | Out-Null
Invoke-Record 300 | Out-Null
Set-DriverConfig @{ auto_end = 'triggers'; trigger_threshold = 0.8; trigger_confirm_delay_ms = 300; hard_timeout_seconds = 30; timer_seconds = 4 } | Out-Null
Send-TestRig @('preset lying_back') | Out-Null

# Held at activation: no end while held.
Set-Triggers 1 1
$a = Enter-Active
Assert-True ($a.last_message -eq 'ARMED -> ACTIVE (dashboard closed)') "triggers mode, no fallback: $($a.last_message)"
Assert-True ($a.remaining_seconds -gt 25) "hard timeout counting (remaining $($a.remaining_seconds))"
Start-Sleep -Seconds 2
Assert-True ((Get-State).state -eq 'active') 'held triggers at activation do not end ACTIVE'

# Released, then one trigger alone (each side).
Set-Triggers 0 0
Start-Sleep -Milliseconds 300
Set-Triggers 1 0
Start-Sleep -Seconds 1
Assert-True ((Get-State).state -eq 'active') 'left trigger alone does not end ACTIVE'
Set-Triggers 0 1
Start-Sleep -Seconds 1
Assert-True ((Get-State).state -eq 'active') 'right trigger alone does not end ACTIVE'
# Release first: Set-Triggers sends left before right, so going straight from (0, 1) to
# (0.85, 0.5) would briefly report (0.85, 1) = both pulled.
Set-Triggers 0 0
Start-Sleep -Milliseconds 300
$belowSince = Get-Date
Set-Triggers 0.85 0.5
Start-Sleep -Seconds 1
Assert-True ((Get-State).state -eq 'active') 'right below the threshold does not end ACTIVE'
Assert-True (@(Get-DriverLogLines $belowSince | Where-Object { $_ -match 'triggers: both pulled' }).Count -eq 0) 'right below the threshold is not a press (driver.log)'

# Both pulled and held: nothing happens on triggers down. Let go -> IDLE after the delay.
$since = Get-Date
Set-Triggers 0.9 0.95
Start-Sleep -Seconds 2
Assert-True ((Get-State).state -eq 'active') 'both held: still ACTIVE (ends on triggers up)'
Set-Triggers 0.1 0.95
Start-Sleep -Milliseconds 800
Assert-True ((Get-State).state -eq 'active') 'one let go, the other held: still ACTIVE'
$t0 = Get-Date
Set-Triggers 0 0
$idle = Wait-DriverState 'idle' 5
$elapsed = ((Get-Date) - $t0).TotalSeconds
Assert-True ($idle.last_message -eq 'ACTIVE -> IDLE (triggers)') "ended by the triggers: $($idle.last_message)"
Assert-True ($elapsed -ge 0.3) "not before the 300 ms delay after the release ($elapsed s)"
$log = Get-DriverLogLines $since
Assert-True (@($log | Where-Object { $_ -match 'triggers: both pulled \(left 0\.90, right 0\.95\)' }).Count -ge 1) 'pulled with the right values per hand (driver.log)'
Assert-True (@($log | Where-Object { $_ -match 'triggers: confirmed \(left 0\.00, right 0\.00; left testrig-left, right testrig-right\)' }).Count -ge 1) 'confirmed after the release, devices per hand (driver.log)'
Assert-True (@($log | Where-Object { $_ -match 'replay: stopped \(triggers\)' }).Count -ge 1) 'replay stopped by the triggers'
Wait-ProbeMatchesPreset 'lying_back' 3 | Out-Null

# A quick press of both (let go at once) ends it after the delay; a long delay makes the window
# wide enough to see it still ACTIVE after the release.
Set-DriverConfig @{ trigger_confirm_delay_ms = 1500 } | Out-Null
Set-Triggers 0 0
Enter-Active | Out-Null
Start-Sleep -Milliseconds 300
Set-Triggers 1 1
Start-Sleep -Milliseconds 150
$t0 = Get-Date
Set-Triggers 0 0
Start-Sleep -Milliseconds 500
Assert-True ((Get-State).state -eq 'active') 'still ACTIVE during the delay after the release'
$idle = Wait-DriverState 'idle' 5
$elapsed = ((Get-Date) - $t0).TotalSeconds
Assert-True ($idle.last_message -eq 'ACTIVE -> IDLE (triggers)') "quick press ended by the triggers: $($idle.last_message)"
Assert-True ($elapsed -ge 1.4) "not before the delay after the release ($elapsed s)"

# --- timer mode ignores the triggers
Set-DriverConfig @{ auto_end = 'timer'; timer_seconds = 4; trigger_confirm_delay_ms = 300 } | Out-Null
Set-Triggers 0 0
$t0 = Get-Date
$a = Enter-Active
Assert-True ($a.remaining_seconds -le 4.01) "timer counting (remaining $($a.remaining_seconds))"
Start-Sleep -Milliseconds 300
Set-Triggers 1 1
Start-Sleep -Seconds 2
Assert-True ((Get-State).state -eq 'active') 'triggers ignored in timer mode'
$idle = Wait-DriverState 'idle' 5
$elapsed = ((Get-Date) - $t0).TotalSeconds
Assert-True ($idle.last_message -eq 'ACTIVE -> IDLE (timer)') "ended by the timer: $($idle.last_message)"
Assert-Near $elapsed 4 1.0 'timer mode ends after timer_seconds'
Set-Triggers 0 0
Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 10 } | Out-Null
