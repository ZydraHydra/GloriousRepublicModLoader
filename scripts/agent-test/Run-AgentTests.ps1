# Run-AgentTests.ps1 — run the full agent test suite and print a PASS/FAIL summary.
# Exits non-zero if any test fails.
param(
    [string]$Port = "38420",
    [string]$SaveName = "autosave1",
    [switch]$KeepLauncher
)
$ErrorActionPreference = "Stop"
. "$PSScriptRoot\_common.ps1"

& "$PSScriptRoot\Start-AgentLauncher.ps1" -Port $Port

$results = @()
$boot = & "$PSScriptRoot\Test-GrmlBoot.ps1" -Port $Port 2>&1
$results += [pscustomobject]@{ Test = "boot";      Ok = ($LASTEXITCODE -eq 0); Out = ($boot -join "`n") }
$quick = & "$PSScriptRoot\Test-GrmlQuickLoad.ps1" -Port $Port -SaveName $SaveName 2>&1
$results += [pscustomobject]@{ Test = "quickload"; Ok = ($LASTEXITCODE -eq 0); Out = ($quick -join "`n") }

if (-not $KeepLauncher) {
    Get-Process GloriousRepublicModLoader -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}

$fail = 0
foreach ($r in $results) {
    if ($r.Ok) { $s = "PASS" } else { $s = "FAIL"; $fail++ }
    Write-Output "[$s] $($r.Test): $($r.Out)"
}
Write-Output "Summary: $($results.Count - $fail)/$($results.Count) passed"
exit $fail
