# Helpers for integration tests. Dot-sourced by scripts/run-integration.ps1;
# every test script runs in the same session and can use these functions.
# A test fails by throwing (Assert-* throw with a message).

$script:RepoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if (-not $global:VrcrConfig) { $global:VrcrConfig = 'Debug' }

function Get-RepoRoot { return $script:RepoRoot }
function Get-VrProbePath { return Join-Path $script:RepoRoot "build\bin\$($global:VrcrConfig)\vrprobe.exe" }
function Get-TestStatePath { return Join-Path $env:LOCALAPPDATA 'VRChatRecalibrator\steamvr-test\state.json' }
# data_dir of the driver under test (set by scripts/steamvr-test.ps1, emptied at every start):
# config.json, snapshot.json, snapshot.prev.json and driver.log of test runs.
function Get-TestDataDir { return Join-Path $env:LOCALAPPDATA 'VRChatRecalibrator\steamvr-test\data' }
function Get-DriverLogPath { return Join-Path (Get-TestDataDir) 'driver.log' }
function Get-TestSnapshotPath { return Join-Path (Get-TestDataDir) 'snapshot.json' }
function Get-TestConfigPath { return Join-Path (Get-TestDataDir) 'config.json' }

# Start time (local) of the current test-mode SteamVR session.
function Get-TestModeStart {
    $s = [IO.File]::ReadAllText((Get-TestStatePath)) | ConvertFrom-Json
    return [DateTime]::new([long]$s.startedUtcTicks, [DateTimeKind]::Utc).ToLocalTime()
}

function Get-FileHashOrNull([string]$Path) {
    if (Test-Path -LiteralPath $Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }
    return $null
}

function Assert-True([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw "assertion failed: $Message" }
}

function Assert-Near([double]$Actual, [double]$Expected, [double]$Tolerance, [string]$Message) {
    if ([Math]::Abs($Actual - $Expected) -gt $Tolerance) {
        throw "assertion failed: $Message (actual $Actual, expected $Expected, tolerance $Tolerance)"
    }
}

# --- testrig pipe ------------------------------------------------------------

# Sends command lines to the testrig pipe; returns the response lines.
# Throws if a response starts with "error" unless -AllowError.
function Send-TestRig {
    param([Parameter(Mandatory)][string[]]$Commands, [switch]$AllowError, [int]$TimeoutMs = 5000)
    $pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'VRChatRecalibratorTestRig',
        [System.IO.Pipes.PipeDirection]::InOut)
    $pipe.Connect($TimeoutMs)
    try {
        $enc = New-Object System.Text.UTF8Encoding($false)
        $w = New-Object System.IO.StreamWriter($pipe, $enc)
        $w.NewLine = "`n"; $w.AutoFlush = $true
        $r = New-Object System.IO.StreamReader($pipe, $enc)
        $out = @()
        foreach ($c in $Commands) {
            $w.WriteLine($c)
            $line = $r.ReadLine()
            if ($null -eq $line) { throw "testrig closed the pipe after '$c'" }
            if (-not $AllowError -and $line.StartsWith('error')) { throw "testrig '$c' -> $line" }
            $out += $line
        }
        return , $out
    } finally {
        $pipe.Dispose()
    }
}

# Preset file as a hashtable serial -> @{ position = [3]; rotation = [w,x,y,z] }.
function Get-Preset([string]$Name) {
    $path = Join-Path $script:RepoRoot "testrig\presets\$Name.json"
    $j = [IO.File]::ReadAllText($path) | ConvertFrom-Json
    $h = @{}
    foreach ($p in $j.devices.PSObject.Properties) {
        $h[$p.Name] = @{ position = @($p.Value.position); rotation = @($p.Value.rotation) }
    }
    return $h
}

# --- vrprobe -------------------------------------------------------------------

