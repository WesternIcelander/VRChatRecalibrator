# Overlay lifecycle (steps 12.1, 12.2): the driver starts the package's overlay
# (build\package\vrchatrecal\bin\win64\vrchatrecal_overlay.exe) with SteamVR and it exits with SteamVR.
# Test mode normally sets driver_vrchatrecal.launch_overlay = false (the other tests start their own
# overlay); this test restarts test mode with it true, three times:
#   1. graceful quit (testrig `quit` = VREvent_DriverRequestedQuit, as `steamvr-test.ps1 stop` does),
#   2. graceful quit again,
#   3. "crash": every SteamVR process of the session killed, so the driver's Cleanup never runs; the
#      Job Object (kill on job close) must take the overlay down with vrserver.
# After each: no vrchatrecal_overlay.exe left. In session 1 also, with the driver-started overlay and
# no debug-only features (so this also runs in Release): the overlay reports the dashboard to the
# driver; arm (ipc_cli) -> system button closes the dashboard -> ACTIVE (T-pose at standing height) ->
# both triggers released and pulled -> IDLE; a second, manually started overlay exits at once (code 4).

. (Join-Path (Get-RepoRoot) 'tests\integration\lib\OverlayLib.ps1')

$packageExe = [IO.Path]::GetFullPath((Join-Path (Get-RepoRoot) 'build\package\vrchatrecal\bin\win64\vrchatrecal_overlay.exe'))
$overlayLog = Join-Path (Get-TestDataDir) 'overlay.log'

function Get-OverlayProcs {
    return , @(Get-CimInstance Win32_Process -Filter "Name='vrchatrecal_overlay.exe'" -ErrorAction SilentlyContinue)
}

