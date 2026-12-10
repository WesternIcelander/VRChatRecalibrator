# Hook failures (step 9.3): forced through the test-only setting driver_vrchatrecal.debug_hook_failure.
# - interface_version: only a bogus IVRServerDriverHost / IVRDriverInput version is looked up,
# - create_hook: MH_CreateHook reports a failure for every hook.
# Each time: vrserver keeps running, testrig poses still reach apps unchanged, status reports the pose
# hook unavailable with the reason and trigger detection unavailable, record (and activate) are refused.

$cases = @(
    @{ Mode = 'interface_version'; Error = 'no IVRServerDriverHost version could be hooked'; Log = 'GetGenericInterface\(IVRServerDriverHost_999\)' },
    @{ Mode = 'create_hook'; Error = 'MH_CreateHook IVRServerDriverHost_006::TrackedDevicePoseUpdated: MH_ERROR_NOT_EXECUTABLE'; Log = 'MH_CreateHook failure forced by debug_hook_failure' }
)
foreach ($c in $cases) {
    Restart-TestMode -DriverSettings @{ debug_hook_failure = $c.Mode }
    $start = Get-TestModeStart
    $s = (Wait-IpcStatus 10).status
    Write-Host "    $($c.Mode): pose_hook $($s.hooks.pose_hook), error '$($s.hooks.error)'; triggers: $($s.triggers.reason)"
    Assert-True ($s.hooks.pose_hook -eq $false) "$($c.Mode): pose hook unavailable"
    Assert-True ($s.hooks.error -eq $c.Error) "$($c.Mode): error '$($c.Error)' (got '$($s.hooks.error)')"
    Assert-True ($s.triggers.available -eq $false -and $s.triggers.reason -match '^input hooks not active') "$($c.Mode): triggers unavailable (got '$($s.triggers.reason)')"
    $log = Get-DriverLogLines $start
    Assert-True (@($log | Where-Object { $_ -match "hooks: debug_hook_failure = $($c.Mode)" }).Count -eq 1) "$($c.Mode): driver.log: fault injection logged"
    Assert-True (@($log | Where-Object { $_ -match $c.Log }).Count -ge 1) "$($c.Mode): driver.log: $($c.Log)"
    Assert-True (@($log | Where-Object { $_ -match 'hooks: pose hook NOT active' }).Count -eq 1) "$($c.Mode): driver.log: pose hook NOT active"
    Assert-True (@($log | Where-Object { $_ -match 'trigger: input hooks NOT active' }).Count -eq 1) "$($c.Mode): driver.log: input hooks NOT active"
    # vrserver is fine and poses pass through.
    Send-TestRig @('preset seated') | Out-Null
    Wait-ProbeMatchesPreset 'seated' 5 | Out-Null
    Assert-True (@(Get-Process vrserver -ErrorAction SilentlyContinue).Count -eq 1) "$($c.Mode): vrserver running"
    $r = Invoke-IpcCli @('record')
    Assert-True ($r.ExitCode -eq 3 -and $r.Text -match 'pose hook not active') "$($c.Mode): record refused (exit $($r.ExitCode)): $($r.Text)"
    if ($global:VrcrConfig -eq 'Debug') {
        $r = Invoke-IpcCli @('activate')
        Assert-True ($r.ExitCode -eq 3) "$($c.Mode): activate refused (exit $($r.ExitCode)): $($r.Text)"
    }
    Send-TestRig @('preset standing_tpose') | Out-Null
}
Restart-TestMode