# Runs vrprobe and returns the parsed JSON. -Wait: serials (or 'testrig') that must be
# connected with a valid pose. Throws unless vrprobe succeeds (or -AllowFailure).
function Invoke-VrProbe {
    param([string]$Wait = '', [double]$Timeout = 10, [switch]$AllowFailure)
    $out = [IO.Path]::GetTempFileName()
    try {
        $probeArgs = @('--timeout', "$Timeout", '--out', $out)
        if ($Wait) { $probeArgs += @('--wait', $Wait) }
        & (Get-VrProbePath) @probeArgs
        $rc = $LASTEXITCODE
        $json = [IO.File]::ReadAllText($out) | ConvertFrom-Json
        if ($rc -ne 0 -and -not $AllowFailure) { throw "vrprobe exit $rc : $($json.error)" }
        return $json
    } finally {
        Remove-Item -Force -ErrorAction SilentlyContinue $out
    }
}

function Find-ProbeDevice($Probe, [string]$Serial) {
    foreach ($d in $Probe.devices) { if ($d.serial -eq $Serial) { return $d } }
    return $null
}

# |dot| of two quaternions [w,x,y,z] (1 = same rotation).
function Get-QuatAbsDot($A, $B) {
    $dot = 0.0
    for ($i = 0; $i -lt 4; $i++) { $dot += [double]$A[$i] * [double]$B[$i] }
    return [Math]::Abs($dot)
}

# Asserts that a probe pose (raw or standing) equals an expected pose.
function Assert-Pose {
    param($Actual, $Expected, [string]$What, [double]$PosTol = 1e-4, [double]$RotTol = 1e-5)
    for ($i = 0; $i -lt 3; $i++) {
        Assert-Near $Actual.position[$i] $Expected.position[$i] $PosTol "$What position[$i]"
    }
    $n = 0.0; foreach ($c in $Expected.rotation) { $n += [double]$c * [double]$c }
    $q = @($Expected.rotation | ForEach-Object { [double]$_ / [Math]::Sqrt($n) })
    $dot = Get-QuatAbsDot $Actual.rotation $q
    if ($dot -lt 1 - $RotTol) {
        throw "assertion failed: $What rotation: actual [$($Actual.rotation -join ', ')] expected [$($q -join ', ')] (|dot| $dot)"
    }
}

# Asserts every device of a preset is present, connected, valid and at its preset raw pose.
function Assert-ProbeMatchesPreset($Probe, [string]$PresetName) {
    $preset = Get-Preset $PresetName
    foreach ($serial in $preset.Keys) {
        $d = Find-ProbeDevice $Probe $serial
        Assert-True ($null -ne $d) "$serial listed by vrprobe"
        Assert-True ([bool]$d.connected) "$serial connected"
        Assert-True ([bool]$d.pose_valid) "$serial pose valid"
        Assert-Pose $d.raw $preset[$serial] "$PresetName/$serial raw"
    }
}

# Waits until the probe matches a preset (poses arrive asynchronously).
function Wait-ProbeMatchesPreset([string]$PresetName, [double]$TimeoutSeconds = 5) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $probe = Invoke-VrProbe -Wait 'testrig'
        try { Assert-ProbeMatchesPreset $probe $PresetName; return $probe }
        catch { if ((Get-Date) -gt $deadline) { throw } }
        Start-Sleep -Milliseconds 200
    }
}

# Lines of driver.log written since $Since (local time), one pipeline item per line.
function Get-DriverLogLines([DateTime]$Since) {
    $path = Get-DriverLogPath
    if (-not (Test-Path $path)) { return }
    $lines = @()
    $fs = New-Object System.IO.FileStream($path, [IO.FileMode]::Open, [IO.FileAccess]::Read,
        [IO.FileShare]'ReadWrite, Delete')
    try {
        $sr = New-Object System.IO.StreamReader($fs)
        while ($null -ne ($l = $sr.ReadLine())) {
            if ($l.Length -ge 23) {
                $t = [DateTime]::MinValue
                if ([DateTime]::TryParseExact($l.Substring(0, 23), 'yyyy-MM-dd HH:mm:ss.fff',
                        [Globalization.CultureInfo]::InvariantCulture, 'None', [ref]$t) -and $t -ge $Since) {
                    $lines += $l
                }
            }
        }
    } finally { $fs.Dispose() }
    return $lines # unrolled, so `Get-DriverLogLines | Where-Object` filters lines
}

# --- ipc_cli -------------------------------------------------------------------

