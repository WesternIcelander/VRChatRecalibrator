# Fake T-pose (arm) re-reads snapshot.json, so a file replaced while SteamVR runs is used:
# - a snapshot copied over snapshot.json after a newer recording is what arm loads (device list),
# - a corrupt file refuses arm with the load error, a missing file refuses arm,
# - putting a valid file back makes arm work again (no SteamVR restart).
# Release-safe: uses arm + cancel only.

$start = Get-TestModeStart
$path = Get-TestSnapshotPath
Set-DriverConfig @{ auto_end = 'triggers'; hard_timeout_seconds = 30; timer_seconds = 10 } | Out-Null

function Get-Status { return (Invoke-IpcCli @('--no-vr', 'status')).Response.status }
function Invoke-Arm { return Invoke-IpcCli @('arm') }
function Invoke-Cancel {
    $r = Invoke-IpcCli @('--no-vr', 'cancel')
    Assert-True ($r.ExitCode -eq 0 -and $r.Response.status.state -eq 'idle') "cancel -> idle: $($r.Text)"
}

# --- A: all 11 devices. B: right elbow untracked (10 devices), recorded last so it is in memory.
Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
Wait-ProbeMatchesPreset 'standing_tpose' 10 | Out-Null
$a = Invoke-Record 300
Assert-True (@($a.devices).Count -eq 11) "snapshot A has 11 devices (got $(@($a.devices).Count))"
$textA = [IO.File]::ReadAllText($path)
Send-TestRig @('lose_tracking testrig-right_elbow on') | Out-Null
Start-Sleep -Milliseconds 300
$b = Invoke-Record 300
Send-TestRig @('lose_tracking testrig-right_elbow off') | Out-Null
Assert-True (@($b.devices).Count -eq 10) "snapshot B has 10 devices (got $(@($b.devices).Count))"
Assert-True (@((Get-Status).snapshot.devices).Count -eq 10) 'driver holds B after recording it'

# --- replace the file with A: arm loads it
$utf8 = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText($path, $textA, $utf8)
Assert-True (@((Get-Status).snapshot.devices).Count -eq 10) 'status alone does not re-read the file'
$since = Get-Date
$r = Invoke-Arm
Assert-True ($r.ExitCode -eq 0 -and $r.Response.status.state -eq 'armed') "arm with A on disk: $($r.Text)"
Assert-True (@($r.Response.status.snapshot.devices).Count -eq 11) "arm loaded A from disk (got $(@($r.Response.status.snapshot.devices).Count) devices)"
Assert-True ($r.Response.status.snapshot.recorded_at -eq $a.recorded_at) "recorded_at of A ($($r.Response.status.snapshot.recorded_at))"
Assert-True (@(Get-DriverLogLines $since | Where-Object { $_ -match 'snapshot: loaded \(11 devices' }).Count -ge 1) "driver.log: 'snapshot: loaded (11 devices'"
# While ARMED the file is not re-read (a second arm is refused anyway).
[IO.File]::WriteAllText($path, 'not json', $utf8)
$r2 = Invoke-Arm
Assert-True ($r2.ExitCode -ne 0) 'second arm while ARMED refused'
Assert-True (@($r2.Response.status.snapshot.devices).Count -eq 11 -and [string]::IsNullOrEmpty($r2.Response.status.snapshot.load_error)) 'snapshot kept while ARMED'
Invoke-Cancel

# --- corrupt file: arm refused, load error shown
$r = Invoke-Arm
Assert-True ($r.ExitCode -ne 0) "arm with a corrupt file refused: $($r.Text)"
Assert-True ($r.Response.status.state -eq 'idle') "still idle (got $($r.Response.status.state))"
Assert-True (-not $r.Response.status.snapshot.exists) 'snapshot.exists false after a corrupt file'
Assert-True ($r.Response.status.snapshot.load_error -match 'not valid JSON') "load_error: '$($r.Response.status.snapshot.load_error)'"

# --- missing file: arm refused
Remove-Item $path
$r = Invoke-Arm
Assert-True ($r.ExitCode -ne 0 -and $r.Response.status.state -eq 'idle') "arm without snapshot.json refused: $($r.Text)"
Assert-True (-not $r.Response.status.snapshot.exists -and [string]::IsNullOrEmpty($r.Response.status.snapshot.load_error)) 'no snapshot, no load error'

# --- valid file back: arm works again
[IO.File]::WriteAllText($path, $textA, $utf8)
$r = Invoke-Arm
Assert-True ($r.ExitCode -eq 0 -and $r.Response.status.state -eq 'armed') "arm after restoring the file: $($r.Text)"
Assert-True ($r.Response.status.snapshot.exists -and @($r.Response.status.snapshot.devices).Count -eq 11) 'A loaded again'
Invoke-Cancel

Send-TestRig @('preset standing_tpose') | Out-Null
