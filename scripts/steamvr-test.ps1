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
      * Starts SteamVR (vrstartup.exe) and waits until vrprobe sees testrig-hmd.
        On failure it stops again and exits 1.
    stop
      * Closes only the SteamVR processes started after the recorded start time
        (graceful first, then terminate), unregisters the test drivers, and
        restores the backups byte-identically (always, also after failures).
        Verifies the result and exits 1 if anything is not as before.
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
    [switch]$KeepOtherDrivers,
    [int]$TimeoutSeconds = 90
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $TestrigPath) { $TestrigPath = Join-Path $RepoRoot 'build\testrig\testrig' }
if (-not $DriverPath) { $DriverPath = Join-Path $RepoRoot 'build\package\vrchatrecal' }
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

    return [pscustomobject]@{
        Runtime   = $runtime
        Config    = $config
        Settings  = Join-Path $config 'steamvr.vrsettings'
        Chaperone = Join-Path $config 'chaperone_info.vrchap'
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
function Stop-OurSteamVr($State) {
    for ($round = 0; $round -lt 4; $round++) {
        $quitAtUtc = [DateTime]::UtcNow
        if (-not (Stop-OurSteamVrOnce $State)) { return }
        $relaunched = @()
        $deadline = (Get-Date).AddSeconds(10)
        while ((Get-Date) -lt $deadline) {
            $relaunched = @((Get-SteamVrProcesses) | Where-Object { $_.StartUtc -and $_.StartUtc -ge $quitAtUtc.AddSeconds(-1) })
            if ($relaunched.Count -gt 0) { break }
            Start-Sleep -Milliseconds 500
        }
        if ($relaunched.Count -eq 0) { return }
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
    $state = Load-State
    if (-not $state) {
        Write-Info 'no test-mode state found; nothing to stop'
        return 0
    }
    $problems = @()
    try { Stop-OurSteamVr $state } catch { $problems += "$_" }
    try { $problems += Invoke-Restore $state } catch { $problems += "restore error: $_" }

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
    Write-Info 'stopped; settings and registrations restored'
    return 0
}

# --- start -----------------------------------------------------------------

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

    foreach ($d in @($TestrigPath) + $(if ($NoVrchatrecal) { @() } else { @($DriverPath) })) {
        if (-not (Test-Path (Join-Path $d 'driver.vrdrivermanifest'))) {
            throw "driver folder not built: $d (run scripts/build.ps1 -Package)"
        }
    }
    if (-not (Test-Path $VrProbe)) { throw "vrprobe not built: $VrProbe" }
    foreach ($name in @('testrig', 'vrchatrecal')) {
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
        if ($existed) { Copy-Item -LiteralPath $f -Destination $bak -Force }
        $backups += [pscustomobject]@{ target = $f; backup = $bak; existed = $existed; hash = (Get-FileHashOrNull $f) }
    }
    $pathsBak = Join-Path $StateDir 'openvrpaths.vrpath.bak'
    Copy-Item -LiteralPath $OpenVrPaths -Destination $pathsBak -Force

    $toRegister = @((Resolve-Path $TestrigPath).Path)
    if (-not $NoVrchatrecal) { $toRegister += (Resolve-Path $DriverPath).Path }
    $toUnregister = @()
    foreach ($r in (Get-RegisteredDrivers)) {
        $isOurs = $false
        foreach ($t in $toRegister) { if (Test-SamePath $r $t) { $isOurs = $true } }
        if ($isOurs) { continue }
        $n = Get-ManifestName $r
        if ($n -eq 'testrig' -or $n -eq 'vrchatrecal') { $toUnregister += $r }
    }
    # Folders that are already registered (e.g. from a crashed run without state) are
    # still unregistered at stop: they are ours.
    $state = [pscustomobject]@{
        startedUtcTicks = [DateTime]::UtcNow.Ticks
        backups         = $backups
        openvrpaths     = [pscustomobject]@{ backup = $pathsBak; hash = (Get-FileHashOrNull $OpenVrPaths) }
        registered      = $toRegister
        unregistered    = $toUnregister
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
            Merge-JsonInto $dv $DriverSettings
        }
        $trackers = Get-Section $settings 'trackers'
        foreach ($k in $TrackerRoles.Keys) { Set-Prop $trackers "/devices/testrig/$k" $TrackerRoles[$k] }

        if (-not $KeepOtherDrivers) {
            $folders = @(Get-ChildItem (Join-Path $loc.Runtime 'drivers') -Directory | ForEach-Object { $_.FullName })
            $folders += (Get-RegisteredDrivers)
            $disabled = @()
            foreach ($f in $folders) {
                $n = Get-ManifestName $f
                if (-not $n -or $n -eq 'testrig' -or $n -eq 'vrchatrecal') { continue }
                Set-Prop (Get-Section $settings "driver_$n") 'enable' $false
                $disabled += $n
            }
            Write-Info ("disabled drivers for the run: " + ($disabled -join ', '))
        }
        Write-JsonFile $loc.Settings $settings
        Write-Info "test settings written to $($loc.Settings)"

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
