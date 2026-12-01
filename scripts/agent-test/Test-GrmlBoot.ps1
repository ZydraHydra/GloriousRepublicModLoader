# Test-GrmlBoot.ps1 — boot smoke test: launch, reach process_running, no crash, screenshot.
param(
    [string]$Port = "38420"
)
$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_common.ps1"

$launch = Invoke-GrmlTool -Name "launch_game" -ToolArgs @{} -Port $Port
if ($launch.IsError) { Write-Error "launch failed: $($launch.Text)"; exit 1 }

$wait = Invoke-GrmlTool -Name "wait_for_game_state" -ToolArgs @{ targetState = "process_running"; timeoutMs = 60000 } -Port $Port
if ($wait.Json.crashed -or -not $wait.Json.ok) {
    Write-Error "boot failed: $($wait.Text)"
    Invoke-GrmlTool -Name "stop_game" -ToolArgs @{} -Port $Port | Out-Null
    exit 1
}

$diag  = Invoke-GrmlTool -Name "get_diagnostics" -ToolArgs @{} -Port $Port
$crash = ($diag.Json.crashGuardHits.Count -gt 0) -or $diag.Json.werCrash.found
$shot  = Invoke-GrmlTool -Name "capture_screenshot" -ToolArgs @{} -Port $Port
Invoke-GrmlTool -Name "stop_game" -ToolArgs @{} -Port $Port | Out-Null

if ($crash) { Write-Error "crash detected during boot"; exit 1 }
$black = if ($shot.Json.lookedBlack) { " (WARNING: black capture)" } else { "" }
Write-Output "PASS boot$black  screenshot=$($shot.Json.path)"
exit 0
