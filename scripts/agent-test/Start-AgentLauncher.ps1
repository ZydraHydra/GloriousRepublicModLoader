# Start-AgentLauncher.ps1 — start the serve-only + MCP launcher and wait for the port.
# The launcher's --serve-only mode runs until stdin closes, so we start it with a
# redirected stdin and keep the Process object alive in a global (holding the pipe
# open) for the lifetime of the agent session.
param(
    [string]$Port = "38420",
    [string]$LoaderDir
)
$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_common.ps1"

if (-not $LoaderDir) { $LoaderDir = Get-GrmlLoaderDir }
$exe = Join-Path $LoaderDir "GloriousRepublicModLoader.exe"
if (-not (Test-Path $exe)) { throw "Launcher not found: $exe (run .\build.ps1 first)" }

Get-Process GloriousRepublicModLoader -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName               = $exe
$psi.Arguments              = "--serve-only --mcp --port $Port"
$psi.UseShellExecute        = $false
$psi.RedirectStandardInput  = $true
$psi.RedirectStandardOutput = $true
$psi.RedirectStandardError  = $true
$proc = [System.Diagnostics.Process]::Start($psi)
$global:GrmlLauncherProc = $proc   # keep stdin pipe open for the session

if (-not (Wait-GrmlPort -Port $Port -TimeoutSec 15)) {
    throw "MCP server did not open port $Port within 15s (the launcher may have exited)"
}
Write-Output "Launcher PID=$($proc.Id)  MCP=http://127.0.0.1:$Port/mcp"
