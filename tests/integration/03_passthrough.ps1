# Pose hook in pass-through mode (steps 3.1-3.3):
# - the TrackedDevicePoseUpdated hook is active in vrserver,
# - it sees every testrig pose (testrig is another driver: proves the hook on the shared
#   host function catches other drivers' submissions), and the serial map has every
#   testrig serial with the right class/role,
# - poses reach apps unchanged: vrprobe equals the scripted poses to float precision
#   (testrig submits identity worldFromDriver/driverFromHead, so raw pose = scripted pose),
# - a device that disconnects and reconnects is shown as such in the device list.

$start = Get-TestModeStart
$preset = Get-Preset 'standing_tpose'
$serials = @($preset.Keys | Sort-Object)

# Tight tolerances: apps get poses as float matrices (~1e-7 relative).
function Wait-ExactPreset([string]$Name, [double]$TimeoutSeconds = 5) {
    $expected = Get-Preset $Name
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $probe = Invoke-VrProbe -Wait 'testrig'
        try {
            foreach ($serial in $expected.Keys) {
                $d = Find-ProbeDevice $probe $serial
                Assert-True ($null -ne $d -and [bool]$d.connected -and [bool]$d.pose_valid) "$serial connected and valid"
                Assert-Pose $d.raw $expected[$serial] "$Name/$serial raw" -PosTol 2e-6 -RotTol 1e-6
            }
            return $probe
        } catch { if ((Get-Date) -gt $deadline) { throw } }
        Start-Sleep -Milliseconds 200
    }
}

# --- hook installed
$log = Get-DriverLogLines $start.AddSeconds(-2)
Assert-True (@($log | Where-Object { $_ -match 'hooks: pose hook active \(IVRServerDriverHost_006' }).Count -ge 1) "driver.log has 'pose hook active (IVRServerDriverHost_006...'"
Assert-True (@($log | Where-Object { $_ -match 'pose hook NOT active|pose hook unavailable' }).Count -eq 0) 'no pose hook failure logged'
Assert-True (@($log | Where-Object { $_ -match 'TrackedDevicePoseUpdated is vtable index 1 ' }).Count -ge 1) 'vtable index 1 logged'

# --- pass-through is exact (within float precision) for several presets and an odd pose
foreach ($p in @('standing_tpose', 'lying_back', 'lying_side', 'seated')) {
    Send-TestRig @("preset $p") | Out-Null
    Wait-ExactPreset $p 5 | Out-Null
}
Send-TestRig @('set_pose testrig-chest 0.123456 1.3579 -0.97531 0.8660254 0.1 0.4 -0.2786391') | Out-Null
$q = @(0.8660254, 0.1, 0.4, -0.2786391)
$n = [Math]::Sqrt(($q | ForEach-Object { $_ * $_ } | Measure-Object -Sum).Sum)
$q = @($q | ForEach-Object { $_ / $n })
$deadline = (Get-Date).AddSeconds(5)
while ($true) {
    $d = Find-ProbeDevice (Invoke-VrProbe -Wait 'testrig') 'testrig-chest'
    try {
        Assert-Pose $d.raw @{ position = @(0.123456, 1.3579, -0.97531); rotation = $q } 'set_pose chest' -PosTol 2e-6 -RotTol 1e-6
        break
    } catch { if ((Get-Date) -gt $deadline) { throw } ; Start-Sleep -Milliseconds 200 }
}
Send-TestRig @('preset standing_tpose') | Out-Null

# --- serial map: every testrig device logged once with class/role/model
$expectClass = @{ 'testrig-hmd' = 'hmd'; 'testrig-left' = 'controller'; 'testrig-right' = 'controller' }
$expectRole = @{ 'testrig-left' = 'left'; 'testrig-right' = 'right' }
$deadline = (Get-Date).AddSeconds(10)
while ($true) {
    $log = Get-DriverLogLines $start.AddSeconds(-2)
    try {
        foreach ($s in $serials) {
            $line = @($log | Where-Object { $_ -match "device \[\d+\] new: serial=$([regex]::Escape($s)) " }) | Select-Object -Last 1
            Assert-True ($null -ne $line) "driver.log has 'device [..] new: serial=$s'"
            $cls = if ($expectClass.ContainsKey($s)) { $expectClass[$s] } else { 'tracker' }
            Assert-True ($line -match "class=$cls ") "$s class=$cls : $line"
            if ($expectRole.ContainsKey($s)) { Assert-True ($line -match "role=$($expectRole[$s]) ") "$s role=$($expectRole[$s]) : $line" }
            Assert-True ($line -match 'model="testrig (hmd|controller|tracker)"') "$s model : $line"
        }
        break
    } catch { if ((Get-Date) -gt $deadline) { throw } ; Start-Sleep -Milliseconds 500 }
}

# --- periodic device list (every 5 s) shows every serial with a pose rate > 0
function Get-LastDeviceList([DateTime]$Since) {
    $l = @(Get-DriverLogLines $Since | Where-Object { $_ -match 'devices \(\d+\): ' }) | Select-Object -Last 1
    return $l
}
$t0 = Get-Date
$deadline = $t0.AddSeconds(15)
while ($true) {
    # Two lines after $t0 so the rate covers a full interval.
    $lines = @(Get-DriverLogLines $t0 | Where-Object { $_ -match 'devices \(\d+\): ' })
    if ($lines.Count -ge 2) { break }
    if ((Get-Date) -gt $deadline) { throw "no two 'devices (N):' lines within 15 s (got $($lines.Count))" }
    Start-Sleep -Milliseconds 500
}
$list = $lines[-1]
Write-Host "  $list"
foreach ($s in $serials) {
    $m = [regex]::Match($list, "\d+:$([regex]::Escape($s))\((\w+),([\w-]+),(\d+)Hz([^)]*)\)")
    Assert-True $m.Success "device list has $s"
    Assert-True ([int]$m.Groups[3].Value -gt 10) "$s pose rate > 10 Hz (got $($m.Groups[3].Value))"
    Assert-True ($m.Groups[4].Value -eq '') "$s connected and valid (flags '$($m.Groups[4].Value)')"
}

# --- disconnect / reconnect is reflected in the device list
Send-TestRig @('remove_device testrig-left_elbow') | Out-Null
$t1 = Get-Date
$deadline = $t1.AddSeconds(12)
while ($true) {
    $l = Get-LastDeviceList $t1
    if ($l -and $l -match 'testrig-left_elbow\([^)]*disconnected') { break }
    if ((Get-Date) -gt $deadline) { throw "testrig-left_elbow not shown as disconnected: $l" }
    Start-Sleep -Milliseconds 500
}
Send-TestRig @('add_device testrig-left_elbow') | Out-Null
$t2 = Get-Date
$deadline = $t2.AddSeconds(12)
while ($true) {
    $l = Get-LastDeviceList $t2
    if ($l -and $l -match 'testrig-left_elbow\(tracker,[\w-]+,\d+Hz\)') { break }
    if ((Get-Date) -gt $deadline) { throw "testrig-left_elbow not shown as connected again: $l" }
    Start-Sleep -Milliseconds 500
}
# Reconnect refreshes the properties; unchanged info is not logged as 'changed'.
$changed = @(Get-DriverLogLines $t2 | Where-Object { $_ -match 'device \[\d+\] changed: serial=testrig-left_elbow' })
Assert-True ($changed.Count -eq 0) 'no spurious "changed" line after reconnect'
Wait-ExactPreset 'standing_tpose' 5 | Out-Null
