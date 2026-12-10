# Pass-through overhead of the pose hook (step 9.4): the driver logs every 10 s how long its detour
# takes per TrackedDevicePoseUpdated call before calling the original (TSC, calibrated against QPC).
# Waits for a window that was idle the whole time, checks the mean is well under 1 us and prints it.
# Run with -Config Release for the shipping numbers.

Restart-TestModeIfNotDefault
Send-TestRig @('submit_mode always', 'preset standing_tpose') | Out-Null
$t = Get-Date
$deadline = $t.AddSeconds(30)
$line = $null
while (-not $line) {
    $line = @(Get-DriverLogLines $t | Where-Object { $_ -match 'pose hook overhead \([\d.]+ s, idle\)' }) | Select-Object -First 1
    if (-not $line) {
        if ((Get-Date) -gt $deadline) { throw 'no idle overhead line in driver.log within 30 s' }
        Start-Sleep -Milliseconds 500
    }
}
Write-Host "    $($global:VrcrConfig): $($line.Substring($line.IndexOf('pose hook overhead')))"
Assert-True ($line -match ': (\d+) calls \((\d+)/s\), mean (\d+) ns, max ([\d.]+) us') "overhead line format: $line"
$calls = [long]$Matches[1]; $mean = [double]$Matches[3]
Assert-True ($calls -gt 1000) "enough calls measured ($calls)"
Assert-True ($mean -lt 1000) "mean overhead well under 1 us (got $mean ns)"
