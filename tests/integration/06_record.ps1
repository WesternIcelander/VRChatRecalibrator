# Recording (step 6.2/6.3): testrig standing_tpose -> `ipc_cli record` -> snapshot.json in the
# test data folder matches the preset geometry in frame S (headset at the origin on the floor,
# facing -Z), every testrig serial present with class/role, headset height = standing height,
# the previous snapshot kept as snapshot.prev.json, a device that isn't tracked is left out.

$start = Get-TestModeStart
$preset = Get-Preset 'standing_tpose'
# The user's own snapshot (if any) must not be touched by test runs.
$userSnapshot = Join-Path $env:APPDATA 'VRChatRecalibrator\snapshot.json'
$userHash = Get-FileHashOrNull $userSnapshot
$serials = @($preset.Keys | Sort-Object)

Send-TestRig @('preset standing_tpose') | Out-Null
$probe = Wait-ProbeMatchesPreset 'standing_tpose' 10
$r2s = $probe.raw_to_standing
$hmdRaw = $preset['testrig-hmd'].position
$floorY = Get-FloorYRaw $r2s $hmdRaw[0] $hmdRaw[2]
$standingHeight = (Find-ProbeDevice $probe 'testrig-hmd').standing.position[1]
Write-Host "  floor y (raw) under the headset: $floorY, headset standing height: $standingHeight"

# --- refusals
$s = (Invoke-IpcCli @('--no-vr', 'status')).Response.status
Assert-True ($s.state -eq 'idle') "idle before recording (got $($s.state))"

# --- record with a visible countdown
Set-DriverConfig @{ record_countdown_seconds = 1; record_window_ms = 500 } | Out-Null
$r = Invoke-IpcCli @('record')
Assert-True ($r.ExitCode -eq 0) "record accepted (exit $($r.ExitCode)): $($r.Text)"
Assert-True ($r.Response.status.state -eq 'recording') "state recording (got $($r.Response.status.state))"
Assert-True ($r.Response.status.countdown_seconds -gt 0) 'countdown shown'
$again = Invoke-IpcCli @('--no-vr', 'record')
Assert-True ($again.ExitCode -eq 3) "second record refused while recording (got $($again.ExitCode))"
$s = Wait-DriverState 'idle' 10
Assert-True ($s.last_message -match 'recording done') "recording done (got '$($s.last_message)')"
Assert-True ($s.snapshot.exists -eq $true) 'status: snapshot exists'

$path = Get-TestSnapshotPath
Assert-True (Test-Path $path) "snapshot written to the test data folder: $path"
$firstText = [IO.File]::ReadAllText($path)
$snap = $firstText | ConvertFrom-Json
Assert-True ($snap.version -eq 1) 'snapshot version 1'
Assert-True ($snap.heading_source -eq 'forward') "heading_source forward (got $($snap.heading_source))"
Assert-Near $snap.headset_height $standingHeight 1e-3 'headset_height = standing height of the headset'

# --- geometry: in S every device is at its preset raw pose shifted down to the floor
# (standing_tpose faces -Z at the origin, so S is the raw axes moved to the floor under the headset).
Assert-True (@($snap.devices).Count -eq $serials.Count) "all $($serials.Count) devices recorded (got $(@($snap.devices).Count))"
foreach ($serial in $serials) {
    $d = @($snap.devices | Where-Object { $_.serial -eq $serial })
    Assert-True ($d.Count -eq 1) "$serial in the snapshot"
    $p = $preset[$serial]
    $expected = @{ position = @(($p.position[0] - $hmdRaw[0]), ($p.position[1] - $floorY), ($p.position[2] - $hmdRaw[2])); rotation = $p.rotation }
    Assert-Pose $d[0] $expected "snapshot $serial" -PosTol 1e-3 -RotTol 1e-5
}
$byClass = @{ 'testrig-hmd' = @('hmd', 'hmd'); 'testrig-left' = @('controller', 'left_hand'); 'testrig-right' = @('controller', 'right_hand'); 'testrig-hip' = @('tracker', '') }
foreach ($k in $byClass.Keys) {
    $d = @($snap.devices | Where-Object { $_.serial -eq $k })[0]
    Assert-True ($d.device_class -eq $byClass[$k][0]) "$k device_class $($byClass[$k][0]) (got $($d.device_class))"
    Assert-True ("$($d.role)" -eq $byClass[$k][1]) "$k role '$($byClass[$k][1])' (got '$($d.role)')"
}
$st = (Invoke-IpcCli @('--no-vr', 'status')).Response.status
foreach ($serial in $serials) {
    $d = @($st.devices | Where-Object { $_.serial -eq $serial })
    Assert-True ($d.Count -eq 1 -and $d[0].in_snapshot -eq $true) "status: $serial covered by the snapshot"
}

