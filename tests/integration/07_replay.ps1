# Replay (steps 7.1-7.3), with the debug-only `activate` command:
# - presets lying_back, lying_side, seated: vrprobe shows the recorded T-pose at standing height
#   under the real headset X/Z, heading from the up/forward rule (logged by the driver);
#   a device outside the snapshot passes through unchanged,
# - the heading stays latched while the testrig headset turns; the anchor follows it,
# - `cancel` returns the real poses at once; the hard timeout (30 s) and timer mode end it too,
# - with testrig submit_mode on_change (driver only sends on change) the replayed poses are still
#   delivered and follow the headset, and the real poses come back on cancel (re-submission, 7.2),
# - arm + dashboard open/close also enters ACTIVE.

if ($global:VrcrConfig -ne 'Debug') {
    Write-Host '  skipped: needs the debug-only activate command (run with -Config Debug)'
    return
}

$start = Get-TestModeStart
Set-DriverConfig @{ auto_end = 'triggers'; hard_timeout_seconds = 30; heading_mode = 'auto'; timer_seconds = 10 } | Out-Null

# --- snapshot: standing T-pose with the right elbow untracked (so it stays outside the snapshot)
Send-TestRig @('submit_mode always', 'preset standing_tpose', 'lose_tracking testrig-right_elbow on') | Out-Null
Start-Sleep -Milliseconds 300
$snap = Invoke-Record 300
Send-TestRig @('lose_tracking testrig-right_elbow off') | Out-Null
Assert-True (@($snap.devices | Where-Object { $_.serial -eq 'testrig-right_elbow' }).Count -eq 0) 'right elbow not in the snapshot'
Assert-True (@($snap.devices).Count -eq 10) "10 devices in the snapshot (got $(@($snap.devices).Count))"

function Get-SnapshotFramePose([string]$Serial) {
    $d = @($snap.devices | Where-Object { $_.serial -eq $Serial })[0]
    return @{ position = @($d.position); rotation = @($d.rotation) }
}

# The heading the driver latched at the last activation since $Since: @{ Deg; Source }.
function Get-LoggedHeading([DateTime]$Since) {
    $deadline = (Get-Date).AddSeconds(3)
    while ($true) {
        $l = @(Get-DriverLogLines $Since | Where-Object { $_ -match 'replay: active, heading (-?[\d.]+) deg \((\w+)\)' }) | Select-Object -Last 1
        if ($l -and $l -match 'replay: active, heading (-?[\d.]+) deg \((\w+)\)') {
            return @{ Deg = [double]$Matches[1]; Source = $Matches[2]; Line = $l }
        }
        if ((Get-Date) -gt $deadline) { throw "no 'replay: active' line in driver.log since $Since" }
        Start-Sleep -Milliseconds 100
    }
}

# Every snapshot device at A * snapshot pose (raw), the headset at the recorded standing height,
# and optionally devices outside the snapshot at their real poses.
function Assert-Replayed($Probe, $HmdPosition, [double]$Heading, [string]$What, [hashtable]$PassThrough = @{}) {
    foreach ($d in $snap.devices) {
        $actual = Find-ProbeDevice $Probe $d.serial
        Assert-True ($null -ne $actual -and [bool]$actual.pose_valid) "$What $($d.serial) valid"
        $expected = Get-ReplayedPose $HmdPosition $Heading $Probe.raw_to_standing (Get-SnapshotFramePose $d.serial)
        Assert-Pose $actual.raw $expected "$What replayed $($d.serial)" -PosTol 2e-3 -RotTol 1e-4
    }
    $hmd = Find-ProbeDevice $Probe 'testrig-hmd'
    Assert-Near $hmd.standing.position[1] $snap.headset_height 2e-3 "$What replayed headset at the recorded standing height"
    foreach ($serial in $PassThrough.Keys) {
        Assert-Pose (Find-ProbeDevice $Probe $serial).raw $PassThrough[$serial] "$What pass-through $serial" -PosTol 1e-4
    }
}

function Wait-Replayed($HmdPosition, [double]$Heading, [string]$What, [hashtable]$PassThrough = @{}, [double]$TimeoutSeconds = 5) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $probe = Invoke-VrProbe -Wait 'testrig'
        try { Assert-Replayed $probe $HmdPosition $Heading $What $PassThrough; return $probe }
        catch { if ((Get-Date) -gt $deadline) { throw } }
        Start-Sleep -Milliseconds 200
    }
}