function Get-IpcCliPath { return Join-Path $script:RepoRoot "build\bin\$($global:VrcrConfig)\ipc_cli.exe" }

# Runs ipc_cli with --json and returns @{ ExitCode; Response (parsed JSON or $null); Text }.
# Note: Windows PowerShell strips double quotes from native arguments, so a JSON
# argument (set_config) must be passed with escaped quotes (\").
function Invoke-IpcCli {
    param([Parameter(Mandatory)][string[]]$Arguments, [switch]$Text)
    $cliArgs = @($Arguments)
    if (-not $Text) { $cliArgs = @('--json') + $cliArgs }
    $out = & (Get-IpcCliPath) @cliArgs 2>&1 | ForEach-Object { "$_" }
    $rc = $LASTEXITCODE
    $joined = ($out -join "`n")
    $resp = $null
    if (-not $Text -and $joined.Contains('{')) {
        try { $resp = $joined.Substring($joined.IndexOf('{')) | ConvertFrom-Json } catch { $resp = $null }
    }
    return [pscustomobject]@{ ExitCode = $rc; Response = $resp; Text = $joined }
}

# Polls `ipc_cli status` until the driver answers (its pipe exists).
function Wait-IpcStatus([double]$TimeoutSeconds = 15) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $r = Invoke-IpcCli @('--no-vr', '--timeout', '1000', 'status')
        if ($r.ExitCode -eq 0 -and $null -ne $r.Response) { return $r.Response }
        if ((Get-Date) -gt $deadline) { throw "ipc_cli status did not answer within $TimeoutSeconds s (exit $($r.ExitCode)): $($r.Text)" }
        Start-Sleep -Milliseconds 250
    }
}

# --- pose math (same conventions as common/pose_math.h) -------------------------
# Quaternions [w, x, y, z]; vectors [x, y, z]; raw_to_standing: 12 numbers row-major 3x4.

function Get-QuatMul($A, $B) {
    $aw, $ax, $ay, $az = [double]$A[0], [double]$A[1], [double]$A[2], [double]$A[3]
    $bw, $bx, $by, $bz = [double]$B[0], [double]$B[1], [double]$B[2], [double]$B[3]
    return @(($aw * $bw - $ax * $bx - $ay * $by - $az * $bz),
        ($aw * $bx + $ax * $bw + $ay * $bz - $az * $by),
        ($aw * $by - $ax * $bz + $ay * $bw + $az * $bx),
        ($aw * $bz + $ax * $by - $ay * $bx + $az * $bw))
}

function Get-QuatRotate($Q, $V) {
    $p = Get-QuatMul (Get-QuatMul $Q @(0, $V[0], $V[1], $V[2])) @($Q[0], (-$Q[1]), (-$Q[2]), (-$Q[3]))
    return @($p[1], $p[2], $p[3])
}

# Rotation about +Y by $Yaw radians (yaw 0 faces -Z, positive turns left).
function Get-YawQuat([double]$Yaw) { return @([Math]::Cos($Yaw / 2), 0.0, [Math]::Sin($Yaw / 2), 0.0) }

# Heading of a horizontal direction: atan2(-x, -z).
function Get-YawOfDirection($D) { return [Math]::Atan2(-[double]$D[0], -[double]$D[2]) }

# The up/forward heading rule (pose_math.h HeadingAuto). Returns @{ Yaw; Source; Tie }.
function Get-HeadingAuto($Q) {
    $u = Get-QuatRotate $Q @(0, 1, 0)
    $f = Get-QuatRotate $Q @(0, 0, -1)
    $uxz = $u[0] * $u[0] + $u[2] * $u[2]
    $fxz = $f[0] * $f[0] + $f[2] * $f[2]
    $tie = [Math]::Abs($uxz - $fxz) -lt 1e-6
    if ($uxz -gt $fxz) { return @{ Yaw = (Get-YawOfDirection $u); Source = 'up'; Tie = $tie; Other = (Get-YawOfDirection $f) } }
    return @{ Yaw = (Get-YawOfDirection $f); Source = 'forward'; Tie = $tie; Other = (Get-YawOfDirection $u) }
}

