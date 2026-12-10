# Coexistence with another hook on TrackedDevicePoseUpdated (steps 9.1, 9.2), using the test-only
# `testhook` driver: a stand-in for OpenVR Space Calibrator that hooks the same way (lazily from a
# GetGenericInterface detour, MinHook on the function body) and applies a calibration offset
# (30 deg yaw + translation (0.4, 0, -0.25)) to every tracker. MinHook chaining: the hook installed
# last runs first. We want ours to run last ("innermost"): we record what apps see and our replayed
# poses reach vrserver unchanged.
#
# C. Defaults (the normal case): testhook has Space Calibrator's loadPriority 9999, vrchatrecal ships
#    10000, so ours is installed first and testhook hooks over it: order innermost, no warning; the
#    snapshot holds the calibrated tracker poses, replayed poses (also the ones re-submitted for an
#    only-on-change driver) reach apps without testhook's offset.
# A. testhook loads before vrchatrecal (loadPriority 20000): its hook is already there when ours is
#    installed, ours runs first ("outermost"): status order outermost, hooked_before, a warning; the
#    replayed trackers get testhook's offset on top (the problem 9.2 avoids).
# B. testhook loads after vrchatrecal and hooks 6 s later: the RunFrame check sees the new jump.
# D. testhook loads first but hooks over ours later (no GetGenericInterface hook): at Cleanup ours is
#    no longer the first jump, so it is left installed as pass-through and the DLL pinned instead of
#    erasing testhook's jump; testhook's own cleanup then restores our jump; SteamVR exits gracefully.
# Also: older interface versions that are forwarding thunks (IVRServerDriverHost_005,
# IVRDriverInput_004) or already hooked by someone else are not hooked.

function Get-HookStatus { return (Invoke-IpcCli @('--no-vr', 'status')).Response.status.hooks }
# "[vrserver] Graceful exit" lines logged since $Since (local time). vrserver.txt is moved to
# vrserver.previous.txt when it grows large at a SteamVR start, so both files are read and the
# lines are selected by their timestamp (a plain count of vrserver.txt drops after a rotation).
function Get-GracefulExitCount([DateTime]$Since = [DateTime]::MinValue) {
    $n = 0
    foreach ($f in @('vrserver.previous.txt', 'vrserver.txt')) {
        $p = Join-Path (Get-SteamVrLogDir) $f
        if (-not (Test-Path -LiteralPath $p)) { continue }
        foreach ($l in @(Get-Content -LiteralPath $p | Where-Object { $_ -match '\[vrserver\] Graceful exit' })) {
            $t = [DateTime]::MinValue
            if ($l.Length -ge 28 -and [DateTime]::TryParseExact($l.Substring(0, 28), 'ddd MMM dd yyyy HH:mm:ss.fff',
                    [Globalization.CultureInfo]::InvariantCulture, 'None', [ref]$t) -and $t -ge $Since) { $n++ }
        }
    }
    return $n
}
function Get-LogMatches($Log, [string]$Pattern) { return @($Log | Where-Object { $_ -match $Pattern }).Count }

# testhook's calibration offset applied to a world pose @{ position; rotation }.
$offsetQ = Get-YawQuat (30 * [Math]::PI / 180)
$offsetT = @(0.4, 0.0, -0.25)
function Get-Offset($Pose) {
    $p = Get-QuatRotate $offsetQ $Pose.position
    return @{ position = @(($p[0] + $offsetT[0]), ($p[1] + $offsetT[1]), ($p[2] + $offsetT[2])); rotation = (Get-QuatMul $offsetQ $Pose.rotation) }
}
$trackers = @('testrig-hip', 'testrig-chest', 'testrig-left_foot', 'testrig-right_foot', 'testrig-left_knee',
    'testrig-right_knee', 'testrig-left_elbow', 'testrig-right_elbow')

function Get-SnapPose($Snap, [string]$Serial) {
    $d = @($Snap.devices | Where-Object { $_.serial -eq $Serial })[0]
    return @{ position = @($d.position); rotation = @($d.rotation) }
}

# Records standing_tpose, then arm + dashboard close with lying_back. Returns the snapshot.
function Start-Replay {
    Set-DriverConfig @{ auto_end = 'triggers'; hard_timeout_seconds = 30; heading_mode = 'auto' } | Out-Null
    Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
    Start-Sleep -Milliseconds 300
    $snap = Invoke-Record 300
    Send-TestRig @('preset lying_back') | Out-Null
    Start-Sleep -Milliseconds 300
    Invoke-IpcCli @('--no-vr', 'dashboard', 'open') | Out-Null
    $r = Invoke-IpcCli @('arm')
    Assert-True ($r.ExitCode -eq 0) "arm: $($r.Text)"
    $r = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
    Assert-True ($r.Response.status.state -eq 'active') "ACTIVE after dashboard close (got $($r.Response.status.state))"
    return $snap
}

