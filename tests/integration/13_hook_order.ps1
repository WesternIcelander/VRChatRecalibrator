# Coexistence with another hook on TrackedDevicePoseUpdated (steps 9.1, 9.2), using the test-only
# `testhook` driver: a stand-in for OpenVR Space Calibrator that hooks the same way (lazily from a
# GetGenericInterface detour, MinHook on the function body) and applies a calibration offset
# (30 deg yaw + translation) to every tracker. MinHook chaining: the hook installed last runs first.
#
# A. testhook loads before vrchatrecal (loadPriority 20000): its hook is already there when ours
#    is installed, so ours runs first ("outermost") and testhook runs after ours: status
#    hooks.order = outermost, hooked_before = driver_testhook.dll, a warning, driver.log says so.
# B. testhook loads after vrchatrecal (loadPriority -10) and hooks 3 s later (a driver loaded
#    later): the RunFrame check sees the new jump: order only -> innermost, hooked_after.
# Both: older interface versions that are forwarding thunks (IVRServerDriverHost_005, IVRDriverInput_004)
# or already hooked by someone else are not hooked; SteamVR exits gracefully with both hooks installed.

function Get-HookStatus { return (Invoke-IpcCli @('--no-vr', 'status')).Response.status.hooks }
function Get-GracefulExitCount { return @(Get-Content (Join-Path (Get-SteamVrLogDir) 'vrserver.txt') | Where-Object { $_ -match '\[vrserver\] Graceful exit' }).Count }


# --- A: testhook first
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook -TestHookSettings @{ loadPriority = 20000 }
$start = Get-TestModeStart
$h = Get-HookStatus
Write-Host "    A: order $($h.order), before [$($h.hooked_before -join ', ')], after [$($h.hooked_after -join ', ')]"
Assert-True ($h.pose_hook -eq $true) 'A: pose hook active'
Assert-True ($h.order -eq 'outermost') "A: order outermost (got '$($h.order)')"
Assert-True (@($h.hooked_before) -contains 'driver_testhook.dll') "A: hooked_before has driver_testhook.dll ($($h.hooked_before -join ', '))"
Assert-True ($h.warning -match 'driver_testhook.dll' -and $h.warning -match 'loadPriority') "A: warning (got '$($h.warning)')"
$log = Get-DriverLogLines $start
Assert-True (@($log | Where-Object { $_ -match 'IVRServerDriverHost_006::TrackedDevicePoseUpdated: already hooked by driver_testhook.dll; ours is installed over it, so ours runs FIRST' }).Count -eq 1) 'A: driver.log: already hooked by driver_testhook.dll'
Assert-True (@($log | Where-Object { $_ -match 'IVRServerDriverHost_005::TrackedDevicePoseUpdated at \S+ is already hooked by driver_testhook.dll.*not hooked' }).Count -eq 1) 'A: driver.log: _005 (hooked by testhook) not hooked'
$th = @(Get-TestHookLogLines)
Assert-True (@($th | Where-Object { $_ -match 'pose hook installed: IVRServerDriverHost_006' }).Count -eq 1) 'A: testhook hooked the pose function'
# testhook's offset reaches apps (it runs after ours): trackers are moved, the headset is not.
Send-TestRig @('preset standing_tpose') | Out-Null
Start-Sleep -Milliseconds 500
$probe = Invoke-VrProbe -Wait 'testrig'
$hip = (Find-ProbeDevice $probe 'testrig-hip').raw.position
Assert-True ([Math]::Abs($hip[0] - 0) -gt 0.1) "A: testhook offset applied to testrig-hip (x $($hip[0]))"

$graceful = Get-GracefulExitCount

# --- B: testhook after vrchatrecal, hooking 3 s later
Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -TestHook -TestHookSettings @{ loadPriority = -10; pose_hook_delay_ms = 6000 }
$start = Get-TestModeStart
Assert-True ((Get-GracefulExitCount) -gt $graceful) 'A: SteamVR exited gracefully (vrserver.txt) with both hooks installed'
$h0 = Get-HookStatus
$h = Wait-DriverStatus { param($s) $s.hooks.order -eq 'innermost' } 20 'B: order innermost after testhook hooked'
Write-Host "    B: order $($h0.order) -> $($h.hooks.order), after [$($h.hooks.hooked_after -join ', ')]"
Assert-True (@($h.hooks.hooked_after) -contains 'driver_testhook.dll') 'B: hooked_after has driver_testhook.dll'
Assert-True ([string]::IsNullOrEmpty($h.hooks.warning)) "B: no warning (got '$($h.hooks.warning)')"
$log = Get-DriverLogLines $start
Assert-True (@($log | Where-Object { $_ -match 'hook chain: IVRServerDriverHost_006::TrackedDevicePoseUpdated was hooked over ours by driver_testhook.dll' }).Count -eq 1) 'B: driver.log: hooked over ours'
Assert-True (@($log | Where-Object { $_ -match 'IVRServerDriverHost_005::TrackedDevicePoseUpdated at \S+ is a forwarding thunk.*not hooked' }).Count -eq 1) 'B: driver.log: _005 is a forwarding thunk, not hooked'
Assert-True (@($log | Where-Object { $_ -match 'IVRDriverInput_004::\w+ at \S+ is a forwarding thunk' }).Count -ge 3) 'B: driver.log: IVRDriverInput_004 thunks not hooked'
$vs = Get-Content (Join-Path (Get-SteamVrLogDir) 'vrserver.txt') | Where-Object { $_ -match 'Loaded server driver (testhook|vrchatrecal)' } | Select-Object -Last 2
Assert-True ($vs[0] -match 'vrchatrecal' -and $vs[1] -match 'testhook') "B: vrchatrecal loaded before testhook: $($vs -join ' | ')"
