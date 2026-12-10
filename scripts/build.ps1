<#
.SYNOPSIS
    Configures and builds VRChatRecalibrator without making VR stutter.

.DESCRIPTION
    Runs CMake (Visual Studio 2022 generator, x64) at BelowNormal process
    priority with limited parallelism. Child processes (MSBuild, cl.exe,
    link.exe) inherit the BelowNormal priority class. MSBuild node reuse is
    disabled so no normal-priority build nodes from earlier builds are reused.

.PARAMETER Config
    Debug (default) or Release.

.PARAMETER Jobs
    Number of parallel MSBuild projects. Default: half the logical cores.

.PARAMETER Target
    Build only these targets (e.g. driver_vrchatrecal). Default: all.

.PARAMETER Package
    Also build the `package` target (build/package/vrchatrecal/).

.PARAMETER Zip
    Also build the `zip` target: build/vrchatrecal-<version>.zip (package folder +
    README/INSTALL/USER_GUIDE). Release only.

.PARAMETER Test
    Run the unit tests with ctest after building.

.PARAMETER Reconfigure
    Run the CMake configure step even if build/ is already configured.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Package -Test
    powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Zip
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug',
    [int]$Jobs = 0,
    [string[]]$Target = @(),
    [switch]$Package,
    [switch]$Zip,
    [switch]$Test,
    [switch]$Reconfigure
)

$ErrorActionPreference = 'Stop'

# With `powershell -File`, "-Target a,b" arrives as one string: split it.
$Target = @($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ })

$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'

if ($Jobs -le 0) {
    $Jobs = [Math]::Max(1, [int][Math]::Floor([Environment]::ProcessorCount / 2))
}

function Invoke-Checked {
    param([string]$Exe, [string[]]$Arguments)
    Write-Host "> $Exe $($Arguments -join ' ')" -ForegroundColor Cyan
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Exe failed with exit code $LASTEXITCODE"
    }
}

$cmake = (Get-Command cmake -ErrorAction SilentlyContinue)
if (-not $cmake) {
    $cmakePath = 'C:\Program Files\CMake\bin\cmake.exe'
    if (-not (Test-Path $cmakePath)) { throw 'cmake not found' }
} else {
    $cmakePath = $cmake.Source
}
$ctestPath = Join-Path (Split-Path -Parent $cmakePath) 'ctest.exe'

$self = Get-Process -Id $PID
$oldPriority = $self.PriorityClass
$oldNodeReuse = $env:MSBUILDDISABLENODEREUSE
try {
    $self.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal
    $env:MSBUILDDISABLENODEREUSE = '1'

    if ($Reconfigure -or -not (Test-Path (Join-Path $buildDir 'CMakeCache.txt'))) {
        Invoke-Checked $cmakePath @('-S', $root, '-B', $buildDir, '-G', 'Visual Studio 17 2022', '-A', 'x64')
    }

    $buildArgs = @('--build', $buildDir, '--config', $Config, '--parallel', "$Jobs")
    if ($Target.Count -gt 0) { $buildArgs += @('--target') + $Target }
    $buildArgs += @('--', '/nodeReuse:false', '/nologo', '/v:minimal')
    Invoke-Checked $cmakePath $buildArgs

    if ($Package) {
        Invoke-Checked $cmakePath @('--build', $buildDir, '--config', $Config, '--target', 'package',
            '--', '/nodeReuse:false', '/nologo', '/v:minimal')
        Write-Host "Package: $(Join-Path $buildDir 'package\vrchatrecal')" -ForegroundColor Green
    }

    if ($Zip) {
        Invoke-Checked $cmakePath @('--build', $buildDir, '--config', $Config, '--target', 'zip',
            '--', '/nodeReuse:false', '/nologo', '/v:minimal')
        Get-ChildItem (Join-Path $buildDir 'vrchatrecal-*.zip') | ForEach-Object { Write-Host "Zip: $($_.FullName)" -ForegroundColor Green }
    }

    if ($Test) {
        Invoke-Checked $ctestPath @('--test-dir', $buildDir, '-C', $Config, '--output-on-failure')
    }
}
finally {
    $self.PriorityClass = $oldPriority
    $env:MSBUILDDISABLENODEREUSE = $oldNodeReuse
}