# Polls vrprobe until every snapshot device is at the expected replayed pose (scriptblock: serial, ideal -> expected).
function Wait-ReplayedAs($Snap, $HmdPosition, [double]$Heading, [scriptblock]$Expect, [string]$What) {
    $deadline = (Get-Date).AddSeconds(5)
    while ($true) {
        $probe = Invoke-VrProbe -Wait 'testrig'
        try {
            foreach ($d in $Snap.devices) {
                $ideal = Get-ReplayedPose $HmdPosition $Heading $probe.raw_to_standing (Get-SnapPose $Snap $d.serial)
                Assert-Pose (Find-ProbeDevice $probe $d.serial).raw (& $Expect $d.serial $ideal) "$What $($d.serial)" -PosTol 2e-3 -RotTol 1e-4
            }
            return
        } catch { if ((Get-Date) -gt $deadline) { throw } }
        Start-Sleep -Milliseconds 200
    }
}

$lb = Get-Preset 'lying_back'
$st = Get-Preset 'standing_tpose'

# --- C: default load priorities (vrchatrecal 10000 > testhook 9999)
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook
$start = Get-TestModeStart
$h = Get-HookStatus
Write-Host "    C: order $($h.order), before [$($h.hooked_before -join ', ')], after [$($h.hooked_after -join ', ')]"
Assert-True ($h.order -eq 'innermost') "C: order innermost (got '$($h.order)')"
Assert-True (@($h.hooked_after) -contains 'driver_testhook.dll') 'C: hooked_after has driver_testhook.dll'
Assert-True ([string]::IsNullOrEmpty($h.warning)) "C: no warning (got '$($h.warning)')"
$vs = @(Get-Content (Join-Path (Get-SteamVrLogDir) 'vrserver.txt') | Where-Object { $_ -match 'Loaded server driver (testhook|vrchatrecal)' } | Select-Object -Last 2)
Assert-True ($vs[0] -match 'vrchatrecal' -and $vs[1] -match 'testhook') "C: vrchatrecal (loadPriority 10000) loaded before testhook (9999): $($vs -join ' | ')"
$log = Get-DriverLogLines $start
Assert-True ((Get-LogMatches $log 'IVRServerDriverHost_005::TrackedDevicePoseUpdated at \S+ is a forwarding thunk.*not hooked') -eq 1) 'C: driver.log: _005 is a forwarding thunk, not hooked'
Assert-True ((Get-LogMatches $log 'IVRDriverInput_004::\w+ at \S+ is a forwarding thunk') -ge 3) 'C: driver.log: IVRDriverInput_004 thunks not hooked'

$snap = Start-Replay
# The snapshot holds what apps saw: trackers with testhook's offset (headset at the origin, heading 0).
Assert-Pose (Get-SnapPose $snap 'testrig-hip') (Get-Offset $st['testrig-hip']) 'C: snapshot hip = calibrated pose' -PosTol 2e-3 -RotTol 1e-4
Assert-Pose (Get-SnapPose $snap 'testrig-left') $st['testrig-left'] 'C: snapshot left hand (not offset)' -PosTol 2e-3 -RotTol 1e-4
Wait-ReplayedAs $snap $lb['testrig-hmd'].position ([Math]::PI) { param($s, $ideal) $ideal } 'C: replayed unchanged'
# Only-on-change driver: replayed poses come from re-submission (our trampoline, not through testhook).
Send-TestRig @('submit_mode on_change') | Out-Null
$hp = @(($lb['testrig-hmd'].position[0] - 0.4), $lb['testrig-hmd'].position[1], ($lb['testrig-hmd'].position[2] + 0.3))
Send-TestRig @("set_pose testrig-hmd $($hp -join ' ') $($lb['testrig-hmd'].rotation -join ' ')") | Out-Null
Wait-ReplayedAs $snap $hp ([Math]::PI) { param($s, $ideal) $ideal } 'C: re-submitted replayed unchanged'
Send-TestRig @('preset lying_back') | Out-Null
Start-Sleep -Milliseconds 300
Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
# Real poses back (re-submitted through the trampoline: they keep testhook's offset, applied before ours).
$probe = Invoke-VrProbe -Wait 'testrig'
foreach ($t in $trackers) { Assert-Pose (Find-ProbeDevice $probe $t).raw (Get-Offset $lb[$t]) "C: real $t after cancel" -PosTol 2e-3 -RotTol 1e-4 }
Send-TestRig @('submit_mode always') | Out-Null