# --- second recording at another place / heading: .prev keeps the first one; S is the same
Send-TestRig @('set_pose testrig-hip 0.05 1.02 -0.10 1 0 0 0') | Out-Null
Start-Sleep -Milliseconds 300
$snap2 = Invoke-Record 500
Assert-True (Test-Path (Join-Path (Get-TestDataDir) 'snapshot.prev.json')) 'snapshot.prev.json written'
$prevText = [IO.File]::ReadAllText((Join-Path (Get-TestDataDir) 'snapshot.prev.json'))
Assert-True ($prevText -eq $firstText) 'snapshot.prev.json is the first snapshot'
$hip = @($snap2.devices | Where-Object { $_.serial -eq 'testrig-hip' })[0]
Assert-Pose $hip @{ position = @((0.05 - $hmdRaw[0]), (1.02 - $floorY), (-0.10 - $hmdRaw[2])); rotation = @(1, 0, 0, 0) } 'second snapshot hip' -PosTol 1e-3

# --- a device that isn't tracked at recording time is left out
Send-TestRig @('preset standing_tpose', 'lose_tracking testrig-right_elbow on') | Out-Null
Start-Sleep -Milliseconds 300
$snap3 = Invoke-Record 300
Assert-True (@($snap3.devices | Where-Object { $_.serial -eq 'testrig-right_elbow' }).Count -eq 0) 'untracked right elbow not in the snapshot'
Assert-True (@($snap3.devices).Count -eq ($serials.Count - 1)) 'every other device recorded'
Send-TestRig @('lose_tracking testrig-right_elbow off') | Out-Null

# --- no headset pose: the recording fails cleanly and keeps the old snapshot
$keep = [IO.File]::ReadAllText($path)
Send-TestRig @('lose_tracking testrig-hmd on') | Out-Null
Start-Sleep -Milliseconds 300
$nohmd = Invoke-IpcCli @('record')
Assert-True ($nohmd.ExitCode -eq 3 -and $nohmd.Text -match 'no tracked headset') "record refused without a tracked headset (exit $($nohmd.ExitCode)): $($nohmd.Text)"
Send-TestRig @('lose_tracking testrig-hmd off') | Out-Null
Assert-True ([IO.File]::ReadAllText($path) -eq $keep) 'snapshot unchanged after the refused recording'

# --- driver.log
$log = Get-DriverLogLines $start.AddSeconds(-2)
Assert-True (@($log | Where-Object { $_ -match 'recording: snapshot saved to .*: 11 devices' }).Count -ge 1) "driver.log: 'snapshot saved ... 11 devices'"
Assert-True (@($log | Where-Object { $_ -match 'RECORDING -> IDLE \(recording done\)' }).Count -ge 3) 'driver.log: three recordings done'

# Leave a full standing_tpose snapshot behind for later tests.
Send-TestRig @('preset standing_tpose') | Out-Null
Start-Sleep -Milliseconds 300
Invoke-Record 300 | Out-Null
Assert-True ((Get-FileHashOrNull $userSnapshot) -eq $userHash) "the user's $userSnapshot is unchanged"
