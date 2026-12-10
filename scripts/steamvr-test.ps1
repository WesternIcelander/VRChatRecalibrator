<#
.SYNOPSIS
    Starts / stops SteamVR in test mode (testrig HMD + vrchatrecal driver).

.DESCRIPTION
    start
      * Refuses (exit 2) if any SteamVR process is running that this script did
        not start: the user may be in VR. A test-mode SteamVR left over from an
        interrupted run is stopped and cleaned up first.
      * If an earlier run was interrupted (state file present), restores its
        backups and registrations first.
      * Backs up steamvr.vrsettings and chaperone_info.vrchap (byte copies) into
        %LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\, writes the state file,
        then sets steamvr.forcedDriver = "testrig", activateMultipleDrivers = true,
        disables every other driver (no real headset gets activated; use
        -KeepOtherDrivers to keep them), adds driver_testrig / driver_vrchatrecal
        sections and tracker roles for the testrig trackers.
      * driver_vrchatrecal.data_dir = %LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\data
        (emptied at every start): the driver under test keeps config.json,
        snapshot.json and driver.log there, so tests never touch the user's files.
      * Registers the testrig and vrchatrecal driver folders with vrpathreg
        (other registered folders with the same driver name are unregistered
        for the run and re-registered at stop).
      * Adds a chaperone universe for the testrig HMD to chaperone_info.vrchap, so
        SteamVR doesn't launch room setup (which blocks the dashboard).
      * Backs up the whole <config>\vrappconfig\ folder and sets "autolaunch": false
        in every *.vrappconfig, so SteamVR doesn't auto-launch the user's overlay
        apps (Desktop+, OVR Toolkit, AdvancedSettings, ...) in test mode.
      * Starts SteamVR (vrstartup.exe), waits until vrprobe sees testrig-hmd, then
        until the session has settled (compositor up, no new SteamVR process for
        5 s, controller roles assigned, vrchatrecal pipe up). Fails if SteamVR
        auto-launched an app anyway. On failure it stops again and exits 1.
    stop
      * Closes only the SteamVR processes started after the recorded start time
        (graceful first, then terminate), waits for apps SteamVR launched to exit
        and adopts a SteamVR relaunched meanwhile, unregisters the test drivers, and
        restores the backups byte-identically (always, also after failures):
        steamvr.vrsettings, chaperone_info.vrchap, openvrpaths.vrpath, vrappconfig\*
        (files created during the run are deleted), and removes the config folders
        vrserver created for the test drivers. Verifies the result and exits 1 if
        anything is not as before.
    status
      * Prints the state file and running SteamVR processes.

.PARAMETER Config
    Build configuration whose vrprobe is used (default Debug).

.PARAMETER TestrigSettings
    JSON object merged into the driver_testrig settings section,
    e.g. '{"device_creation_delay_ms": 5000}'.

.PARAMETER DriverSettings
    JSON object merged into the driver_vrchatrecal settings section.

.PARAMETER NoVrchatrecal
    Do not register the vrchatrecal driver (testrig only).

.PARAMETER TestHook
    Also register the test-only `testhook` driver (build/testrig/testhook), a stand-in for
    OpenVR Space Calibrator that hooks TrackedDevicePoseUpdated the same way (hook-order tests).

.PARAMETER TestHookSettings
    JSON object merged into the driver_testhook settings section (with -TestHook),
    e.g. '{"loadPriority": 20000}'.

.PARAMETER ExtraSettings
    JSON object whose sections are merged into steamvr.vrsettings for the run,
    e.g. '{"power": {"turnOffScreensTimeout": 0.1}}'.

.PARAMETER KeepOtherDrivers
    Leave the other installed drivers enabled.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/steamvr-test.ps1 start
    powershell -ExecutionPolicy Bypass -File scripts/steamvr-test.ps1 stop
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateSet('start', 'stop', 'status')]
    [string]$Action,
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug',
    [string]$TestrigPath = '',
    [string]$DriverPath = '',
    [string]$TestrigSettings = '',
    [string]$DriverSettings = '',
    [switch]$NoVrchatrecal,
    [switch]$TestHook,
    [string]$TestHookSettings = '',
    [string]$TestHookPath = '',
    [string]$ExtraSettings = '',
    [switch]$KeepOtherDrivers,
    [int]$TimeoutSeconds = 90
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $TestrigPath) { $TestrigPath = Join-Path $RepoRoot 'build\testrig\testrig' }
if (-not $DriverPath) { $DriverPath = Join-Path $RepoRoot 'build\package\vrchatrecal' }
if (-not $TestHookPath) { $TestHookPath = Join-Path $RepoRoot 'build\testrig\testhook' }
# Driver names this script registers (folders with these manifest names are ours).
$TestDriverNames = @('testrig', 'vrchatrecal', 'testhook')
$VrProbe = Join-Path $RepoRoot "build\bin\$Config\vrprobe.exe"

$StateDir = Join-Path $env:LOCALAPPDATA 'VRChatRecalibrator\steamvr-test'
$StateFile = Join-Path $StateDir 'state.json'
# driver_vrchatrecal.data_dir for test runs: config.json, snapshot.json and driver.log of the
# driver under test live here (cleared at every start), never in %APPDATA%\VRChatRecalibrator.
$TestDataDir = Join-Path $StateDir 'data'
$OpenVrPaths = Join-Path $env:LOCALAPPDATA 'openvr\openvrpaths.vrpath'

# Every SteamVR executable; any of these running means SteamVR is in use.
$SteamVrProcessNames = @('vrserver', 'vrmonitor', 'vrcompositor', 'vrdashboard', 'vrwebhelper',
    'vrstartup', 'vrserverhelper', 'vrprismhost', 'vrservice', 'vrurlhandler', 'overlay_viewer',
    'restarthelper', 'vrcmd', 'steamvr_room_setup')
# (steamvr_room_setup: SteamVR launches room setup in test mode because the testrig tracking
# universe has no chaperone; it does not always exit with SteamVR.)

