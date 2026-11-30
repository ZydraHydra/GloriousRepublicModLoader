param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$LauncherArgs
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot

Stop-Process -Name "GloriousRepublicModLoader" -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

& "$Root\build.ps1"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$Exe = Join-Path $Root "build\release\GloriousRepublicModLoader.exe"
if (-not (Test-Path $Exe)) { throw "Launcher not found: $Exe" }

if ($LauncherArgs.Count -gt 0) {
    Start-Process -FilePath $Exe -WorkingDirectory (Split-Path $Exe) -ArgumentList $LauncherArgs
} else {
    Start-Process -FilePath $Exe -WorkingDirectory (Split-Path $Exe)
}