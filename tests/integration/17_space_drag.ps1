# Space drag (step 9.6): OpenVR Advanced Settings moves the play space by changing the standing
# zero through IVRChaperoneSetup (working copy + ShowWorkingSetPreview), without a chaperone
# event and without saving it. `vrprobe space-drag --dy` does the same (nothing is committed;
# steamvr-test.ps1 restores chaperone_info.vrchap anyway).
# - the overlay (running) notices the changed raw->standing transform at its ~4 Hz check and
#   sends `floor` with the play-space offset against the saved chaperone,
# - during ACTIVE the driver applies it at once: replayed devices keep their recorded height
#   above the new floor (standing space), the heading stays latched,
# - the status (and so the overlay's health panel / Record button) warns about the offset, and
#   `record` logs the warning,
# - after the drag ends, the floor and the replay go back and the warning clears.

. (Join-Path (Get-RepoRoot) 'tests\integration\lib\OverlayLib.ps1')
Restart-TestModeIfNotDefault
Stop-AllOverlays
Reset-OverlayImageDir
$start = Get-TestModeStart
Set-DriverConfig @{ auto_end = 'timer'; timer_seconds = 120; hard_timeout_seconds = 120; heading_mode = 'auto' } | Out-Null

Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
Wait-ProbeMatchesPreset 'standing_tpose' 10 | Out-Null
$snap = Invoke-Record 300
$o = $null
$drag = $null
try {
    # Chaperone events are ignored: the floor must follow through the ~4 Hz change check alone.
    $o = Start-Overlay -Extra @('--ignore-chaperone-events')
    $s = (Wait-IpcStatus 10).status
    Assert-True ($null -ne $s.play_space_offset -and [Math]::Abs([double]$s.play_space_offset) -lt 0.005) "play space offset ~0 before the drag (got $($s.play_space_offset))"
    Assert-True ([string]::IsNullOrEmpty($s.floor_warning)) "no floor warning before the drag (got '$($s.floor_warning)')"

    function Get-SnapPose([string]$Serial) {
        $d = @($snap.devices | Where-Object { $_.serial -eq $Serial })[0]
        return @{ position = @($d.position); rotation = @($d.rotation) }
    }
    # Every snapshot device replayed under $HmdPosition for the floor vrprobe sees; standing Y of
    # the replayed headset = recorded height.
    function Wait-Replay($HmdPosition, [string]$What, [double]$ExpectStandingY) {
        $deadline = (Get-Date).AddSeconds(5)
        while ($true) {
            $probe = Invoke-VrProbe -Wait 'testrig-hmd'
            try {
                foreach ($d in $snap.devices) {
                    $a = Find-ProbeDevice $probe $d.serial
                    $exp = Get-ReplayedPose $HmdPosition ([Math]::PI) $probe.raw_to_standing (Get-SnapPose $d.serial)
                    Assert-Pose $a.raw $exp "$What replayed $($d.serial)" -PosTol 2e-3 -RotTol 1e-4
                }
                $h = Find-ProbeDevice $probe 'testrig-hmd'
                Assert-True ([Math]::Abs([double]$h.standing.position[1] - $ExpectStandingY) -lt 2e-3) "$What headset standing y $($h.standing.position[1]) = recorded $ExpectStandingY"
                return $probe
            } catch { if ((Get-Date) -gt $deadline) { throw } }
            Start-Sleep -Milliseconds 200
        }
    }

    $lb = Get-Preset 'lying_back'
    $hmd0 = $lb['testrig-hmd'].position
    $height = [double]$snap.headset_height
    Send-TestRig @('preset lying_back') | Out-Null
    Start-Sleep -Milliseconds 300
    Invoke-IpcCli @('--no-vr', 'dashboard', 'open') | Out-Null
    $r = Invoke-IpcCli @('arm')
    Assert-True ($r.ExitCode -eq 0) "arm: $($r.Text)"
    $r = Invoke-IpcCli @('--no-vr', 'dashboard', 'close')
    Assert-True ($r.Response.status.state -eq 'active') "ACTIVE (got $($r.Response.status.state))"
    $p0 = Wait-Replay $hmd0 'before drag:' $height
    $y0 = [double]$p0.raw_to_standing[7]

    # --- vertical space drag: standing zero 0.3 m up in raw space (floor raised 0.3 m)
    $dragOut = Join-Path (Get-OverlayImageDir) 'space-drag.json'
    Remove-Item -Force -ErrorAction SilentlyContinue $dragOut
    $drag = Start-Process -FilePath (Get-VrProbePath) -ArgumentList @('space-drag', '--dy', '0.3', '--hold', '12', '--out', "`"$dragOut`"") -PassThru -WindowStyle Hidden
    $null = $drag.Handle
    $t0 = Get-Date
    Wait-OverlayLog $o 'floor sent \(changed\)' 10 | Out-Null
    $p1 = Wait-Replay $hmd0 'dragged:' $height
    Write-Host ("    raw_to_standing y {0:N3} -> {1:N3}, floor followed after {2:N1} s" -f $y0, [double]$p1.raw_to_standing[7], ((Get-Date) - $t0).TotalSeconds)
    Assert-True ([Math]::Abs(([double]$p1.raw_to_standing[7] - $y0) + 0.3) -lt 1e-3) 'vrprobe sees the standing zero 0.3 m higher'
    $hmd = Find-ProbeDevice $p1 'testrig-hmd'
    Assert-True ([Math]::Abs([double]$hmd.raw.position[1] - ($height + 0.3)) -lt 2e-3) "replayed headset raw y $($hmd.raw.position[1]) = height + 0.3"
    $s = Wait-DriverStatus { param($x) -not [string]::IsNullOrEmpty($x.floor_warning) } 5 'floor warning'
    Write-Host "    status: play_space_offset $($s.play_space_offset), warning '$($s.floor_warning)'"
    Assert-True ([Math]::Abs([double]$s.play_space_offset + 0.3) -lt 1e-3) "status play_space_offset -0.3 (got $($s.play_space_offset))"
    Assert-True ($s.floor_warning -match 'play space is offset' -and $s.floor_warning -match 'reset it before recording') "warning text: $($s.floor_warning)"
    Assert-True ($s.state -eq 'active') 'still ACTIVE'
    $log = Get-DriverLogLines $start
    Assert-True (@($log | Where-Object { $_ -match 'replay: floor changed during ACTIVE' }).Count -ge 1) 'driver.log: replay follows the floor'
    Assert-True (@($log | Where-Object { $_ -match 'floor: play space is offset -0\.30 m' }).Count -ge 1) 'driver.log: offset warning'
    Assert-True (@(Get-OverlayLogLines $o.Log | Where-Object { $_ -match 'play space offset -0\.300 m' }).Count -ge 1) 'overlay.log: offset measured'
    # Saved chaperone untouched.
    $chap = & (Get-VrProbePath) chaperone | Out-String | ConvertFrom-Json
    Assert-True ([Math]::Abs([double]$chap.live_export.universes[0].standing.translation[1] - $y0) -lt 1e-3) 'saved chaperone unchanged during the drag'

    # record during the offset: the warning is logged (the overlay also shows it on the button)
    Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
    Send-TestRig @('preset standing_tpose') | Out-Null
    Start-Sleep -Milliseconds 300
    $r = Invoke-IpcCli @('record')
    Assert-True ($r.ExitCode -eq 0) "record: $($r.Text)"
    Wait-DriverState 'idle' 10 | Out-Null
    Assert-True (@(Get-DriverLogLines $start | Where-Object { $_ -match 'record: play space is offset' }).Count -ge 1) 'driver.log: record warns about the offset'
    $snap = [IO.File]::ReadAllText((Get-TestSnapshotPath)) | ConvertFrom-Json
    $height = [double]$snap.headset_height

    # --- drag ends (preview hidden, working copy reverted): floor back, warning cleared
    Send-TestRig @('preset lying_back') | Out-Null
    Invoke-IpcCli @('--no-vr', 'dashboard', 'open') | Out-Null
    Invoke-IpcCli @('arm') | Out-Null
    Invoke-IpcCli @('--no-vr', 'dashboard', 'close') | Out-Null
    Assert-True ($drag.WaitForExit(20000)) 'space-drag finished'
    $ev = @(Get-OverlayLogLines $o.Log | ForEach-Object { if ($_ -match 'ignored (VREvent_\w+)') { $Matches[1] } })
    Write-Host "    chaperone events seen (ignored): $(($ev | Select-Object -Unique) -join ', ')"
    $s = Wait-DriverStatus { param($x) [string]::IsNullOrEmpty($x.floor_warning) } 5 'floor warning cleared'
    Assert-True ([Math]::Abs([double]$s.play_space_offset) -lt 0.005) "offset back to ~0 (got $($s.play_space_offset))"
    $p2 = Wait-Replay $hmd0 'after drag:' $height
    Assert-True ([Math]::Abs([double]$p2.raw_to_standing[7] - $y0) -lt 1e-3) 'standing zero back'
    Assert-True ($s.state -eq 'active') 'ACTIVE after the drag'
    Invoke-IpcCli @('--no-vr', 'cancel') | Out-Null
} finally {
    if ($drag -and -not $drag.HasExited) { try { $drag.Kill() } catch { } }
    Stop-Overlay $o
}
Send-TestRig @('preset lying_back') | Out-Null
Wait-ProbeMatchesPreset 'lying_back' 3 | Out-Null
Restart-TestMode
