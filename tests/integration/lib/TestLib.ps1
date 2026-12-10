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

# Lines of driver.log written since $Since (local time).
function Get-DriverLogLines([DateTime]$Since) {
    $path = Get-DriverLogPath
    if (-not (Test-Path $path)) { return , @() }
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
    return , $lines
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
