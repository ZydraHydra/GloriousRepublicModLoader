# Test-GrmlQuickLoad.ps1 — direct-save quick-load: launch into a save, reach save_loaded, no crash, screenshot.
param(
    [string]$SaveName = "autosave1",
    [string]$Port = "38420"
)
$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_common.ps1"

$launch = Invoke-GrmlTool -Name "launch_game" -ToolArgs @{ saveName = $SaveName } -Port $Port
if ($launch.IsError) { Write-Error "launch failed: $($launch.Text)"; exit 1 }

$wait = Invoke-GrmlTool -Name "wait_for_game_state" -ToolArgs @{ targetState = "save_loaded"; expectedSave = $SaveName; timeoutMs = 90000 } -Port $Port
if ($wait.Json.crashed -or -not $wait.Json.ok) {
    Write-Error "quick-load failed: $($wait.Text)"
    Invoke-GrmlTool -Name "stop_game" -ToolArgs @{} -Port $Port | Out-Null
    exit 1
}

$diag  = Invoke-GrmlTool -Name "get_diagnostics" -ToolArgs @{} -Port $Port
$crash = ($diag.Json.crashGuardHits.Count -gt 0) -or $diag.Json.werCrash.found
$shot  = Invoke-GrmlTool -Name "capture_screenshot" -ToolArgs @{} -Port $Port
Invoke-GrmlTool -Name "stop_game" -ToolArgs @{} -Port $Port | Out-Null

if ($crash) { Write-Error "crash detected during quick-load"; exit 1 }
$black = if ($shot.Json.lookedBlack) { " (WARNING: black capture)" } else { "" }
Write-Output "PASS quick-load '$SaveName'$black  screenshot=$($shot.Json.path)"
exit 0
