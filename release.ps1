<#
.SYNOPSIS
    Bump VERSION in CMakeLists.txt, commit, tag v<version>, and push to trigger Windows Release CI.
.EXAMPLE
    .\release.ps1 -DryRun
    .\release.ps1
    .\release.ps1 1.0.0
#>
param(
    [Parameter(Position = 0)]
    [string]$Version,
    [switch]$DryRun,
    [string]$Remote = "origin"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repoRoot = $PSScriptRoot
$cmakeFile = Join-Path $repoRoot "CMakeLists.txt"

if (-not (Test-Path $cmakeFile)) {
    throw "CMakeLists.txt not found in '$repoRoot'."
}

$content = [System.IO.File]::ReadAllText($cmakeFile)
$projRegex = [regex]'(?m)^([ \t]*project\([^\r\n]*?\bVERSION[ \t]+)([0-9]+\.[0-9]+\.[0-9]+)(\b[^\r\n]*\))'
$match = $projRegex.Match($content)
if (-not $match.Success) {
    throw "Could not find project(... VERSION X.Y.Z ...) in CMakeLists.txt."
}
$currentVersion = $match.Groups[2].Value

if ([string]::IsNullOrWhiteSpace($Version)) {
    $parts = $currentVersion.Split('.')
    $targetVersion = "{0}.{1}.{2}" -f [int]$parts[0], [int]$parts[1], ([int]$parts[2] + 1)
} else {
    $targetVersion = $Version -replace '^[vV]', ''
    if ($targetVersion -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') {
        throw "Invalid version '$Version'. Expected MAJOR.MINOR.PATCH (e.g. 0.2.0)."
    }
}

$tag = "v$targetVersion"

Push-Location $repoRoot
try {
    git rev-parse --is-inside-work-tree *> $null
    if ($LASTEXITCODE -ne 0) {
        throw "Not inside a git repository."
    }

    $branch = (git symbolic-ref --quiet --short HEAD 2>$null)
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($branch)) {
        throw "Detached HEAD: check out a branch before releasing."
    }
    $branch = $branch.Trim()

    git remote get-url $Remote *> $null
    if ($LASTEXITCODE -ne 0) {
        throw "Git remote '$Remote' is not configured."
    }

    $dirty = git status --porcelain
    if ($dirty) {
        throw "Working tree has uncommitted changes. Commit or stash them first."
    }

    git rev-parse -q --verify "refs/tags/$tag" *> $null
    if ($LASTEXITCODE -eq 0) {
        throw "Tag '$tag' already exists locally."
    }

    git ls-remote --exit-code --tags $Remote "refs/tags/$tag" *> $null
    if ($LASTEXITCODE -eq 0) {
        throw "Tag '$tag' already exists on '$Remote'."
    } elseif ($LASTEXITCODE -ne 2) {
        throw "Could not query remote '$Remote' (git ls-remote exited $LASTEXITCODE)."
    }

    if ($DryRun) {
        Write-Host "[dry-run] Branch: $branch -> remote: $Remote"
        if ($currentVersion -ne $targetVersion) {
            Write-Host "[dry-run] Update CMakeLists.txt version: $currentVersion -> $targetVersion"
            Write-Host "[dry-run] Commit: Release $tag"
        } else {
            Write-Host "[dry-run] CMakeLists.txt already at $targetVersion (no version bump commit needed)"
        }
        Write-Host "[dry-run] Create annotated tag: $tag"
        Write-Host "[dry-run] Push: git push --atomic $Remote $branch refs/tags/$tag"
        exit 0
    }

    if ($currentVersion -ne $targetVersion) {
        $updated = $projRegex.Replace($content, "`${1}$targetVersion`${3}", 1)
        [System.IO.File]::WriteAllText($cmakeFile, $updated)

        git add CMakeLists.txt
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        git commit -m "Release $tag"
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }

    git tag -a $tag -m "Release $tag"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    git push --atomic $Remote $branch "refs/tags/$tag"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Write-Host "Released $tag. GitHub Actions Release CI is now running."
} finally {
    Pop-Location
}