function Invoke-Activate {
    $r = Invoke-IpcCli @('activate')
    Assert-True ($r.ExitCode -eq 0) "activate accepted (exit $($r.ExitCode)): $($r.Text)"
    Assert-True ($r.Response.status.state -eq 'active') "state active (got $($r.Response.status.state))"
}

function Get-Deg([double]$Rad) { return $Rad * 180 / [Math]::PI }

# --- the three presets
foreach ($presetName in @('lying_back', 'lying_side', 'seated')) {
    $preset = Get-Preset $presetName
    Send-TestRig @("preset $presetName") | Out-Null
    Wait-ProbeMatchesPreset $presetName 5 | Out-Null

    $t = Get-Date
    Invoke-Activate
    $logged = Get-LoggedHeading $t.AddSeconds(-1)
    Write-Host "  $presetName : $($logged.Line.Substring($logged.Line.IndexOf('replay:')))"

    # Expected heading from the real headset rotation (exact ties may go either way).
    $rule = Get-HeadingAuto $preset['testrig-hmd'].rotation
    $heading = $rule.Yaw
    if ((Get-AngleDiff ([Math]::PI * $logged.Deg / 180) $rule.Yaw) -gt 0.005) {
        Assert-True ($rule.Tie -and (Get-AngleDiff ([Math]::PI * $logged.Deg / 180) $rule.Other) -le 0.005) "$presetName heading: logged $($logged.Deg) deg ($($logged.Source)), expected $(Get-Deg $rule.Yaw) deg ($($rule.Source))"
        $heading = $rule.Other
    } elseif (-not $rule.Tie) {
        Assert-True ($logged.Source -eq $rule.Source) "$presetName heading source $($rule.Source) (got $($logged.Source))"
    }
    if ($presetName -eq 'lying_back') { Assert-True ($logged.Source -eq 'up' -and [Math]::Abs([Math]::Abs($logged.Deg) - 180) -lt 0.1) 'lying_back: heading 180 deg from the up vector (+Z)' }
    if ($presetName -eq 'seated') { Assert-True ($logged.Source -eq 'forward' -and [Math]::Abs($logged.Deg) -lt 0.1) 'seated: heading 0 deg from the forward vector' }

    $hmdPos = $preset['testrig-hmd'].position
    $pass = @{ 'testrig-right_elbow' = $preset['testrig-right_elbow'] }
    Wait-Replayed $hmdPos $heading $presetName $pass | Out-Null

    # The headset turns 60 deg and moves: heading stays latched, the anchor follows.
    $turned = Get-QuatMul (Get-YawQuat ([Math]::PI / 3)) $preset['testrig-hmd'].rotation
    $moved = @(($hmdPos[0] + 0.3), ($hmdPos[1] - 0.05), ($hmdPos[2] - 0.2))
    Send-TestRig @("set_pose testrig-hmd $($moved[0]) $($moved[1]) $($moved[2]) $($turned -join ' ')") | Out-Null
    Wait-Replayed $moved $heading "$presetName (headset turned)" | Out-Null

    # cancel: real poses at once.
    Send-TestRig @("preset $presetName") | Out-Null
    $c0 = Get-Date
    $r = Invoke-IpcCli @('--no-vr', 'cancel')
    Assert-True ($r.ExitCode -eq 0 -and $r.Response.status.state -eq 'idle') "cancel -> idle: $($r.Text)"
    Wait-ProbeMatchesPreset $presetName 2 | Out-Null
    $secs = ((Get-Date) - $c0).TotalSeconds
    Write-Host ("  {0}: real poses back {1:N2} s after cancel" -f $presetName, $secs)
    Assert-True ($secs -lt 2) "real poses back within 2 s of cancel (took $secs s)"
}

