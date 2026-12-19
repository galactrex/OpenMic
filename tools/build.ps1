# OpenMic build script (Windows PowerShell 5.1 compatible).
# Usage: tools\build.ps1 [-Config Debug|Release] [-Jobs 2] [-Test] [-Filter <ctest regex>]
param(
    [ValidateSet('Debug', 'Release')][string]$Config = 'Debug',
    [int]$Jobs = 2,
    [switch]$AllowMoreJobs,
    [switch]$Test,
    [string]$Filter = ''
)
$ErrorActionPreference = 'Stop'
if ($Jobs -lt 1) { Write-Host "-Jobs must be at least 1"; exit 1 }
if ($Jobs -gt 2 -and -not $AllowMoreJobs) { Write-Host "-Jobs max is 2 unless -AllowMoreJobs is passed (owner rule)"; exit 1 }
# Children (cmake, ninja, cl) inherit this priority.
[System.Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'
$root = Split-Path -Parent $PSScriptRoot
$preset = $Config.ToLower()
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { Write-Host "vcvars64.bat not found: $vcvars"; exit 1 }

# Import the MSVC environment into this session.
$envDump = & cmd.exe /c "`"$vcvars`" >nul 2>nul && set"
foreach ($line in $envDump) {
    $i = $line.IndexOf('=')
    if ($i -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $i)) -Value $line.Substring($i + 1) }
}

function Invoke-Step([string]$label, [string]$exe, [string[]]$arguments) {
    Write-Host "== $label"
    $p = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -NoNewWindow -PassThru
    $null = $p.Handle  # cache handle so ExitCode is readable (PS 5.1)
    try { $p.PriorityClass = 'BelowNormal' } catch { }  # process may already have exited
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) { Write-Host "FAILED: $label (exit $($p.ExitCode))"; exit $p.ExitCode }
}

Invoke-Step "configure ($preset)" 'cmake' @('--preset', $preset)
Invoke-Step "build ($preset, jobs $Jobs)" 'cmake' @('--build', '--preset', $preset, '--parallel', "$Jobs")
if ($Test) {
    $t = @('--preset', $preset, '--output-on-failure')
    if ($Filter) { $t += @('-R', ('"' + ($Filter -replace '"', '\"') + '"')) }
    Invoke-Step "test ($preset)" 'ctest' $t
}
Write-Host "OK"
exit 0