$TrackerRoles = [ordered]@{
    'testrig-hip'         = 'TrackerRole_Waist'
    'testrig-chest'       = 'TrackerRole_Chest'
    'testrig-left_foot'   = 'TrackerRole_LeftFoot'
    'testrig-right_foot'  = 'TrackerRole_RightFoot'
    'testrig-left_knee'   = 'TrackerRole_LeftKnee'
    'testrig-right_knee'  = 'TrackerRole_RightKnee'
    'testrig-left_elbow'  = 'TrackerRole_LeftElbow'
    'testrig-right_elbow' = 'TrackerRole_RightElbow'
}

function Write-Info([string]$Message) { Write-Host "[steamvr-test] $Message" }
function Write-Warn([string]$Message) { Write-Host "[steamvr-test] WARNING: $Message" -ForegroundColor Yellow }

$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Read-JsonFile([string]$Path) {
    return [IO.File]::ReadAllText($Path) | ConvertFrom-Json
}

function Write-JsonFile([string]$Path, $Object) {
    [IO.File]::WriteAllText($Path, ($Object | ConvertTo-Json -Depth 32), $Utf8NoBom)
}

function Get-FileHashOrNull([string]$Path) {
    if (Test-Path -LiteralPath $Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }
    return $null
}

function Get-OpenVrPathsInfo {
    if (-not (Test-Path $OpenVrPaths)) { throw "openvrpaths not found: $OpenVrPaths" }
    return Read-JsonFile $OpenVrPaths
}

