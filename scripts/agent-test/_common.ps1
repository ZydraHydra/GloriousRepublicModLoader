# _common.ps1 — shared helpers for the GRML agent-test scripts.
# Dot-source this from the other scripts:  . "$PSScriptRoot\_common.ps1"

function Get-GrmlDataDir {
    return (Join-Path $env:LOCALAPPDATA "GRML")
}

function Wait-GrmlPort {
    param([string]$Port = "38420", [int]$TimeoutSec = 15)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        $c = Get-NetTCPConnection -LocalPort ([int]$Port) -State Listen -ErrorAction SilentlyContinue
        if ($c) { return $true }
        Start-Sleep -Milliseconds 300
    }
    return $false
}

function Invoke-GrmlRpc {
    param(
        [string]$Method,
        [hashtable]$Params = @{},
        [string]$Port = "38420",
        [int]$Id = 1
    )
    $url  = "http://127.0.0.1:$Port/mcp"
    $body = @{ jsonrpc = "2.0"; id = $Id; method = $Method; params = $Params } | ConvertTo-Json -Depth 10
    return (Invoke-RestMethod -Uri $url -Method Post -ContentType "application/json" -Body $body)
}

function Invoke-GrmlTool {
    param(
        [string]$Name,
        [hashtable]$ToolArgs = @{},
        [string]$Port = "38420"
    )
    $r = Invoke-GrmlRpc -Method "tools/call" -Params @{ name = $Name; arguments = $ToolArgs } -Port $Port
    if ($r.error) { throw "MCP error: $($r.error.message)" }
    $text = $r.result.content[0].text
    if ($r.result.isError) {
        return [pscustomobject]@{ IsError = $true; Text = $text; Json = $null }
    }
    $json = $null
    try { $json = $text | ConvertFrom-Json } catch { }
    return [pscustomobject]@{ IsError = $false; Text = $text; Json = $json }
}

function Get-GrmlLoaderDir {
    # scripts/agent-test -> repo root -> build/release
    $root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
    return (Join-Path $root "build\release")
}
