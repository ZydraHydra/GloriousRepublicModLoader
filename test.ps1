param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$LauncherArgs
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$ReleaseDir = Join-Path $Root "build\release"
$LauncherExe = Join-Path $ReleaseDir "GloriousRepublicModLoader.exe"

if (-not (Test-Path $LauncherExe)) {
    throw "Launcher executable not found after build: $LauncherExe"
}

Write-Host "==> Starting launcher: $LauncherExe" -ForegroundColor Green
if ($LauncherArgs -and $LauncherArgs.Count -gt 0) {
    Start-Process -FilePath $LauncherExe -WorkingDirectory $ReleaseDir -ArgumentList $LauncherArgs
} else {
    Start-Process -FilePath $LauncherExe -WorkingDirectory $ReleaseDir
}
