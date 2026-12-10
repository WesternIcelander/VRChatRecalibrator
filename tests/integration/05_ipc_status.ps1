# The driver's IPC pipe answers in test mode: `ipc_cli status` (JSON and text),
# `floor` read from SteamVR, and `dashboard open|close` round trips.
# The driver runs with data_dir = Get-TestDataDir (set by steamvr-test.ps1), so
# set_config writes the test folder's config.json, never the user's.

$resp = Wait-IpcStatus 20
Assert-True ($resp.ok -eq $true) 'status ok'
$s = $resp.status
Assert-True ($s.protocol_version -eq 1) "protocol_version 1 (got $($s.protocol_version))"
Assert-True ($s.state -eq 'idle') "state idle (got $($s.state))"
Assert-True (-not [string]::IsNullOrEmpty($s.driver_version)) 'driver_version set'
Assert-True ($s.debug_commands -eq ($global:VrcrConfig -eq 'Debug')) "debug_commands matches the $($global:VrcrConfig) build"
Assert-True ($s.overlay_should_quit -eq $false) 'overlay_should_quit false'

# Human-readable output.
$t = Invoke-IpcCli @('--no-vr', 'status') -Text
Assert-True ($t.ExitCode -eq 0) "text status exit 0 (got $($t.ExitCode): $($t.Text))"
Assert-True ($t.Text -match '(?m)^state:\s+idle') "text status shows the state: $($t.Text)"

# Floor transform from the running (test-mode) SteamVR.
$f = Invoke-IpcCli @('floor')
Assert-True ($f.ExitCode -eq 0) "floor exit 0 (got $($f.ExitCode): $($f.Text))"
Assert-True ($f.Response.status.floor_known -eq $true) 'floor_known after floor'

# Dashboard visibility round trip (IDLE stays IDLE).
$o = Invoke-IpcCli @('dashboard', 'open')
Assert-True ($o.ExitCode -eq 0 -and $o.Response.status.dashboard_open -eq $true) "dashboard open: $($o.Text)"
$c = Invoke-IpcCli @('dashboard', 'close')
Assert-True ($c.ExitCode -eq 0 -and $c.Response.status.dashboard_open -eq $false) "dashboard close: $($c.Text)"
Assert-True ($c.Response.status.state -eq 'idle') 'still idle after dashboard open/close'

# Many short connections in a row (reconnects).
for ($i = 0; $i -lt 10; $i++) {
    $r = Invoke-IpcCli @('--no-vr', 'status')
    Assert-True ($r.ExitCode -eq 0) "status #$i exit 0 (got $($r.ExitCode): $($r.Text))"
}

# Debug-only command in a release build is refused (exit 3) without changing state.
if ($global:VrcrConfig -ne 'Debug') {
    $a = Invoke-IpcCli @('--no-vr', 'activate')
    Assert-True ($a.ExitCode -eq 3) "activate refused in release (got $($a.ExitCode))"
    Assert-True ($a.Response.status.state -eq 'idle') 'still idle after refused activate'
}

# The driver logged the IPC server start.
$log = Get-DriverLogLines (Get-TestModeStart).AddSeconds(-2)
Assert-True (@($log | Where-Object { $_ -match 'ipc: listening on' }).Count -ge 1) "driver.log has 'ipc: listening on'"

# The driver uses the test data folder (config, snapshot, log), not %APPDATA%.
Assert-True (@($log | Where-Object { $_ -match 'data folder from setting driver_vrchatrecal.data_dir' }).Count -ge 1) 'driver.log: data folder from setting'
Assert-True (@($log | Where-Object { $_ -match 'snapshot: missing' }).Count -ge 1) 'no snapshot in the fresh test data folder'

# set_config applies, is saved to the test folder's config.json, and invalid values are refused.
$sc = Invoke-IpcCli @('--no-vr', 'set_config', '{\"timer_seconds\":20}')
Assert-True ($sc.ExitCode -eq 0 -and $sc.Response.status.config.timer_seconds -eq 20) "set_config timer_seconds 20: $($sc.Text)"
$cfg = [IO.File]::ReadAllText((Get-TestConfigPath)) | ConvertFrom-Json
Assert-True ($cfg.timer_seconds -eq 20) 'config.json in the test data folder has timer_seconds 20'
$bad = Invoke-IpcCli @('--no-vr', 'set_config', '{\"timer_seconds\":-1}')
Assert-True ($bad.ExitCode -eq 3) "invalid set_config refused (got $($bad.ExitCode))"
Invoke-IpcCli @('--no-vr', 'set_config', '{\"timer_seconds\":10}') | Out-Null

# Status lists the testrig devices; none is covered (no snapshot yet).
$st = (Invoke-IpcCli @('--no-vr', 'status')).Response.status
foreach ($serial in @('testrig-hmd', 'testrig-left', 'testrig-right', 'testrig-hip')) {
    $d = @($st.devices | Where-Object { $_.serial -eq $serial })
    Assert-True ($d.Count -eq 1) "status lists $serial"
    Assert-True ($d[0].connected -eq $true -and $d[0].in_snapshot -eq $false) "$serial connected, not in snapshot"
}
Assert-True ((@($st.devices | Where-Object { $_.serial -eq 'testrig-left' }))[0].role -eq 'left_hand') 'testrig-left role left_hand'
Assert-True ($st.hooks.pose_hook -eq $true) 'status: pose hook active'
Assert-True ($st.triggers.available -eq $false) 'status: triggers not available yet'

# Two clients at once: one connection stays open while ipc_cli is used.
$pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'VRChatRecalibrator', [System.IO.Pipes.PipeDirection]::InOut)
$pipe.Connect(3000)
try {
    $enc = New-Object System.Text.UTF8Encoding($false)
    $w = New-Object System.IO.StreamWriter($pipe, $enc); $w.NewLine = "`n"; $w.AutoFlush = $true
    $rd = New-Object System.IO.StreamReader($pipe, $enc)
    $w.WriteLine('{"cmd":"status","id":7}')
    Assert-True ($rd.ReadLine() -match '"id":7') 'kept-open client answered'
    $r = Invoke-IpcCli @('--no-vr', 'status')
    Assert-True ($r.ExitCode -eq 0) "ipc_cli works while another client is connected (exit $($r.ExitCode))"
    $w.WriteLine('{"cmd":"status","id":8}')
    Assert-True ($rd.ReadLine() -match '"id":8') 'kept-open client still answered'
} finally { $pipe.Dispose() }
