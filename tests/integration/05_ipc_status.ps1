# The driver's IPC pipe answers in test mode: `ipc_cli status` (JSON and text),
# `floor` read from SteamVR, and `dashboard open|close` round trips.
# Only side-effect-free commands: no set_config (would write the user's
# config.json), no arm/record.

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