# Raw-space Y of the floor (standing y = 0) at raw X/Z.
function Get-FloorYRaw($RawToStanding, [double]$X, [double]$Z) {
    $m = @($RawToStanding | ForEach-Object { [double]$_ })
    return -($m[4] * $X + $m[6] * $Z + $m[7]) / $m[5]
}

# Replayed raw pose of a snapshot device: A * framePose with
# A = (hmd X, floor Y there, hmd Z) rotated by Yaw(heading).
function Get-ReplayedPose($HmdPosition, [double]$Heading, $RawToStanding, $FramePose) {
    $floorY = Get-FloorYRaw $RawToStanding $HmdPosition[0] $HmdPosition[2]
    $yq = Get-YawQuat $Heading
    $p = Get-QuatRotate $yq $FramePose.position
    return @{
        position = @(([double]$HmdPosition[0] + $p[0]), ($floorY + $p[1]), ([double]$HmdPosition[2] + $p[2]))
        rotation = (Get-QuatMul $yq $FramePose.rotation)
    }
}

# Angle difference wrapped to [0, pi].
function Get-AngleDiff([double]$A, [double]$B) {
    $d = ($A - $B) % (2 * [Math]::PI)
    if ($d -gt [Math]::PI) { $d -= 2 * [Math]::PI }
    if ($d -lt -[Math]::PI) { $d += 2 * [Math]::PI }
    return [Math]::Abs($d)
}

# --- driver state ----------------------------------------------------------------

# Polls `ipc_cli status` until state equals $State; returns the status.
function Wait-DriverState([string]$State, [double]$TimeoutSeconds = 10) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $r = Invoke-IpcCli @('--no-vr', '--timeout', '1000', 'status')
        if ($r.ExitCode -eq 0 -and $r.Response.status.state -eq $State) { return $r.Response.status }
        if ((Get-Date) -gt $deadline) {
            $now = if ($r.Response) { "$($r.Response.status.state) ($($r.Response.status.last_message))" } else { $r.Text }
            throw "driver state not '$State' within $TimeoutSeconds s (now: $now)"
        }
        Start-Sleep -Milliseconds 100
    }
}

# Sets config keys through ipc_cli (test data folder). $Config: hashtable.
function Set-DriverConfig([hashtable]$Config) {
    $json = ($Config | ConvertTo-Json -Compress) -replace '"', '\"'
    $r = Invoke-IpcCli @('--no-vr', 'set_config', $json)
    if ($r.ExitCode -ne 0) { throw "set_config $json failed (exit $($r.ExitCode)): $($r.Text)" }
    return $r.Response.status.config
}

# Records a snapshot with the current testrig poses (countdown 0) and returns it (parsed JSON).
function Invoke-Record([int]$WindowMs = 300) {
    Set-DriverConfig @{ record_countdown_seconds = 0; record_window_ms = $WindowMs } | Out-Null
    $before = if (Test-Path (Get-TestSnapshotPath)) { (Get-Item (Get-TestSnapshotPath)).LastWriteTimeUtc } else { $null }
    $r = Invoke-IpcCli @('record')
    if ($r.ExitCode -ne 0) { throw "record failed (exit $($r.ExitCode)): $($r.Text)" }
    $s = Wait-DriverState 'idle' 10
    if ($s.last_message -notmatch 'recording done') { throw "recording did not succeed: $($s.last_message)" }
    $after = (Get-Item (Get-TestSnapshotPath)).LastWriteTimeUtc
    if ($before -and $after -le $before) { throw 'snapshot.json was not rewritten' }
    return [IO.File]::ReadAllText((Get-TestSnapshotPath)) | ConvertFrom-Json
}

# --- restarting test mode (load-order tests) ---------------------------------------

# Testrig settings of the current test-mode session (@{} = defaults: every device created in Init).
if ($null -eq $global:VrcrTestrigSettings) { $global:VrcrTestrigSettings = @{} }

