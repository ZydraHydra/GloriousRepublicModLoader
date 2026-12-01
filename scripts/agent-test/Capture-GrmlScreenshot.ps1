# Capture-GrmlScreenshot.ps1 — capture the game window to a PNG and print its path.
param(
    [int]$Pid = 0,
    [string]$Port = "38420"
)
$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_common.ps1"

$r = Invoke-GrmlTool -Name "capture_screenshot" -ToolArgs @{ pid = $Pid } -Port $Port
if ($r.IsError) { Write-Error $r.Text; exit 1 }
$j = $r.Json
Write-Output "path=$($j.path)"
Write-Output "size=$($j.width)x$($j.height)  lookedBlack=$($j.lookedBlack)"
exit 0
