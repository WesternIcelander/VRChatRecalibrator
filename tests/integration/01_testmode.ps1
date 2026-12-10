# SteamVR runs in test mode: every testrig device is visible at its preset pose,
# presets and single poses can be changed over the pipe, and vrchatrecal loaded.
# (The restore checks after `stop` are done by scripts/run-integration.ps1.)

$start = Get-TestModeStart

# Initial preset (driver_testrig.initial_preset = standing_tpose).
$probe = Wait-ProbeMatchesPreset 'standing_tpose' 15
$hmd = Find-ProbeDevice $probe 'testrig-hmd'
Assert-True ($hmd.class -eq 'hmd') 'testrig-hmd is the HMD'
# vrserver assigns controller roles (from Prop_ControllerRoleHint_Int32) asynchronously, shortly
# after the devices are activated: right after start the probe can still report 'none'.
$deadline = (Get-Date).AddSeconds(15)
while ($true) {
    try {
        Assert-True ((Find-ProbeDevice $probe 'testrig-left').role -eq 'left') 'testrig-left has the left hand role'
        Assert-True ((Find-ProbeDevice $probe 'testrig-right').role -eq 'right') 'testrig-right has the right hand role'
        break
    } catch { if ((Get-Date) -gt $deadline) { throw } }
    Start-Sleep -Milliseconds 500
    $probe = Invoke-VrProbe -Wait 'testrig'
}
Assert-True ((Find-ProbeDevice $probe 'testrig-hip').class -eq 'tracker') 'testrig-hip is a tracker'
Write-Host "  raw_to_standing: [$($probe.raw_to_standing -join ', ')]"

# Every preset can be applied and is reported exactly.
foreach ($p in @('lying_back', 'lying_side', 'seated', 'standing_tpose')) {
    Send-TestRig @("preset $p") | Out-Null
    Wait-ProbeMatchesPreset $p 5 | Out-Null
}

# Single pose + error handling.
Send-TestRig @('set_pose testrig-hip 0.25 0.9 -0.3 0.9238795325 0 0.3826834324 0') | Out-Null
$deadline = (Get-Date).AddSeconds(5)
while ($true) {
    $d = Find-ProbeDevice (Invoke-VrProbe) 'testrig-hip'
    try {
        Assert-Pose $d.raw @{ position = @(0.25, 0.9, -0.3); rotation = @(0.9238795325, 0, 0.3826834324, 0) } 'set_pose hip'
        break
    } catch { if ((Get-Date) -gt $deadline) { throw } ; Start-Sleep -Milliseconds 200 }
}
$r = Send-TestRig @('set_pose testrig-nope 0 0 0 1 0 0 0', 'bogus') -AllowError
Assert-True ($r[0].StartsWith('error') -and $r[1].StartsWith('error')) 'pipe reports errors'
Send-TestRig @('preset standing_tpose') | Out-Null

# vrchatrecal was loaded by this vrserver.
$log = Get-DriverLogLines $start.AddSeconds(-2)
$loaded = @($log | Where-Object { $_ -match 'vrchatrecal \S+ loaded' })
Assert-True ($loaded.Count -ge 1) "driver.log has a 'vrchatrecal ... loaded' line since $start"
$vrserver = Get-Process vrserver -ErrorAction SilentlyContinue | Select-Object -First 1
Assert-True ($null -ne $vrserver -and $loaded[-1] -match "pid $($vrserver.Id)\)") 'the loaded line comes from the running vrserver'