# Restarts test-mode SteamVR through scripts/steamvr-test.ps1 (stop restores everything, start
# backs up again) with other settings: -TestrigSettings (driver_testrig, e.g.
# @{ device_creation_delay_ms = 4000 } or @{ manual_device_creation = $true }), -DriverSettings
# (driver_vrchatrecal), -TestHook / -TestHookSettings (register the Space Calibrator stand-in
# `testhook`), -ExtraSettings (other steamvr.vrsettings sections, @{ power = @{ ... } }).
# The driver's data folder is emptied by start (snapshot and config are gone). Waits until the
# driver answers on its pipe. $global:VrcrSessionExtra is true while anything but testrig
# settings differs from the defaults (see Restart-TestModeIfNotDefault).
function Restart-TestMode {
    param([hashtable]$TestrigSettings = @{}, [hashtable]$DriverSettings = @{}, [switch]$TestHook,
        [hashtable]$TestHookSettings = @{}, [hashtable]$ExtraSettings = @{}, [switch]$NoWaitIpc)
    $script = Join-Path $script:RepoRoot 'scripts\steamvr-test.ps1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script stop | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "steamvr-test stop failed (exit $LASTEXITCODE)" }
    $startArgs = @('start', '-Config', $global:VrcrConfig)
    if ($global:VrcrKeepOtherDrivers) { $startArgs += '-KeepOtherDrivers' }
    # Windows PowerShell strips unescaped double quotes from native arguments.
    $q = { param($h) (($h | ConvertTo-Json -Compress -Depth 5) -replace '"', '\"') }
    if ($TestrigSettings.Count -gt 0) { $startArgs += @('-TestrigSettings', (& $q $TestrigSettings)) }
    if ($DriverSettings.Count -gt 0) { $startArgs += @('-DriverSettings', (& $q $DriverSettings)) }
    if ($TestHook) { $startArgs += '-TestHook' }
    if ($TestHookSettings.Count -gt 0) { $startArgs += @('-TestHookSettings', (& $q $TestHookSettings)) }
    if ($ExtraSettings.Count -gt 0) { $startArgs += @('-ExtraSettings', (& $q $ExtraSettings)) }
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script @startArgs | Out-Host
    $rc = $LASTEXITCODE
    $global:VrcrTestrigSettings = if ($rc -eq 0) { $TestrigSettings } else { @{} }
    $global:VrcrSessionExtra = ($rc -eq 0) -and ($DriverSettings.Count -gt 0 -or $TestHook -or $ExtraSettings.Count -gt 0)
    if ($rc -ne 0) { throw "steamvr-test start failed (exit $rc)" }
    if (-not $NoWaitIpc) { Wait-IpcStatus 30 | Out-Null }
}

# Restarts test mode with these testrig settings unless the session already runs with exactly
# them and nothing else non-default.
function Restart-TestModeIfNotDefault([hashtable]$TestrigSettings = @{}) {
    $same = -not $global:VrcrSessionExtra -and
        (($global:VrcrTestrigSettings | ConvertTo-Json -Compress) -eq ($TestrigSettings | ConvertTo-Json -Compress))
    if (-not $same) { Restart-TestMode -TestrigSettings $TestrigSettings }
}

# testhook's own log (data folder of the run).
function Get-TestHookLogLines { $p = Join-Path (Get-TestDataDir) 'testhook.log'; if (Test-Path $p) { return Get-Content $p } }

# Polls status until $Predicate (scriptblock taking the status) is true; returns the status.
function Wait-DriverStatus([scriptblock]$Predicate, [double]$TimeoutSeconds, [string]$What) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ($true) {
        $r = Invoke-IpcCli @('--no-vr', '--timeout', '1000', 'status')
        if ($r.ExitCode -eq 0 -and (& $Predicate $r.Response.status)) { return $r.Response.status }
        if ((Get-Date) -gt $deadline) {
            $t = if ($r.Response) { $r.Response.status.triggers | ConvertTo-Json -Compress } else { $r.Text }
            throw "timed out after $TimeoutSeconds s waiting for: $What (triggers: $t)"
        }
        Start-Sleep -Milliseconds 100
    }
}

# SteamVR's log folder (vrserver.txt), from openvrpaths.vrpath.
function Get-SteamVrLogDir {
    $p = [IO.File]::ReadAllText((Join-Path $env:LOCALAPPDATA 'openvr\openvrpaths.vrpath')) | ConvertFrom-Json
    return @($p.log)[0]
}
