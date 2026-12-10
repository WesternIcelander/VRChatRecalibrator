# Trigger detection and driver load order (steps 8.1, 8.2). Restarts test mode twice
# (Restart-TestMode -> scripts/steamvr-test.ps1 stop/start), so it takes a minute or two.
#
# A. testrig defaults: testrig is the forced HMD driver and is loaded before vrchatrecal; it
#    creates its controllers (and their input components) in its Init, i.e. before our input
#    hooks exist. Status: triggers unavailable, the reason names testrig-left/-right and the
#    load order; trigger updates from those components are counted as unknown. An activation in
#    triggers mode falls back to the timer.
# B. device_creation_delay_ms = 4000: controllers are created after vrchatrecal's Init. Status:
#    available, left/right mapped by role hint, values follow set_input.
# C. manual_device_creation: no controllers until `create_devices` ("no controller"), then
#    available. The session is left in this mode (triggers available) for 09_triggers.


# --- A: components created before the hooks
if ($global:VrcrTestrigSettings.Count -gt 0 -or $global:VrcrSessionExtra) { Restart-TestMode @{} }
$start = Get-TestModeStart
# Updates for the early components (handles we never saw created).
Send-TestRig @('set_input testrig-left /input/trigger/value 0.1', 'set_input testrig-right /input/trigger/value 0.1',
    'set_input testrig-left /input/trigger/click 0') | Out-Null
$s = Wait-DriverStatus { param($s) $s.triggers.reason -match 'created before vrchatrecal loaded' -and
    $s.triggers.reason -match 'left: trigger of testrig-left' -and $s.triggers.reason -match 'right: trigger of testrig-right' } 10 `
    'reason: testrig controllers created before vrchatrecal loaded'
Assert-True ($s.triggers.available -eq $false) 'A: triggers unavailable'
Assert-True ($null -eq $s.triggers.left -and $null -eq $s.triggers.right) "A: no trigger levels: $($s.triggers | ConvertTo-Json -Compress)"
Assert-True ($s.triggers.reason -match 'input updates seen from components created before the hooks') "A: unknown updates in reason: $($s.triggers.reason)"
$log = Get-DriverLogLines $start
Assert-True (@($log | Where-Object { $_ -match 'trigger: input hooks active \(IVRDriverInput_00\d' }).Count -ge 1) 'A: input hooks active (driver.log)'
Assert-True (@($log | Where-Object { $_ -match 'trigger: GetGenericInterface\(IVRDriverInput_005\)' }).Count -ge 1) 'A: version lookups logged'
Assert-True (@($log | Where-Object { $_ -match 'trigger: input updates for components created before the hooks' }).Count -ge 1) 'A: unknown updates logged'
Assert-True (@($log | Where-Object { $_ -match 'trigger: detection unavailable: .*testrig-left' }).Count -ge 1) 'A: unavailability logged'
Write-Host "    A: $($s.triggers.reason)"

# Fallback: triggers mode, but this ACTIVE period ends by the timer (arm + dashboard close, works in Release too).
Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 3; hard_timeout_seconds = 30 } | Out-Null
Send-TestRig @('preset standing_tpose') | Out-Null
Invoke-Record 300 | Out-Null
Assert-True ((Invoke-IpcCli @('--no-vr', 'dashboard', 'open')).ExitCode -eq 0) 'A: dashboard open'
$r = Invoke-IpcCli @('arm')
Assert-True ($r.ExitCode -eq 0) "A: arm accepted: $($r.Text)"
$r = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
Assert-True ($r.Response.status.state -eq 'active') "A: ACTIVE after dashboard close (got $($r.Response.status.state))"
Assert-True ($r.Response.status.last_message -match 'trigger detection unavailable, ending by timer after 3 s') "A: fallback in last_message: $($r.Response.status.last_message)"
Assert-True ($r.Response.status.remaining_seconds -le 3.01) "A: remaining <= 3 s (got $($r.Response.status.remaining_seconds))"
# Pulling both triggers changes nothing (they are not seen).
Send-TestRig @('set_input testrig-left /input/trigger/value 1', 'set_input testrig-right /input/trigger/value 1') | Out-Null
$t0 = Get-Date
$idle = Wait-DriverState 'idle' 8
$elapsed = ((Get-Date) - $t0).TotalSeconds
Assert-True ($idle.last_message -eq 'ACTIVE -> IDLE (timer)') "A: ended by the timer: $($idle.last_message)"
Assert-True ($elapsed -gt 1.5) "A: not ended early by the triggers (after $elapsed s)"
Send-TestRig @('set_input testrig-left /input/trigger/value 0', 'set_input testrig-right /input/trigger/value 0') | Out-Null

# --- B: controllers created 4 s after Init (after our hooks)
Restart-TestMode @{ device_creation_delay_ms = 4000 }
$start = Get-TestModeStart
$s = Wait-DriverStatus { param($s) $s.triggers.available -eq $true } 20 'B: triggers available after delayed creation'
$log = Get-DriverLogLines $start
foreach ($p in @(@('value', 'testrig-left', 'left'), @('click', 'testrig-left', 'left'), @('value', 'testrig-right', 'right'), @('click', 'testrig-right', 'right'))) {
    $pattern = "trigger: /input/trigger/$($p[0]) of $($p[1]) \[\d+\] \(role $($p[2])\)"
    Assert-True (@($log | Where-Object { $_ -match $pattern }).Count -ge 1) "B: mapped ($pattern)"
}
Assert-True (@($log | Where-Object { $_ -match 'trigger: detection available \(left: testrig-left, right: testrig-right\)' }).Count -ge 1) 'B: available logged'
Send-TestRig @('set_input testrig-left /input/trigger/value 0.3', 'set_input testrig-right /input/trigger/value 0.7') | Out-Null
$s = Wait-DriverStatus { param($s) [Math]::Abs($s.triggers.left - 0.3) -lt 1e-4 -and [Math]::Abs($s.triggers.right - 0.7) -lt 1e-4 } 5 'B: levels 0.3 / 0.7'
Send-TestRig @('set_input testrig-left /input/trigger/value 0', 'set_input testrig-right /input/trigger/value 0') | Out-Null
Wait-DriverStatus { param($s) $s.triggers.left -eq 0 -and $s.triggers.right -eq 0 } 5 'B: levels back to 0' | Out-Null

# --- C: manual creation: nothing until create_devices
Restart-TestMode @{ manual_device_creation = $true }
Start-Sleep -Seconds 2
$s = (Wait-IpcStatus 10).status
Assert-True ($s.triggers.available -eq $false) 'C: unavailable before the controllers exist'
Assert-True ($s.triggers.reason -eq 'left: no controller; right: no controller') "C: reason (got '$($s.triggers.reason)')"
Send-TestRig @('create_devices') | Out-Null
$s = Wait-DriverStatus { param($s) $s.triggers.available -eq $true } 10 'C: available after create_devices'
Assert-True ($s.triggers.reason -eq '') "C: empty reason when available (got '$($s.triggers.reason)')"
Wait-ProbeMatchesPreset 'standing_tpose' 10 | Out-Null