function Get-SteamVrLocations {
    $paths = Get-OpenVrPathsInfo
    $runtime = $null
    if ($paths.PSObject.Properties['runtime'] -and $paths.runtime) { $runtime = @($paths.runtime)[0] }
    $config = $null
    if ($paths.PSObject.Properties['config'] -and $paths.config) { $config = @($paths.config)[0] }

    $steam = (Get-ItemProperty -Path 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($steam) { $steam = $steam -replace '/', '\' }
    if (-not $runtime -and $steam) { $runtime = Join-Path $steam 'steamapps\common\SteamVR' }
    if (-not $config -and $steam) { $config = Join-Path $steam 'config' }
    if (-not $runtime -or -not (Test-Path $runtime)) { throw "SteamVR runtime folder not found ($runtime)" }
    if (-not $config -or -not (Test-Path $config)) { throw "Steam config folder not found ($config)" }
    $logDir = $null
    if ($paths.PSObject.Properties['log'] -and $paths.log) { $logDir = @($paths.log)[0] }
    if (-not $logDir -and $steam) { $logDir = Join-Path $steam 'logs' }

    return [pscustomobject]@{
        Runtime   = $runtime
        Config    = $config
        Settings  = Join-Path $config 'steamvr.vrsettings'
        Chaperone = Join-Path $config 'chaperone_info.vrchap'
        AppConfig = Join-Path $config 'vrappconfig'
        ServerLog = $(if ($logDir) { Join-Path $logDir 'vrserver.txt' } else { $null })
        VrPathReg = Join-Path $runtime 'bin\win64\vrpathreg.exe'
        VrStartup = Join-Path $runtime 'bin\win64\vrstartup.exe'
    }
}

function Get-SteamVrProcesses {
    $list = @()
    foreach ($p in @(Get-Process -Name $SteamVrProcessNames -ErrorAction SilentlyContinue)) {
        $start = $null
        try { $start = $p.StartTime.ToUniversalTime() } catch { }
        $list += [pscustomobject]@{ Name = $p.ProcessName; Id = $p.Id; StartUtc = $start; Process = $p }
    }
    return , $list
}

function Test-Recorded($Proc, $State) {
    foreach ($r in @($State.processes)) {
        if ($r -and [int]$r.id -eq $Proc.Id -and $Proc.StartUtc -and [long]$r.startUtcTicks -eq $Proc.StartUtc.Ticks) { return $true }
    }
    return $false
}

# The SteamVR processes of the session this script started:
#  * while the recorded vrserver (pid + start time) is alive: every SteamVR process started
#    after the launch (helpers come and go during a session; only one session can run);
#  * otherwise only the recorded processes themselves;
#  * if start was interrupted before processes were recorded: processes started within
#    the start window, so a SteamVR the user starts later is never touched.
function Get-OurProcesses($State) {
    $since = [DateTime]::new([long]$State.startedUtcTicks, [DateTimeKind]::Utc).AddSeconds(-1)
    $all = @((Get-SteamVrProcesses) | Where-Object { $_.StartUtc -and $_.StartUtc -ge $since })
    $recorded = $State.PSObject.Properties['processes'] -and @($State.processes).Count -gt 0
    if ($recorded) {
        $serverAlive = @($all | Where-Object { $_.Name -eq 'vrserver' -and (Test-Recorded $_ $State) }).Count -gt 0
        if ($serverAlive) { return , $all }
        return , @($all | Where-Object { Test-Recorded $_ $State })
    }
    $until = $since.AddSeconds($TimeoutSeconds + 60)
    return , @($all | Where-Object { $_.StartUtc -le $until })
}

function Save-OurProcesses($State) {
    $list = @()
    foreach ($p in (Get-OurProcesses $State)) {
        $list += [pscustomobject]@{ name = $p.Name; id = $p.Id; startUtcTicks = $p.StartUtc.Ticks }
    }
    Set-Prop $State 'processes' $list
    Save-State $State
}

function Get-ManifestName([string]$DriverFolder) {
    $manifest = Join-Path $DriverFolder 'driver.vrdrivermanifest'
    if (-not (Test-Path -LiteralPath $manifest)) { return $null }
    try { return (Read-JsonFile $manifest).name } catch { return $null }
}

function Get-RegisteredDrivers {
    $paths = Get-OpenVrPathsInfo
    if ($paths.PSObject.Properties['external_drivers'] -and $paths.external_drivers) {
        return , @($paths.external_drivers)
    }
    return , @()
}

function Test-SamePath([string]$A, [string]$B) {
    $na = [IO.Path]::GetFullPath($A).TrimEnd('\')
    $nb = [IO.Path]::GetFullPath($B).TrimEnd('\')
    return [string]::Equals($na, $nb, [StringComparison]::OrdinalIgnoreCase)
}

function Invoke-VrPathReg($Loc, [string]$Verb, [string]$Path) {
    $out = & $Loc.VrPathReg $Verb $Path 2>&1
    if ($LASTEXITCODE -ne 0) { Write-Warn "vrpathreg $Verb $Path -> exit $LASTEXITCODE $out" }
    else { Write-Info "vrpathreg $Verb $Path" }
}

function Set-Prop($Object, [string]$Name, $Value) {
    if ($Object.PSObject.Properties[$Name]) { $Object.$Name = $Value }
    else { $Object | Add-Member -NotePropertyName $Name -NotePropertyValue $Value }
}

function Get-Section($Root, [string]$Name) {
    if (-not $Root.PSObject.Properties[$Name] -or $null -eq $Root.$Name) {
        Set-Prop $Root $Name ([pscustomobject]@{})
    }
    return $Root.$Name
}

function Merge-JsonInto($Section, [string]$Json) {
    if (-not $Json) { return }
    $o = $Json | ConvertFrom-Json
    foreach ($p in $o.PSObject.Properties) { Set-Prop $Section $p.Name $p.Value }
}

function Save-State($State) {
    New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
    Write-JsonFile $StateFile $State
}

function Load-State {
    if (-not (Test-Path $StateFile)) { return $null }
    return Read-JsonFile $StateFile
}

# --- stop ------------------------------------------------------------------

# Closes this run's SteamVR, then watches for a relaunch before the settings are restored:
# SteamVR auto-launches the user's overlay apps (OVR Toolkit, Desktop+, AdvancedSettings, ...)
# even in test mode, and one that is still starting while SteamVR quits calls VR_Init, which
# starts a new SteamVR. That SteamVR still reads the test settings (testrig + vrchatrecal
# loaded, other drivers disabled) and writes them back to steamvr.vrsettings when it exits,
# so it is part of this run: it is recorded in the state file and closed the same way.
#
# start now disables autolaunch, so this should not happen any more; the guard stays as a safety
# net: before the quit it records the apps SteamVR launched (non-SteamVR child processes), waits
# up to 30 s after the quit for them to exit (they get VREvent_Quit; they are never killed, they
# may be the user's), and watches for a relaunch until 10 s after the last of them is gone.
# Leftover processes of this repository's build (overlay, vrprobe, ipc_cli) are terminated.
# Sets $script:FirstQuitUtc for the check after the restore.
$script:FirstQuitUtc = $null
function Stop-OurSteamVr($State) {
    for ($round = 0; $round -lt 4; $round++) {
        $quitAtUtc = [DateTime]::UtcNow
        if (-not $script:FirstQuitUtc) { $script:FirstQuitUtc = $quitAtUtc }
        $apps = Get-LaunchedApps $State
        if ($apps.Count -gt 0) {
            Write-Info ("apps launched by this SteamVR: " + (($apps | ForEach-Object { "$($_.name)($($_.id))" }) -join ', '))
        }
        if (-not (Stop-OurSteamVrOnce $State)) { return }
        foreach ($c in (Get-RepoBuildProcesses)) {
            Write-Info "terminating leftover test process $($c.Name) ($($c.ProcessId))"
            try { Stop-Process -Id $c.ProcessId -Force -ErrorAction Stop } catch { }
        }
        $relaunched = @()
        $appsGoneAt = $null
        $hardDeadline = (Get-Date).AddSeconds(40)
        while ((Get-Date) -lt $hardDeadline) {
            $relaunched = @((Get-SteamVrProcesses) | Where-Object { $_.StartUtc -and $_.StartUtc -ge $quitAtUtc.AddSeconds(-1) })
            if ($relaunched.Count -gt 0) { break }
            $alive = @($apps | Where-Object { Test-ProcessAlive $_ })
            if ($alive.Count -eq 0) {
                if (-not $appsGoneAt) { $appsGoneAt = Get-Date }
                if (((Get-Date) - $appsGoneAt).TotalSeconds -ge 10) { break }
            } else {
                $appsGoneAt = $null
            }
            Start-Sleep -Milliseconds 500
        }
        if ($relaunched.Count -eq 0) {
            $alive = @($apps | Where-Object { Test-ProcessAlive $_ })
            if ($alive.Count -gt 0) {
                Write-Warn ("apps SteamVR launched are still running 40 s after it quit (not closing them): " +
                    (($alive | ForEach-Object { "$($_.name)($($_.id))" }) -join ', '))
            }
            return
        }
        # Give the new vrserver a moment to appear, then adopt everything started since the quit.
        Start-Sleep -Seconds 3
        $relaunched = @((Get-SteamVrProcesses) | Where-Object { $_.StartUtc -and $_.StartUtc -ge $quitAtUtc.AddSeconds(-1) })
        Write-Warn ("SteamVR was relaunched while quitting (by an app it had auto-launched); closing it too: " +
            (($relaunched | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', '))
        $list = @($State.processes)
        foreach ($p in $relaunched) { $list += [pscustomobject]@{ name = $p.Name; id = $p.Id; startUtcTicks = $p.StartUtc.Ticks } }
        Set-Prop $State 'processes' $list
        Save-State $State
    }
    throw 'SteamVR keeps being relaunched after quitting'
}

# Returns $true if processes of this run were running (and are closed now).
function Stop-OurSteamVrOnce($State) {
    $ours = Get-OurProcesses $State
    if ($ours.Count -eq 0) { Write-Info 'no SteamVR process from this run is running'; return $false }
    Write-Info ("closing SteamVR processes started by this run: " + (($ours | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', '))

    # Graceful: the testrig driver asks vrserver to quit (VREvent_DriverRequestedQuit), so every
    # driver's Cleanup runs and apps (also overlays SteamVR auto-launched) get VREvent_Quit.
    # Closing the vrmonitor window only works while SteamVR is still starting up.
    $serverUp = { @((Get-OurProcesses $State) | Where-Object { $_.Name -eq 'vrserver' }).Count -gt 0 }
    if (& $serverUp) {
        if (Send-TestRigQuit) { Write-Info 'asked SteamVR to quit (testrig quit)' }
        else {
            foreach ($p in $ours | Where-Object { $_.Name -eq 'vrmonitor' }) {
                try { [void]$p.Process.CloseMainWindow() } catch { }
            }
        }
    }
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        if (-not (& $serverUp)) { break }
        Start-Sleep -Milliseconds 500
    }
    # vrmonitor, vrcompositor etc. exit shortly after vrserver.
    $deadline = (Get-Date).AddSeconds(10)
    while ((Get-Date) -lt $deadline -and (Get-OurProcesses $State).Count -gt 0) { Start-Sleep -Milliseconds 300 }
    # Whatever is left (or everything, if the graceful close did nothing): terminate.
    $left = Get-OurProcesses $State
    if ($left.Count -gt 0) {
        Write-Info ("terminating: " + (($left | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', '))
        # vrserver first, so it can't restart helpers.
        foreach ($p in ($left | Sort-Object { if ($_.Name -eq 'vrserver') { 0 } else { 1 } })) {
            try { Stop-Process -Id $p.Id -Force -ErrorAction Stop } catch { }
        }
    }
    $deadline = (Get-Date).AddSeconds(15)
    while ((Get-Date) -lt $deadline -and (Get-OurProcesses $State).Count -gt 0) { Start-Sleep -Milliseconds 300 }
    $left = Get-OurProcesses $State
    if ($left.Count -gt 0) {
        throw ("SteamVR processes still running: " + (($left | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', '))
    }
    # Files are released a moment after the processes exit.
    Start-Sleep -Milliseconds 500
    return $true
}

# Sends 'quit' to the testrig pipe. Returns $true if testrig acknowledged it.
function Send-TestRigQuit {
    try {
        $pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'VRChatRecalibratorTestRig',
            [System.IO.Pipes.PipeDirection]::InOut)
        try {
            $pipe.Connect(2000)
            $enc = New-Object System.Text.UTF8Encoding($false)
            $w = New-Object System.IO.StreamWriter($pipe, $enc)
            $w.NewLine = "`n"; $w.AutoFlush = $true
            $r = New-Object System.IO.StreamReader($pipe, $enc)
            $w.WriteLine('quit')
            return ("$($r.ReadLine())" -eq 'ok')
        } finally { $pipe.Dispose() }
    } catch {
        Write-Warn "testrig quit failed: $_"
        return $false
    }
}

# --- vrappconfig (per-app autolaunch) ------------------------------------------------
# SteamVR auto-launches every app whose <config>\vrappconfig\<appkey>.vrappconfig has
# "autolaunch": true (the compositor asks vrserver to start them once it is up; there is no global
# setting). start backs up the whole folder byte for byte and sets those flags to false; stop puts
# every file back byte-identically and deletes files created during the run. vrserver also writes
# last_launch_time into these files (e.g. for room setup), which the restore undoes too.

# Copies every file of the vrappconfig folder into $BackupDir; returns the state entry.
function Backup-AppConfig([string]$Dir, [string]$BackupDir) {
    if (Test-Path -LiteralPath $BackupDir) { Remove-Item -Recurse -Force -LiteralPath $BackupDir }
    New-Item -ItemType Directory -Force -Path $BackupDir | Out-Null
    $existed = Test-Path -LiteralPath $Dir
    $files = @()
    if ($existed) {
        foreach ($f in @(Get-ChildItem -LiteralPath $Dir -File -Force)) {
            $bak = Join-Path $BackupDir $f.Name
            Copy-Item -LiteralPath $f.FullName -Destination $bak -Force
            $hash = Get-FileHashOrNull $f.FullName
            if ((Get-FileHashOrNull $bak) -ne $hash) { throw "backup of $($f.FullName) is not identical" }
            $files += [pscustomobject]@{ name = $f.Name; hash = $hash }
        }
    }
    return [pscustomobject]@{ dir = $Dir; backup = $BackupDir; existed = $existed; files = $files }
}

# Sets "autolaunch": true -> false in every *.vrappconfig; returns the changed app keys.
function Disable-AppAutolaunch([string]$Dir) {
    $changed = @()
    if (-not (Test-Path -LiteralPath $Dir)) { return , $changed }
    foreach ($f in @(Get-ChildItem -LiteralPath $Dir -Filter '*.vrappconfig' -File -Force)) {
        $text = [IO.File]::ReadAllText($f.FullName)
        $new = [regex]::Replace($text, '("autolaunch"\s*:\s*)true', '${1}false')
        if ($new -ne $text) {
            [IO.File]::WriteAllText($f.FullName, $new, $Utf8NoBom)
            $changed += $f.BaseName
        }
    }
    return , $changed
}

# Restores the vrappconfig folder from the state entry. Returns a list of problems.
function Restore-AppConfig($Entry) {
    $problems = @()
    $want = @{}
    foreach ($f in @($Entry.files)) { if ($f) { $want[[string]$f.name] = [string]$f.hash } }
    if (Test-Path -LiteralPath $Entry.dir) {
        foreach ($f in @(Get-ChildItem -LiteralPath $Entry.dir -File -Force)) {
            if (-not $want.ContainsKey($f.Name)) {
                Remove-Item -LiteralPath $f.FullName -Force
                Write-Info "removed $($f.FullName) (created during the run)"
            }
        }
    } elseif ($want.Count -gt 0) {
        New-Item -ItemType Directory -Force -Path $Entry.dir | Out-Null
    }
    $restored = 0
    foreach ($name in $want.Keys) {
        $target = Join-Path $Entry.dir $name
        if ((Get-FileHashOrNull $target) -ne $want[$name]) {
            Copy-Item -LiteralPath (Join-Path $Entry.backup $name) -Destination $target -Force
            $restored++
        }
        if ((Get-FileHashOrNull $target) -ne $want[$name]) { $problems += "restore failed: $target" }
    }
    if (-not $Entry.existed -and (Test-Path -LiteralPath $Entry.dir) -and
        @(Get-ChildItem -LiteralPath $Entry.dir -Force).Count -eq 0) {
        Remove-Item -LiteralPath $Entry.dir -Force
    }
    if ($problems.Count -eq 0) { Write-Info "restored $($Entry.dir) ($($want.Count) files verified, $restored rewritten)" }
    return , $problems
}

# vrserver creates <config>\<driver name>\ for every loaded driver. The ones of the test drivers are
# removed at stop unless they existed before the run.
function Get-DriverConfigDirs($Loc) {
    $list = @()
    foreach ($n in $TestDriverNames) {
        $p = Join-Path $Loc.Config $n
        $list += [pscustomobject]@{ path = $p; existed = (Test-Path -LiteralPath $p) }
    }
    return , $list
}

# "auto launch dashboard" lines vrserver.txt has logged since $SinceUtc, e.g.
# "Thu Dec 10 2026 04:10:13.199 [Info] - Started auto launch dashboard steam.overlay.1009850."
function Get-AutolaunchLogLines($Loc, [DateTime]$SinceUtc) {
    $hits = @()
    if (-not $Loc.ServerLog -or -not (Test-Path -LiteralPath $Loc.ServerLog)) { return , $hits }
    $since = $SinceUtc.ToLocalTime().AddSeconds(-1)
    $fs = New-Object System.IO.FileStream($Loc.ServerLog, [IO.FileMode]::Open, [IO.FileAccess]::Read,
        [IO.FileShare]'ReadWrite, Delete')
    try {
        $sr = New-Object System.IO.StreamReader($fs)
        while ($null -ne ($l = $sr.ReadLine())) {
            if ($l -notmatch 'auto launch') { continue }
            $t = [DateTime]::MinValue
            if ($l.Length -ge 28 -and [DateTime]::TryParseExact($l.Substring(0, 28), 'ddd MMM dd yyyy HH:mm:ss.fff',
                    [Globalization.CultureInfo]::InvariantCulture, 'None', [ref]$t) -and $t -ge $since) {
                $hits += $l
            }
        }
    } finally { $fs.Dispose() }
    return , $hits
}

# Non-SteamVR processes started by this run's SteamVR processes (apps SteamVR launched: room
# setup is a SteamVR process; anything else would be an auto-launched user app).
function Get-LaunchedApps($State) {
    $ours = Get-OurProcesses $State
    $list = @()
    if ($ours.Count -eq 0) { return , $list }
    $parents = @{}
    foreach ($p in $ours) { $parents[[int]$p.Id] = $p.StartUtc }
    foreach ($c in @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)) {
        $ppid = [int]$c.ParentProcessId
        if (-not $parents.ContainsKey($ppid)) { continue }
        $name = [IO.Path]::GetFileNameWithoutExtension([string]$c.Name)
        if ($SteamVrProcessNames -contains $name) { continue }
        $created = $null
        try { $created = $c.CreationDate.ToUniversalTime() } catch { }
        # PID reuse: a child must be younger than its parent.
        if (-not $created -or $created -lt $parents[$ppid]) { continue }
        $list += [pscustomobject]@{ name = $name; id = [int]$c.ProcessId; startUtcTicks = $created.Ticks; path = [string]$c.ExecutablePath }
    }
    return , $list
}

function Test-ProcessAlive($Entry) {
    $p = Get-Process -Id ([int]$Entry.id) -ErrorAction SilentlyContinue
    if (-not $p) { return $false }
    try { return [Math]::Abs($p.StartTime.ToUniversalTime().Ticks - [long]$Entry.startUtcTicks) -lt [TimeSpan]::TicksPerSecond }
    catch { return $true }
}

# Processes of this repository's build (overlay, vrprobe, ipc_cli) that tests may have left running.
function Get-RepoBuildProcesses {
    $buildDir = [IO.Path]::GetFullPath((Join-Path $RepoRoot 'build')).TrimEnd('\') + '\'
    $list = @()
    foreach ($c in @(Get-CimInstance Win32_Process -Filter "Name='vrchatrecal_overlay.exe' OR Name='vrprobe.exe' OR Name='ipc_cli.exe'" -ErrorAction SilentlyContinue)) {
        $path = [string]$c.ExecutablePath
        if ($path -and $path.StartsWith($buildDir, [StringComparison]::OrdinalIgnoreCase)) { $list += $c }
    }
    return , $list
}

# --- chaperone for the testrig universe ----------------------------------------------------
# Without chaperone data for the HMD's tracking universe SteamVR launches steamvr_room_setup as
# the scene app, and while it runs the dashboard ignores every request (IVROverlay::ShowDashboard,
# the system button): the overlay tests can't open it. start adds a universe entry for testrig
# (universe id 0x7E570001 = 2119630849, standing and seated zero at the raw origin, i.e. the same
# identity raw-to-standing transform as without chaperone data, 2 x 2 m play area) to
# chaperone_info.vrchap, which is backed up and restored byte-identically like the settings.
$TestrigUniverseId = '2119630849'
function Add-TestrigChaperone([string]$Path) {
    $h = 2.43
    $walls = @(
        @(@(-1, 0, -1), @(-1, $h, -1), @(-1, $h, 1), @(-1, 0, 1)),
        @(@(-1, 0, 1), @(-1, $h, 1), @(1, $h, 1), @(1, 0, 1)),
        @(@(1, 0, 1), @(1, $h, 1), @(1, $h, -1), @(1, 0, -1)),
        @(@(1, 0, -1), @(1, $h, -1), @(-1, $h, -1), @(-1, 0, -1)))
    $bounds = ($walls | ForEach-Object {
            '[ ' + (($_ | ForEach-Object { '[ ' + (($_ | ForEach-Object { [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0}', $_) }) -join ', ') + ' ]' }) -join ', ') + ' ]'
        }) -join ', '
    $entry = '{ "collision_bounds" : [ ' + $bounds + ' ], "play_area" : [ 2, 2 ], ' +
        '"seated" : { "translation" : [ 0, 0, 0 ], "yaw" : 0 }, ' +
        '"standing" : { "translation" : [ 0, 0, 0 ], "yaw" : 0 }, ' +
        '"time" : "' + [DateTime]::Now.ToString('ddd MMM dd HH:mm:ss yyyy', [Globalization.CultureInfo]::InvariantCulture) + '", ' +
        '"universeID" : "' + $TestrigUniverseId + '" }'
    if (Test-Path -LiteralPath $Path) {
        $text = [IO.File]::ReadAllText($Path)
        if ($text -match ('"universeID"\s*:\s*"' + $TestrigUniverseId + '"')) { return }
        if ($text -match '"universes"\s*:\s*\[\s*\]') {
            $new = [regex]::Replace($text, '"universes"\s*:\s*\[\s*\]', { param($m) '"universes" : [ ' + $entry + ' ]' }, 'None')
        } elseif ($text -match '"universes"\s*:\s*\[') {
            $rx = New-Object regex '"universes"\s*:\s*\['
            $new = $rx.Replace($text, { param($m) '"universes" : [ ' + $entry + ',' }, 1)
        } else {
            throw "unexpected format of $Path (no universes array)"
        }
    } else {
        $new = '{ "jsonid" : "chaperone_info", "universes" : [ ' + $entry + ' ], "version" : 5 }'
    }
    $check = $new | ConvertFrom-Json # throws if the result is not valid JSON
    if (@($check.universes | Where-Object { $_.universeID -eq $TestrigUniverseId }).Count -ne 1) {
        throw "could not add the testrig universe to $Path"
    }
    [IO.File]::WriteAllText($Path, $new, $Utf8NoBom)
    Write-Info "chaperone for the testrig universe added to $Path"
}

function Test-PipeExists([string]$Name) {
    try { return @([IO.Directory]::GetFiles('\\.\pipe\') | Where-Object { $_ -ieq "\\.\pipe\$Name" }).Count -gt 0 }
    catch { return $false }
}

function Restore-File([string]$Target, [string]$Backup, [bool]$Existed) {
    if ($Existed) {
        Copy-Item -LiteralPath $Backup -Destination $Target -Force
    } elseif (Test-Path -LiteralPath $Target) {
        Remove-Item -LiteralPath $Target -Force
    }
}

# Restores everything recorded in the state file. Returns a list of problems (empty = ok).
function Invoke-Restore($State) {
    $problems = @()
    $loc = Get-SteamVrLocations

    $others = @((Get-SteamVrProcesses) | Where-Object { $_.Name -eq 'vrserver' })
    if ($others.Count -gt 0) {
        $problems += 'a vrserver not started by this run is running; settings restored anyway but it may overwrite them on exit'
    }

    # Driver registrations.
    if ($State.PSObject.Properties['registered']) {
        foreach ($p in @($State.registered)) { if ($p) { Invoke-VrPathReg $loc 'removedriver' $p } }
    }
    if ($State.PSObject.Properties['unregistered']) {
        foreach ($p in @($State.unregistered)) { if ($p) { Invoke-VrPathReg $loc 'adddriver' $p } }
    }

    # Byte-identical restore of the backed-up files.
    foreach ($b in @($State.backups)) {
        Restore-File $b.target $b.backup ([bool]$b.existed)
        $now = Get-FileHashOrNull $b.target
        if ($now -ne $b.hash) { $problems += "restore failed: $($b.target)" }
        else { Write-Info "restored $($b.target)" }
    }
    if ($State.PSObject.Properties['vrappconfig'] -and $State.vrappconfig) {
        $problems += Restore-AppConfig $State.vrappconfig
    }
    if ($State.PSObject.Properties['driverConfigDirs']) {
        foreach ($d in @($State.driverConfigDirs)) {
            if (-not $d -or [bool]$d.existed -or -not (Test-Path -LiteralPath $d.path)) { continue }
            Remove-Item -Recurse -Force -LiteralPath $d.path
            if (Test-Path -LiteralPath $d.path) { $problems += "could not remove $($d.path)" }
            else { Write-Info "removed $($d.path) (created by vrserver for a test driver)" }
        }
    }

    # openvrpaths: our folders must be gone, the rest as before.
    foreach ($p in @($State.registered)) {
        if (-not $p) { continue }
        foreach ($r in (Get-RegisteredDrivers)) {
            if (Test-SamePath $r $p) { $problems += "still registered: $p" }
        }
    }
    if ($State.PSObject.Properties['openvrpaths'] -and $State.openvrpaths) {
        $now = Get-FileHashOrNull $OpenVrPaths
        if ($now -ne $State.openvrpaths.hash) {
            $before = [IO.File]::ReadAllText($State.openvrpaths.backup) | ConvertFrom-Json
            $after = Get-OpenVrPathsInfo
            $b = @(); if ($before.PSObject.Properties['external_drivers']) { $b = @($before.external_drivers) }
            $a = @(); if ($after.PSObject.Properties['external_drivers']) { $a = @($after.external_drivers) }
            if ((($b | Sort-Object) -join '|') -eq (($a | Sort-Object) -join '|')) {
                # Same registrations, only formatting differs: put the original bytes back.
                Copy-Item -LiteralPath $State.openvrpaths.backup -Destination $OpenVrPaths -Force
                Write-Info 'restored openvrpaths.vrpath formatting from backup'
            } else {
                $problems += "openvrpaths.vrpath external_drivers differ from before the run: before [$($b -join ', ')] after [$($a -join ', ')]"
            }
        }
    }
    return , $problems
}

function Invoke-Stop {
    $script:FirstQuitUtc = $null
    $state = Load-State
    if (-not $state) {
        Write-Info 'no test-mode state found; nothing to stop'
        return 0
    }
    $problems = @()
    try { Stop-OurSteamVr $state } catch { $problems += "$_" }
    try { $problems += Invoke-Restore $state } catch { $problems += "restore error: $_" }
    # A SteamVR started after the quit and still running now was not adopted by the guard: it may
    # have read the test settings. Report it; the user (or a second 'stop') has to deal with it.
    if ($script:FirstQuitUtc) {
        $late = @((Get-SteamVrProcesses) | Where-Object { $_.StartUtc -and $_.StartUtc -ge $script:FirstQuitUtc.AddSeconds(-1) })
        if ($late.Count -gt 0) {
            $problems += ("SteamVR was started again after this run quit and is still running: " +
                (($late | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', '))
        }
    }

    if ($problems.Count -gt 0) {
        foreach ($p in $problems) { Write-Warn $p }
        Write-Warn "state kept in $StateFile (run 'stop' again after fixing)"
        return 1
    }
    # Keep the last run's backups for inspection; remove the state so 'start' sees a clean slate.
    $last = Join-Path $StateDir 'last-run'
    if (Test-Path $last) { Remove-Item -Recurse -Force $last }
    New-Item -ItemType Directory -Force -Path $last | Out-Null
    Get-ChildItem $StateDir -File | Move-Item -Destination $last -Force
    $appBak = Join-Path $StateDir 'vrappconfig.bak'
    if (Test-Path -LiteralPath $appBak) { Move-Item -LiteralPath $appBak -Destination $last -Force }
    Write-Info 'stopped; settings and registrations restored'
    return 0
}

# --- start -----------------------------------------------------------------

# Waits until the test-mode session has settled, so tests don't race SteamVR's own startup:
# vrcompositor is up, no SteamVR process has started for $SettleQuietSeconds (room setup, web
# helpers, ...), controller roles are assigned, the vrchatrecal pipe exists. Throws if SteamVR
# auto-launched an app (vrserver.txt "auto launch dashboard", or a non-SteamVR child process).
$SettleQuietSeconds = 5
function Wait-SessionSettled($State, $Loc) {
    $launchUtc = [DateTime]::new([long]$State.startedUtcTicks, [DateTimeKind]::Utc)
    $runtimeDir = [IO.Path]::GetFullPath($Loc.Runtime).TrimEnd('\') + '\'
    $deadline = (Get-Date).AddSeconds(60)
    $probeOut = Join-Path $StateDir 'settle-probe.json'
    # The overlay of the driver under test (started by vrserver, step 12.1) is expected.
    $driverDir = [IO.Path]::GetFullPath($DriverPath).TrimEnd('\') + '\'
    while ($true) {
        $why = @()
        $auto = Get-AutolaunchLogLines $Loc $launchUtc
        if ($auto.Count -gt 0) { throw ("SteamVR auto-launched apps despite autolaunch=false: " + ($auto -join ' | ')) }
        foreach ($a in (Get-LaunchedApps $State)) {
            if ($a.path -and -not $a.path.StartsWith($runtimeDir, [StringComparison]::OrdinalIgnoreCase) -and
                -not $a.path.StartsWith($env:windir, [StringComparison]::OrdinalIgnoreCase) -and
                -not $a.path.StartsWith($driverDir, [StringComparison]::OrdinalIgnoreCase)) {
                throw "SteamVR started an app that is not part of SteamVR: $($a.name) ($($a.id)) $($a.path)"
            }
        }
        $ours = Get-OurProcesses $State
        if (@($ours | Where-Object { $_.Name -eq 'vrcompositor' }).Count -eq 0) { $why += 'vrcompositor not running' }
        $newest = ($ours | ForEach-Object { $_.StartUtc } | Measure-Object -Maximum).Maximum
        if ($newest -and ([DateTime]::UtcNow - $newest).TotalSeconds -lt $SettleQuietSeconds) { $why += 'SteamVR processes still starting' }
        if (-not $NoVrchatrecal -and -not (Test-PipeExists 'VRChatRecalibrator')) { $why += 'vrchatrecal pipe not up' }
        & $VrProbe --timeout 5 --out $probeOut | Out-Null
        if ($LASTEXITCODE -ne 0) { $why += "vrprobe exit $LASTEXITCODE" }
        else {
            foreach ($d in @((Read-JsonFile $probeOut).devices)) {
                if (-not $d.connected) { continue }
                if ($d.serial -eq 'testrig-left' -and $d.role -ne 'left') { $why += 'testrig-left has no left role yet' }
                if ($d.serial -eq 'testrig-right' -and $d.role -ne 'right') { $why += 'testrig-right has no right role yet' }
            }
        }
        if ($why.Count -eq 0) {
            Write-Info ("session settled {0:F1} s after launch" -f ([DateTime]::UtcNow - $launchUtc).TotalSeconds)
            return
        }
        if ((Get-Date) -gt $deadline) { throw ("SteamVR did not settle within 60 s: " + ($why -join '; ')) }
        Start-Sleep -Milliseconds 500
    }
}

function Invoke-Start {
    $loc = Get-SteamVrLocations

    # 1. Refuse if SteamVR is in use by someone else.
    $state = Load-State
    $running = Get-SteamVrProcesses
    if ($running.Count -gt 0) {
        $ours = @()
        if ($state) { $ours = Get-OurProcesses $state }
        if (-not $state -or $ours.Count -ne $running.Count) {
            Write-Host ("[steamvr-test] REFUSED: SteamVR is running and was not started by this script: " +
                (($running | ForEach-Object { "$($_.Name)($($_.Id))" }) -join ', ') +
                ". The user may be in VR.") -ForegroundColor Red
            return 2
        }
        Write-Info 'a test-mode SteamVR from an interrupted run is still running; stopping it first'
    }
    # 2. Clean up after an interrupted run.
    if ($state) {
        Write-Info 'previous run was not stopped; restoring it first'
        if ((Invoke-Stop) -ne 0) { throw 'could not clean up the previous run' }
    }

    $folders = @($TestrigPath) + $(if ($NoVrchatrecal) { @() } else { @($DriverPath) }) + $(if ($TestHook) { @($TestHookPath) } else { @() })
    foreach ($d in $folders) {
        if (-not (Test-Path (Join-Path $d 'driver.vrdrivermanifest'))) {
            throw "driver folder not built: $d (run scripts/build.ps1 -Package)"
        }
    }
    if (-not (Test-Path $VrProbe)) { throw "vrprobe not built: $VrProbe" }
    foreach ($name in $TestDriverNames) {
        if (Test-Path (Join-Path $loc.Runtime "drivers\$name")) {
            throw "a '$name' driver is installed in $($loc.Runtime)\drivers; remove it before testing"
        }
    }

    # Fresh data folder for the driver under test (config, snapshot, log).
    if (Test-Path -LiteralPath $TestDataDir) { Remove-Item -Recurse -Force -LiteralPath $TestDataDir }
    New-Item -ItemType Directory -Force -Path $TestDataDir | Out-Null

    # 3. Backups + state file before changing anything.
    New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
    $backups = @()
    foreach ($f in @($loc.Settings, $loc.Chaperone)) {
        $bak = Join-Path $StateDir ((Split-Path -Leaf $f) + '.bak')
        $existed = Test-Path -LiteralPath $f
        $hash = Get-FileHashOrNull $f
        if ($existed) {
            Copy-Item -LiteralPath $f -Destination $bak -Force
            if ((Get-FileHashOrNull $bak) -ne $hash) { throw "backup of $f is not identical" }
        }
        $backups += [pscustomobject]@{ target = $f; backup = $bak; existed = $existed; hash = $hash }
    }
    $pathsBak = Join-Path $StateDir 'openvrpaths.vrpath.bak'
    Copy-Item -LiteralPath $OpenVrPaths -Destination $pathsBak -Force
    if ((Get-FileHashOrNull $pathsBak) -ne (Get-FileHashOrNull $OpenVrPaths)) { throw "backup of $OpenVrPaths is not identical" }
    $appConfig = Backup-AppConfig $loc.AppConfig (Join-Path $StateDir 'vrappconfig.bak')

    $toRegister = @((Resolve-Path $TestrigPath).Path)
    if (-not $NoVrchatrecal) { $toRegister += (Resolve-Path $DriverPath).Path }
    if ($TestHook) { $toRegister += (Resolve-Path $TestHookPath).Path }
    $toUnregister = @()
    foreach ($r in (Get-RegisteredDrivers)) {
        $isOurs = $false
        foreach ($t in $toRegister) { if (Test-SamePath $r $t) { $isOurs = $true } }
        if ($isOurs) { continue }
        $n = Get-ManifestName $r
        if ($TestDriverNames -contains $n) { $toUnregister += $r }
    }
    # Folders that are already registered (e.g. from a crashed run without state) are
    # still unregistered at stop: they are ours.
    $state = [pscustomobject]@{
        startedUtcTicks = [DateTime]::UtcNow.Ticks
        backups         = $backups
        openvrpaths     = [pscustomobject]@{ backup = $pathsBak; hash = (Get-FileHashOrNull $OpenVrPaths) }
        registered      = $toRegister
        unregistered    = $toUnregister
        vrappconfig     = $appConfig
        driverConfigDirs = (Get-DriverConfigDirs $loc)
    }
    Save-State $state

    try {
        # 4. Settings.
        $settings = [pscustomobject]@{}
        if (Test-Path -LiteralPath $loc.Settings) { $settings = Read-JsonFile $loc.Settings }
        $sv = Get-Section $settings 'steamvr'
        Set-Prop $sv 'forcedDriver' 'testrig'
        Set-Prop $sv 'activateMultipleDrivers' $true
        Set-Prop $sv 'requireHmd' $true
        Set-Prop $sv 'enableHomeApp' $false
        Set-Prop $sv 'showMirrorView' $false
        $tr = Get-Section $settings 'driver_testrig'
        Set-Prop $tr 'enable' $true
        Merge-JsonInto $tr $TestrigSettings
        if (-not $NoVrchatrecal) {
            $dv = Get-Section $settings 'driver_vrchatrecal'
            Set-Prop $dv 'enable' $true
            Set-Prop $dv 'data_dir' $TestDataDir
            # Tests start their own overlay (build\bin, with test options); -DriverSettings
            # '{"launch_overlay": true}' lets the driver start the package's overlay as in normal use.
            Set-Prop $dv 'launch_overlay' $false
            Merge-JsonInto $dv $DriverSettings
        }
        if ($TestHook) {
            $th = Get-Section $settings 'driver_testhook'
            Set-Prop $th 'enable' $true
            Set-Prop $th 'log_path' (Join-Path $TestDataDir 'testhook.log')
            Merge-JsonInto $th $TestHookSettings
        }
        if ($ExtraSettings) {
            foreach ($sec in ($ExtraSettings | ConvertFrom-Json).PSObject.Properties) {
                $target = Get-Section $settings $sec.Name
                foreach ($p in $sec.Value.PSObject.Properties) { Set-Prop $target $p.Name $p.Value }
            }
        }
        $trackers = Get-Section $settings 'trackers'
        foreach ($k in $TrackerRoles.Keys) { Set-Prop $trackers "/devices/testrig/$k" $TrackerRoles[$k] }

        if (-not $KeepOtherDrivers) {
            $folders = @(Get-ChildItem (Join-Path $loc.Runtime 'drivers') -Directory | ForEach-Object { $_.FullName })
            $folders += (Get-RegisteredDrivers)
            $disabled = @()
            foreach ($f in $folders) {
                $n = Get-ManifestName $f
                if (-not $n -or $TestDriverNames -contains $n) { continue }
                Set-Prop (Get-Section $settings "driver_$n") 'enable' $false
                $disabled += $n
            }
            Write-Info ("disabled drivers for the run: " + ($disabled -join ', '))
        }
        Write-JsonFile $loc.Settings $settings
        Write-Info "test settings written to $($loc.Settings)"
        Add-TestrigChaperone $loc.Chaperone
        $noAuto = Disable-AppAutolaunch $loc.AppConfig
        if ($noAuto.Count -gt 0) { Write-Info ("autolaunch disabled for the run: " + ($noAuto -join ', ')) }

        # 5. Registrations.
        foreach ($p in $toUnregister) { Invoke-VrPathReg $loc 'removedriver' $p }
        foreach ($p in $toRegister) { Invoke-VrPathReg $loc 'adddriver' $p }

        # 6. Launch.
        $state.startedUtcTicks = [DateTime]::UtcNow.Ticks
        Save-State $state
        Write-Info "starting SteamVR: $($loc.VrStartup)"
        Start-Process -FilePath $loc.VrStartup -WorkingDirectory (Split-Path $loc.VrStartup) | Out-Null

        $out = Join-Path $StateDir 'start-probe.json'
        & $VrProbe --wait testrig-hmd --timeout $TimeoutSeconds --out $out
        if ($LASTEXITCODE -ne 0) {
            $msg = ''
            if (Test-Path $out) { $msg = (Read-JsonFile $out).error }
            throw "SteamVR did not come up in test mode (vrprobe exit $LASTEXITCODE): $msg"
        }
        Save-OurProcesses $state
        Wait-SessionSettled $state $loc
        Save-OurProcesses $state
        Write-Info 'SteamVR is running in test mode'
        return 0
    } catch {
        Write-Warn "start failed: $_"
        [void](Invoke-Stop)
        return 1
    }
}

function Invoke-Status {
    $state = Load-State
    if ($state) {
        $t = [DateTime]::new([long]$state.startedUtcTicks, [DateTimeKind]::Utc).ToLocalTime()
        Write-Info "test mode active since $t (state: $StateFile)"
        Write-Info ("registered: " + (@($state.registered) -join ', '))
    } else {
        Write-Info 'test mode not active'
    }
    foreach ($p in (Get-SteamVrProcesses)) { Write-Info "running: $($p.Name) $($p.Id) started $($p.StartUtc) UTC" }
    return 0
}

$rc = 1
try {
    switch ($Action) {
        'start' { $rc = Invoke-Start }
        'stop' { $rc = Invoke-Stop }
        'status' { $rc = Invoke-Status }
    }
} catch {
    Write-Warn "$_"
    $rc = 1
}
exit $rc