# Waits until exactly one overlay runs, started by vrserver from the package; returns it (CIM).
function Wait-DriverStartedOverlay([int]$Cycle) {
    $deadline = (Get-Date).AddSeconds(20)
    while ($true) {
        $procs = Get-OverlayProcs
        if ($procs.Count -eq 1) { break }
        if ((Get-Date) -gt $deadline) { throw "cycle ${Cycle}: expected one vrchatrecal_overlay.exe, found $($procs.Count)" }
        Start-Sleep -Milliseconds 250
    }
    $o = $procs[0]
    Assert-True ([string]$o.ExecutablePath -ieq $packageExe) "cycle ${Cycle}: overlay runs from the package ($($o.ExecutablePath))"
    $server = @(Get-Process vrserver -ErrorAction SilentlyContinue)
    Assert-True ($server.Count -eq 1) "cycle ${Cycle}: one vrserver"
    Assert-True ([int]$o.ParentProcessId -eq $server[0].Id) "cycle ${Cycle}: overlay started by vrserver (parent $($o.ParentProcessId), vrserver $($server[0].Id))"
    $start = Get-TestModeStart
    $deadline = (Get-Date).AddSeconds(10)
    while (-not (@(Get-DriverLogLines $start | Where-Object { $_ -match 'overlay: started .*\(pid (\d+), job: kill on close\)' }).Count -ge 1)) {
        if ((Get-Date) -gt $deadline) { throw "cycle ${Cycle}: driver.log has no 'overlay: started ... job: kill on close'" }
        Start-Sleep -Milliseconds 250
    }
    $line = @(Get-DriverLogLines $start | Where-Object { $_ -match 'overlay: started ' })[-1]
    Assert-True ($line -match "pid $($o.ProcessId),") "cycle ${Cycle}: driver.log names the overlay's pid: $line"
    # Connected to the driver (overlay.log in the test data folder, as the driver-started overlay
    # reads driver_vrchatrecal.data_dir).
    $deadline = (Get-Date).AddSeconds(60)
    while (-not (@(Get-OverlayLogLines $overlayLog | Where-Object { $_ -match 'driver connected' }).Count -ge 1)) {
        if ((Get-Date) -gt $deadline) { throw "cycle ${Cycle}: overlay.log has no 'driver connected':`n$((Get-OverlayLogLines $overlayLog) -join "`n")" }
        Start-Sleep -Milliseconds 250
    }
    return $o
}

# Waits until the process with this id is gone.
function Wait-ProcessGone([int]$Id, [double]$TimeoutSeconds, [string]$What) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while (Get-Process -Id $Id -ErrorAction SilentlyContinue) {
        if ((Get-Date) -gt $deadline) { throw "$What (pid $Id) still running after $TimeoutSeconds s" }
        Start-Sleep -Milliseconds 200
    }
}

function Set-Triggers([double]$Left, [double]$Right) {
    $inv = [Globalization.CultureInfo]::InvariantCulture
    $l = $Left.ToString($inv); $r = $Right.ToString($inv)
    Send-TestRig @("set_input testrig-left /input/trigger/value $l", "set_input testrig-right /input/trigger/value $r",
        "set_input testrig-left /input/trigger/click $(if ($Left -ge 0.8) { 1 } else { 0 })",
        "set_input testrig-right /input/trigger/click $(if ($Right -ge 0.8) { 1 } else { 0 })") | Out-Null
}

# The flow from the user guide with the driver-started overlay (Release-safe: no test clicks).
function Test-DashboardFlow {
    Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
    Wait-ProbeMatchesPreset 'standing_tpose' 10 | Out-Null
    Wait-DriverStatus { param($s) $s.triggers.available -eq $true } 20 'trigger detection available' | Out-Null
    $snap = Invoke-Record 300
    Set-DriverConfig @{ auto_end = 'triggers'; trigger_threshold = 0.8; trigger_confirm_delay_ms = 300; hard_timeout_seconds = 30 } | Out-Null
    Send-TestRig @('preset lying_back') | Out-Null
    Wait-ProbeMatchesPreset 'lying_back' 5 | Out-Null
    Set-Triggers 0 0

    Show-OverlayDashboard | Out-Null
    Wait-DriverStatus { param($s) $s.dashboard_open -eq $true } 5 'dashboard open reported by the overlay' | Out-Null
    $r = Invoke-IpcCli @('arm')
    Assert-True ($r.ExitCode -eq 0 -and $r.Response.status.state -eq 'armed') "arm accepted: $($r.Text)"
    Send-SystemButton
    $active = Wait-DriverState 'active' 5
    Assert-True ($active.last_message -eq 'ARMED -> ACTIVE (dashboard closed)') "ACTIVE by the dashboard close: $($active.last_message)"
    $probe = Invoke-VrProbe -Wait 'testrig'
    $hmd = Find-ProbeDevice $probe 'testrig-hmd'
    Assert-Near $hmd.standing.position[1] $snap.headset_height 0.01 'replayed headset at the recorded standing height'
    Set-Triggers 1 0
    Start-Sleep -Milliseconds 800
    Assert-True ((Wait-IpcStatus 5).status.state -eq 'active') 'one trigger alone does not end ACTIVE'
    Set-Triggers 0 0
    Start-Sleep -Milliseconds 300
    Set-Triggers 0.95 0.95
    Start-Sleep -Milliseconds 300
    Set-Triggers 0 0 # fake mode ends on triggers up
    $idle = Wait-DriverState 'idle' 5
    Assert-True ($idle.last_message -eq 'ACTIVE -> IDLE (triggers)') "ended by the triggers: $($idle.last_message)"
    Wait-ProbeMatchesPreset 'lying_back' 3 | Out-Null
    $log = Get-OverlayLogLines $overlayLog
    Assert-True (@($log | Where-Object { $_ -match 'dashboard closed' }).Count -ge 1) 'overlay reported the dashboard close'
    Send-TestRig @('preset standing_tpose') | Out-Null

    # A second, manually started copy exits at once.
    $secondLog = Join-Path (Get-OverlayImageDir) 'overlay-second-18.log'
    $second = Start-Process -FilePath $packageExe -ArgumentList @('--log', "`"$secondLog`"") -PassThru
    $null = $second.Handle
    Assert-True ($second.WaitForExit(5000)) 'second overlay copy exits'
    Assert-True ($second.ExitCode -eq 4) "second copy exit code 4 (got $($second.ExitCode))"
    Assert-True ((Get-OverlayProcs).Count -eq 1) 'the driver-started overlay keeps running'
}

Stop-AllOverlays
try {
    for ($cycle = 1; $cycle -le 3; $cycle++) {
        Restart-TestMode -TestrigSettings @{ device_creation_delay_ms = 3000 } -DriverSettings @{ launch_overlay = $true }
        $o = Wait-DriverStartedOverlay $cycle
        Write-Host "    cycle ${cycle}: overlay pid $($o.ProcessId) started by vrserver"
        if ($cycle -eq 1) { Test-DashboardFlow }

        $server = (Get-Process vrserver)[0]
        $start = Get-TestModeStart
        if ($cycle -lt 3) {
            # Graceful quit, as steamvr-test.ps1 stop does it.
            Send-TestRig @('quit') | Out-Null
            Wait-ProcessGone $server.Id 30 "cycle ${cycle}: vrserver"
            Wait-ProcessGone ([int]$o.ProcessId) 5 "cycle ${cycle}: overlay after SteamVR quit"
            $ol = Get-OverlayLogLines $overlayLog
            Assert-True (@($ol | Where-Object { $_ -match 'VREvent_Quit|driver asked the overlay to quit' }).Count -ge 1) "cycle ${cycle}: overlay quit on request:`n$($ol -join "`n")"
            Assert-True (@($ol | Where-Object { $_ -match '\] exit$|exit$' }).Count -ge 1) "cycle ${cycle}: overlay exited cleanly"
            $dl = @(Get-DriverLogLines $start | Where-Object { $_ -match 'overlay: (exited|had already exited|still running)' })
            Assert-True ($dl.Count -ge 1) "cycle ${cycle}: driver Cleanup handled the overlay"
            Assert-True (-not ($dl[-1] -match 'still running')) "cycle ${cycle}: overlay did not need terminating: $($dl[-1])"
            Write-Host "    cycle ${cycle}: $($dl[-1].Substring(24))"
        } else {
            # Crash: kill the whole session without Cleanup (vrmonitor/vrstartup first, so nothing
            # relaunches vrserver). The job handle dies with vrserver, Windows kills the overlay.
            $since = [DateTime]::new([long](([IO.File]::ReadAllText((Get-TestStatePath)) | ConvertFrom-Json).startedUtcTicks), [DateTimeKind]::Utc).ToLocalTime().AddSeconds(-1)
            $names = @('vrmonitor', 'vrstartup', 'vrserver', 'vrcompositor', 'vrdashboard', 'vrwebhelper', 'vrserverhelper', 'vrprismhost')
            $killAt = Get-Date
            foreach ($n in $names) {
                foreach ($p in @(Get-Process $n -ErrorAction SilentlyContinue | Where-Object { $_.StartTime -ge $since })) {
                    try { $p.Kill() } catch { }
                }
            }
            Wait-ProcessGone $server.Id 10 'cycle 3: killed vrserver'
            Wait-ProcessGone ([int]$o.ProcessId) 5 'cycle 3: overlay after vrserver was killed (job object)'
            Assert-True (-not (@(Get-DriverLogLines $start | Where-Object { $_ -match 'vrchatrecal cleanup' }).Count -ge 1)) 'cycle 3: Cleanup did not run (killed)'
            # Anything SteamVR started in reaction to the kill belongs to this run: close it too.
            $quietUntil = (Get-Date).AddSeconds(5)
            while ((Get-Date) -lt $quietUntil) {
                foreach ($p in @(Get-Process $names -ErrorAction SilentlyContinue | Where-Object { $_.StartTime -ge $killAt.AddSeconds(-1) })) {
                    Write-Host "    closing $($p.ProcessName) ($($p.Id)) started after the kill" -ForegroundColor Yellow
                    try { $p.Kill() } catch { }
                    $quietUntil = (Get-Date).AddSeconds(5)
                }
                Start-Sleep -Milliseconds 250
            }
        }
        Assert-True ((Get-OverlayProcs).Count -eq 0) "cycle ${cycle}: no vrchatrecal_overlay.exe left"
    }
} finally {
    # Back to the default test mode (no driver-started overlay) for any later test.
    Restart-TestMode
}
Assert-True ((Get-OverlayProcs).Count -eq 0) 'default test mode: driver does not start the overlay'
Assert-True (@(Get-DriverLogLines (Get-TestModeStart) | Where-Object { $_ -match 'overlay: not started \(driver_vrchatrecal.launch_overlay is false\)' }).Count -eq 1) 'launch_overlay false logged'
