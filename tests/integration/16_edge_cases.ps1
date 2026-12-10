# Edge cases (step 9.5), with arm + dashboard close (works in Release builds too):
# - `arm` without a snapshot is refused,
# - a device outside the snapshot (chest, disconnected while recording) passes through,
# - elbow trackers removed: the others are still replayed, the elbows stay disconnected, and an
#   elbow that comes back during ACTIVE is replayed,
# - the headset loses tracking during ACTIVE: the last anchor is held (its reported position is
#   ignored), and the anchor follows again once it is tracked,
# - SteamVR standby during ACTIVE cancels it (real standby: test mode restarted with
#   power.turnOffScreensTimeout 0.1, SteamVR enters standby after ~10 s without headset motion).

Restart-TestModeIfNotDefault
if ((Wait-IpcStatus 10).status.snapshot.exists) { Restart-TestMode }
$start = Get-TestModeStart
Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 60; hard_timeout_seconds = 30; heading_mode = 'auto' } | Out-Null

# --- arm without a snapshot
$r = Invoke-IpcCli @('arm')
Write-Host "    arm without snapshot: exit $($r.ExitCode): $($r.Response.error)"
Assert-True ($r.ExitCode -eq 3 -and $r.Text -match 'snapshot') "arm refused without a snapshot (exit $($r.ExitCode)): $($r.Text)"
Assert-True ((Invoke-IpcCli @('--no-vr', 'status')).Response.status.state -eq 'idle') 'still idle'

# --- snapshot without the chest
Send-TestRig @('submit_mode always', 'preset standing_tpose', 'remove_device testrig-chest') | Out-Null
Start-Sleep -Milliseconds 300
$snap = Invoke-Record 300
Send-TestRig @('add_device testrig-chest') | Out-Null
Assert-True (@($snap.devices | Where-Object { $_.serial -eq 'testrig-chest' }).Count -eq 0) 'chest not in the snapshot'
Assert-True (@($snap.devices).Count -eq 10) "10 devices in the snapshot (got $(@($snap.devices).Count))"
function Get-SnapPose([string]$Serial) {
    $d = @($snap.devices | Where-Object { $_.serial -eq $Serial })[0]
    return @{ position = @($d.position); rotation = @($d.rotation) }
}

# Polls vrprobe until: every snapshot device except $Disconnected is replayed under $HmdPosition,
# $Disconnected are not connected, $PassThrough (serial -> pose) are at their real poses.
function Wait-Edge($HmdPosition, [string]$What, [string[]]$Disconnected = @(), [hashtable]$PassThrough = @{}) {
    $deadline = (Get-Date).AddSeconds(5)
    while ($true) {
        $probe = Invoke-VrProbe -Wait 'testrig-hmd'
        try {
            foreach ($d in $snap.devices) {
                $a = Find-ProbeDevice $probe $d.serial
                if ($Disconnected -contains $d.serial) {
                    Assert-True (-not [bool]$a.connected) "$What $($d.serial) disconnected"
                    continue
                }
                Assert-True ([bool]$a.pose_valid) "$What $($d.serial) valid"
                $exp = Get-ReplayedPose $HmdPosition ([Math]::PI) $probe.raw_to_standing (Get-SnapPose $d.serial)
                Assert-Pose $a.raw $exp "$What replayed $($d.serial)" -PosTol 2e-3 -RotTol 1e-4
            }
            foreach ($s in $PassThrough.Keys) { Assert-Pose (Find-ProbeDevice $probe $s).raw $PassThrough[$s] "$What pass-through $s" }
            return
        } catch { if ((Get-Date) -gt $deadline) { throw } }
        Start-Sleep -Milliseconds 200
    }
}

function Enter-ActiveByDashboard([string]$What) {
    Invoke-IpcCli @('--no-vr', 'dashboard', 'open') | Out-Null
    $r = Invoke-IpcCli @('arm')
    Assert-True ($r.ExitCode -eq 0) "$What arm: $($r.Text)"
    $r = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
    Assert-True ($r.Response.status.state -eq 'active') "$What ACTIVE after dashboard close (got $($r.Response.status.state))"
}

$lb = Get-Preset 'lying_back'
$hmd0 = $lb['testrig-hmd'].position

# --- elbows removed, chest outside the snapshot
Send-TestRig @('preset lying_back', 'remove_device testrig-left_elbow', 'remove_device testrig-right_elbow') | Out-Null
Start-Sleep -Milliseconds 300
Enter-ActiveByDashboard 'elbows removed:'
Wait-Edge $hmd0 'elbows removed:' @('testrig-left_elbow', 'testrig-right_elbow') @{ 'testrig-chest' = $lb['testrig-chest'] }
# An elbow coming back during ACTIVE is replayed.
Send-TestRig @('add_device testrig-left_elbow') | Out-Null
Wait-Edge $hmd0 'left elbow back:' @('testrig-right_elbow') @{ 'testrig-chest' = $lb['testrig-chest'] }
Send-TestRig @('add_device testrig-right_elbow') | Out-Null

# --- headset loses tracking during ACTIVE: anchor held
Wait-Edge $hmd0 'before tracking loss:' @() @{ 'testrig-chest' = $lb['testrig-chest'] }
Send-TestRig @('lose_tracking testrig-hmd on', "set_pose testrig-hmd 3 0.2 -2 $($lb['testrig-hmd'].rotation -join ' ')") | Out-Null
Start-Sleep -Milliseconds 500
Wait-Edge $hmd0 'headset not tracked (anchor held):'
Assert-True ((Invoke-IpcCli @('--no-vr', 'status')).Response.status.state -eq 'active') 'still active while the headset is not tracked'
Send-TestRig @('lose_tracking testrig-hmd off') | Out-Null
Wait-Edge @(3, 0.2, -2) 'headset tracked again (anchor follows):'
Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
Send-TestRig @('preset lying_back') | Out-Null
Wait-ProbeMatchesPreset 'lying_back' 3 | Out-Null

# --- SteamVR standby during ACTIVE
Restart-TestMode -ExtraSettings @{ power = @{ turnOffScreensTimeout = 0.1 } }
$start = Get-TestModeStart
Set-DriverConfig @{ auto_end = 'triggers'; timer_seconds = 60; hard_timeout_seconds = 30 } | Out-Null
Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null # headset moves: SteamVR leaves standby
Start-Sleep -Milliseconds 500
Invoke-Record 300 | Out-Null
Send-TestRig @('preset lying_back') | Out-Null
Start-Sleep -Milliseconds 300
Enter-ActiveByDashboard 'standby:'
$t0 = Get-Date
$s = Wait-DriverState 'idle' 28
$secs = ((Get-Date) - $t0).TotalSeconds
Write-Host ("    standby: {0} after {1:N1} s" -f $s.last_message, $secs)
Assert-True ($s.last_message -match 'SteamVR standby') "ACTIVE cancelled by standby (got '$($s.last_message)')"
$log = Get-DriverLogLines $start
Assert-True (@($log | Where-Object { $_ -match 'SteamVR: VREvent_EnterStandbyMode' }).Count -ge 1) 'driver.log: standby event'
Assert-True (@($log | Where-Object { $_ -match 'replay: stopped \(cancel\)' }).Count -ge 1) 'driver.log: replay stopped'
Wait-ProbeMatchesPreset 'lying_back' 3 | Out-Null
Restart-TestMode