# --- A: testhook first (loadPriority 20000)
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook -TestHookSettings @{ loadPriority = 20000 }
$start = Get-TestModeStart
$h = Get-HookStatus
Write-Host "    A: order $($h.order), before [$($h.hooked_before -join ', ')], after [$($h.hooked_after -join ', ')]"
Assert-True ($h.pose_hook -eq $true) 'A: pose hook active'
Assert-True ($h.order -eq 'outermost') "A: order outermost (got '$($h.order)')"
Assert-True (@($h.hooked_before) -contains 'driver_testhook.dll') "A: hooked_before has driver_testhook.dll ($($h.hooked_before -join ', '))"
Assert-True ($h.warning -match 'driver_testhook.dll' -and $h.warning -match 'loadPriority') "A: warning (got '$($h.warning)')"
$log = Get-DriverLogLines $start
Assert-True ((Get-LogMatches $log 'IVRServerDriverHost_006::TrackedDevicePoseUpdated: already hooked by driver_testhook.dll; ours is installed over it, so ours runs FIRST') -eq 1) 'A: driver.log: already hooked by driver_testhook.dll'
Assert-True ((Get-LogMatches $log 'IVRServerDriverHost_005::TrackedDevicePoseUpdated at \S+ is already hooked by driver_testhook.dll.*not hooked') -eq 1) 'A: driver.log: _005 (hooked by testhook) not hooked'
Assert-True ((Get-LogMatches @(Get-TestHookLogLines) 'pose hook installed: IVRServerDriverHost_006') -eq 1) 'A: testhook hooked the pose function'
$snap = Start-Replay
# We recorded the trackers before testhook's offset, and testhook adds it to the replayed poses.
Assert-Pose (Get-SnapPose $snap 'testrig-hip') $st['testrig-hip'] 'A: snapshot hip = uncalibrated pose' -PosTol 2e-3 -RotTol 1e-4
Wait-ReplayedAs $snap $lb['testrig-hmd'].position ([Math]::PI) { param($s, $ideal) if ($trackers -contains $s) { Get-Offset $ideal } else { $ideal } } 'A: replayed trackers offset by testhook'
Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
$gracefulSince = Get-Date

# --- B: testhook after vrchatrecal, hooking 6 s after its Init
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook -TestHookSettings @{ loadPriority = -10; pose_hook_delay_ms = 6000 }
$start = Get-TestModeStart
Assert-True ((Get-GracefulExitCount $gracefulSince) -ge 1) 'A: SteamVR exited gracefully (vrserver.txt) with both hooks installed'
$h = Wait-DriverStatus { param($s) $s.hooks.order -eq 'innermost' } 20 'B: order innermost after testhook hooked'
Write-Host "    B: order $($h.hooks.order), after [$($h.hooks.hooked_after -join ', ')]"
Assert-True (@($h.hooks.hooked_after) -contains 'driver_testhook.dll') 'B: hooked_after has driver_testhook.dll'
Assert-True ([string]::IsNullOrEmpty($h.hooks.warning)) "B: no warning (got '$($h.hooks.warning)')"
$log = Get-DriverLogLines $start
Assert-True ((Get-LogMatches $log 'hook chain: IVRServerDriverHost_006::TrackedDevicePoseUpdated was hooked over ours by driver_testhook.dll') -eq 1) 'B: driver.log: hooked over ours'

# --- D: testhook loads first, hooks directly over ours 6 s later; cleanup runs in reverse load order
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook -TestHookSettings @{ loadPriority = 20000; lazy_hook = $false; pose_hook_delay_ms = 6000 }
$start = Get-TestModeStart
$h = Wait-DriverStatus { param($s) $s.hooks.order -eq 'innermost' } 20 'D: order innermost after testhook hooked over ours'
$gracefulSince = Get-Date
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path (Get-RepoRoot) 'scripts\steamvr-test.ps1') stop | Out-Host
Assert-True ($LASTEXITCODE -eq 0) 'D: steamvr-test stop'
$log = Get-DriverLogLines $start
$th = @(Get-TestHookLogLines)
Assert-True ((Get-LogMatches $log 'hooks: removed \d+, left 1 installed as pass-through because another hook was installed over ours: IVRServerDriverHost_006::TrackedDevicePoseUpdated \(hooked over by driver_testhook.dll\); DLL pinned') -eq 1) "D: driver.log: hook left in place, DLL pinned: $(@($log | Where-Object { $_ -match 'hooks: (removed|left)' }) -join ' | ')"
Assert-True ((Get-LogMatches $th 'cleanup done') -eq 1) 'D: testhook cleaned up after us'
Assert-True ((Get-GracefulExitCount $gracefulSince) -ge 1) 'D: SteamVR exited gracefully (vrserver.txt)'
Restart-TestMode