# --- arm + dashboard close -> ACTIVE
Send-TestRig @('preset lying_back') | Out-Null
$a = Invoke-IpcCli @('arm')
Assert-True ($a.ExitCode -eq 0 -and $a.Response.status.state -eq 'armed') "arm: $($a.Text)"
Invoke-IpcCli @('--no-vr', 'dashboard', 'open') | Out-Null
$c = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
Assert-True ($c.Response.status.state -eq 'active') "dashboard close -> active (got $($c.Response.status.state))"
Wait-Replayed (Get-Preset 'lying_back')['testrig-hmd'].position ([Math]::PI) 'armed+dashboard' | Out-Null
Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
Wait-ProbeMatchesPreset 'lying_back' 2 | Out-Null

# --- only-on-change device driver: replay and the return to real poses come from re-submission
Send-TestRig @('submit_mode on_change', 'preset lying_back') | Out-Null
Start-Sleep -Milliseconds 300
$lb = Get-Preset 'lying_back'
Invoke-Activate
Wait-Replayed $lb['testrig-hmd'].position ([Math]::PI) 'on_change' | Out-Null
# Only the headset sends (it changed); the trackers are re-submitted by the driver and follow it.
$hp = @(($lb['testrig-hmd'].position[0] - 0.4), $lb['testrig-hmd'].position[1], ($lb['testrig-hmd'].position[2] + 0.3))
Send-TestRig @("set_pose testrig-hmd $($hp -join ' ') $($lb['testrig-hmd'].rotation -join ' ')") | Out-Null
Wait-Replayed $hp ([Math]::PI) 'on_change (headset moved)' | Out-Null
Send-TestRig @('preset lying_back') | Out-Null # real poses sent once (replaced while ACTIVE)
Start-Sleep -Milliseconds 300
Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
Wait-ProbeMatchesPreset 'lying_back' 2 | Out-Null
Send-TestRig @('submit_mode always') | Out-Null

# --- timer mode
Set-DriverConfig @{ auto_end = 'timer'; timer_seconds = 3 } | Out-Null
Invoke-Activate
$t0 = Get-Date
$s = Wait-DriverState 'idle' 8
$secs = ((Get-Date) - $t0).TotalSeconds
Assert-True ($s.last_message -match '\(timer\)') "timer ended ACTIVE (got '$($s.last_message)')"
Assert-True ($secs -gt 2 -and $secs -lt 5) "timer mode ended after ~3 s (took $secs s)"
Wait-ProbeMatchesPreset 'lying_back' 2 | Out-Null
Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 10 } | Out-Null

# --- hard timeout (30 s) in triggers mode
# In the default test mode trigger detection is unavailable (testrig creates its controllers before
# vrchatrecal loads), so ACTIVE falls back to ending by timer_seconds (step 8.2). A timer longer than
# the hard timeout makes the hard timeout end it either way.
Set-DriverConfig @{ timer_seconds = 60 } | Out-Null
Invoke-Activate
$t0 = Get-Date
Start-Sleep -Seconds 25
$mid = (Invoke-IpcCli @('--no-vr', 'status')).Response.status
Assert-True ($mid.state -eq 'active') "still active after 25 s (got $($mid.state))"
Assert-True ($mid.remaining_seconds -gt 0 -and $mid.remaining_seconds -le 5.5) "remaining_seconds counts down to the hard timeout (got $($mid.remaining_seconds))"
$s = Wait-DriverState 'idle' 10
$secs = ((Get-Date) - $t0).TotalSeconds
Assert-True ($s.last_message -match 'hard timeout') "hard timeout ended ACTIVE (got '$($s.last_message)')"
Assert-True ($secs -ge 29 -and $secs -lt 33) "hard timeout after ~30 s (took $secs s)"
Wait-ProbeMatchesPreset 'lying_back' 2 | Out-Null
Set-DriverConfig @{ timer_seconds = 10 } | Out-Null

# --- driver.log
$log = Get-DriverLogLines $start.AddSeconds(-2)
Assert-True (@($log | Where-Object { $_ -match 'replay: stopped \(cancel\), real poses re-submitted for 10 devices' }).Count -ge 4) "driver.log: 'replay: stopped (cancel), real poses re-submitted for 10 devices'"
Assert-True (@($log | Where-Object { $_ -match 'replay: stopped \(hard timeout\)' }).Count -ge 1) "driver.log: 'replay: stopped (hard timeout)'"

Send-TestRig @('preset standing_tpose') | Out-Null
