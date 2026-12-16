<#
.SYNOPSIS
    Configure (if needed), build, and run WinKit on Windows.
.EXAMPLE
    .\run.ps1
    .\run.ps1 -Config Debug
    .\run.ps1 -Test
    .\run.ps1 --software
#>
param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = $(if ($env:BUILD_CONFIG) { $env:BUILD_CONFIG } else { "Release" }),
    [string]$BuildDir = $(if ($env:BUILD_DIR) { $env:BUILD_DIR } else { "build" }),
    [switch]$BuildOnly,
    [switch]$Test,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$AppArgs
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Find-CMakeTool {
    param([Parameter(Mandatory = $true)][string]$ToolName)

    $cmd = Get-Command $ToolName -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $vswherePaths = @()
    if (${env:ProgramFiles(x86)}) {
        $vswherePaths += Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    }
    if ($env:ProgramFiles) {
        $vswherePaths += Join-Path $env:ProgramFiles "Microsoft Visual Studio\Installer\vswhere.exe"
    }
    foreach ($vswhere in $vswherePaths) {
        if (Test-Path $vswhere) {
            $installs = & $vswhere -products * -sort -property installationPath 2>$null
            foreach ($root in $installs) {
                if (-not $root) { continue }
                $candidate = Join-Path $root "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\$ToolName.exe"
                if (Test-Path $candidate) { return $candidate }
            }
        }
    }

    $fallbackDirs = @()
    if ($env:ProgramFiles) {
        $fallbackDirs += Join-Path $env:ProgramFiles "CMake\bin"
    }
    if (${env:ProgramFiles(x86)}) {
        $fallbackDirs += Join-Path ${env:ProgramFiles(x86)} "CMake\bin"
    }
    foreach ($dir in $fallbackDirs) {
        $candidate = Join-Path $dir "$ToolName.exe"
        if (Test-Path $candidate) { return $candidate }
    }

    throw "Could not find $ToolName.exe. Install CMake or Visual Studio Build Tools with the CMake component."
}

$repoRoot = $PSScriptRoot
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir
} else {
    Join-Path $repoRoot $BuildDir
}

$cmake = Find-CMakeTool "cmake"

if (-not (Test-Path (Join-Path $buildPath "CMakeCache.txt"))) {
    & $cmake -S $repoRoot -B $buildPath -DCMAKE_BUILD_TYPE=$Config
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($Test) {
    & $cmake --build $buildPath --config $Config --parallel
} else {
    & $cmake --build $buildPath --config $Config --target winkit --parallel
}
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Test) {
    $ctestSibling = Join-Path (Split-Path $cmake -Parent) "ctest.exe"
    $ctest = if (Test-Path $ctestSibling) { $ctestSibling } else { Find-CMakeTool "ctest" }
    & $ctest --test-dir $buildPath -C $Config --output-on-failure
    exit $LASTEXITCODE
}

if ($BuildOnly) {
    exit 0
}

$exeCandidates = @(
    (Join-Path $buildPath "$Config\winkit.exe"),
    (Join-Path $buildPath "winkit.exe")
)
$exe = $exeCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $exe) {
    throw "Could not find winkit.exe in '$buildPath'."
}

if ($AppArgs -and $AppArgs.Count -gt 0) {
    & $exe @AppArgs | Out-Default
} else {
    & $exe | Out-Default
}
exit $LASTEXITCODE
