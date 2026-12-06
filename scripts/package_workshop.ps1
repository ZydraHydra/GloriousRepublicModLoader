# ============================================================================
# package_workshop.ps1 — Stage GRML release & Steam Workshop package
# ============================================================================
# Usage:
#   .\scripts\package_workshop.ps1
#   .\scripts\package_workshop.ps1 -Build
#   .\scripts\package_workshop.ps1 -Version 2.1.0-alpha.1 -Visibility 2
# ============================================================================
param(
    [string]$Version = "",
    [string]$PublishedFileId = "",
    [ValidateSet("0", "1", "2")]
    [string]$Visibility = "",
    [string]$Changenote = "",
    [switch]$Build
)

$ErrorActionPreference = "Stop"

function Convert-MarkdownToSteamBBCode {
    param([string]$Text)
    $t = $Text -replace '`([^`]+)`', '[i]$1[/i]'
    $t = $t -replace '\*\*((?:(?!\*\*).)+?)\*\*', '[b]$1[/b]'
    $t = $t -replace '\[([^\]]+)\]\((https?://[^)]+)\)', '[url=$2]$1[/url]'
    return $t
}

function ConvertTo-VdfString {
    # SteamCMD's workshop_build_item parses KeyValues with escape sequences disabled
    # (UsesEscapeSequences = false): backslashes and literal "\n" are kept verbatim,
    # real newlines are preserved inside quotes, and any '"' terminates the string.
    param([string]$Text)
    if ($null -eq $Text) { return "" }
    $t = $Text -replace "`r`n", "`n"
    $t = $t -replace "`r", "`n"
    $t = $t -replace '"', "'"
    return $t
}

function Test-VdfSyntax {
    # Strict Valve KeyValues tokenizer (UsesEscapeSequences = false) to catch
    # unescaped quotes, stray tokens, or unbalanced braces before SteamCMD runs.
    param([string]$VdfText)
    $tokens = New-Object System.Collections.Generic.List[object]
    $len = $VdfText.Length
    $i = 0
    while ($i -lt $len) {
        $ch = $VdfText[$i]
        if ([char]::IsWhiteSpace($ch)) {
            $i++
            continue
        }
        if ($ch -eq '/' -and ($i + 1) -lt $len -and $VdfText[$i + 1] -eq '/') {
            while ($i -lt $len -and $VdfText[$i] -ne "`n") { $i++ }
            continue
        }
        if ($ch -eq '"') {
            $i++
            $start = $i
            while ($i -lt $len -and $VdfText[$i] -ne '"') { $i++ }
            if ($i -ge $len) {
                throw "VDF syntax error: unterminated quoted string starting at offset $start"
            }
            $tokens.Add([pscustomobject]@{ Type = 'String'; Value = $VdfText.Substring($start, $i - $start); Offset = $start })
            $i++
            continue
        }
        if ($ch -eq '{' -or $ch -eq '}') {
            $tokens.Add([pscustomobject]@{ Type = [string]$ch; Value = [string]$ch; Offset = $i })
            $i++
            continue
        }
        $start = $i
        while ($i -lt $len -and -not [char]::IsWhiteSpace($VdfText[$i]) -and $VdfText[$i] -notin @('"', '{', '}')) { $i++ }
        $bare = $VdfText.Substring($start, $i - $start)
        throw "VDF syntax error: unexpected unquoted token '$bare' at offset $start (likely caused by an unescaped quote earlier in the file)"
    }

    if ($tokens.Count -lt 4 -or $tokens[0].Type -ne 'String' -or $tokens[1].Type -ne '{') {
        throw "VDF syntax error: expected root object '`"workshopitem`" { ... }'"
    }

    $state = @{ pos = 2 }
    $parseObject = $null
    $parseObject = {
        param([string]$ObjName)
        $map = [ordered]@{}
        while ($state.pos -lt $tokens.Count) {
            $tok = $tokens[$state.pos]
            if ($tok.Type -eq '}') {
                $state.pos++
                return $map
            }
            if ($tok.Type -ne 'String') {
                throw "VDF syntax error in '$ObjName': expected key string at offset $($tok.Offset), got '$($tok.Value)'"
            }
            $key = $tok.Value
            $state.pos++
            if ($state.pos -ge $tokens.Count) {
                throw "VDF syntax error in '$ObjName': unexpected EOF after key '$key'"
            }
            $valTok = $tokens[$state.pos]
            if ($valTok.Type -eq 'String') {
                $map[$key] = $valTok.Value
                $state.pos++
            } elseif ($valTok.Type -eq '{') {
                $state.pos++
                $map[$key] = & $parseObject $key
            } else {
                throw "VDF syntax error in '$ObjName': expected value or '{' for key '$key' at offset $($valTok.Offset)"
            }
        }
        throw "VDF syntax error in '$ObjName': missing closing '}'"
    }

    $rootObj = & $parseObject $tokens[0].Value
    if ($state.pos -ne $tokens.Count) {
        throw "VDF syntax error: trailing tokens after root object at offset $($tokens[$state.pos].Offset)"
    }
    return $rootObj
}

function Get-GrmlChangelogData {
    param(
        [string]$RootDir,
        [string]$ResolvedVer
    )
    $changelogMd = Join-Path $RootDir "CHANGELOG.md"
    $latestPlain = @()
    $bbSections  = @()

    if (Test-Path $changelogMd) {
        $lines    = Get-Content $changelogMd -Encoding UTF8
        $sections = @()
        $curTitle = $null
        $curItems = @()
        foreach ($raw in $lines) {
            $line = $raw.Trim()
            if ($line -match '^##\s+(.+)$') {
                if ($curTitle) {
                    $sections += [pscustomobject]@{ title = $curTitle; items = $curItems }
                }
                $curTitle = ($Matches[1] -replace '^\[|\]$', '').Trim()
                $curItems = @()
            } elseif ($curTitle -and $line -match '^[-*]\s+(.+)$') {
                $curItems += $Matches[1].Trim()
            }
        }
        if ($curTitle) {
            $sections += [pscustomobject]@{ title = $curTitle; items = $curItems }
        }

        if ($sections.Count -gt 0) {
            $top = $sections[0]
            foreach ($item in $top.items) {
                $plain = $item -replace '\*\*([^*]+)\*\*', '$1' -replace '`([^`]+)`', '$1'
                $latestPlain += "- $plain"
            }

            $maxSections = [Math]::Min(3, $sections.Count)
            for ($i = 0; $i -lt $maxSections; $i++) {
                $sec = $sections[$i]
                $bbItems = @()
                foreach ($item in $sec.items) {
                    $bbItems += "[*] $(Convert-MarkdownToSteamBBCode $item)"
                }
                $bb = "[b]$($sec.title)[/b][list]`n" + ($bbItems -join "`n") + "`n[/list]"
                $bbSections += [pscustomobject]@{
                    title   = $sec.title
                    bb      = $bb
                    bbItems = $bbItems
                }
            }
        }
    }

    if ($latestPlain.Count -eq 0) {
        $git = Get-Command git -ErrorAction SilentlyContinue
        if ($git -and (Test-Path (Join-Path $RootDir ".git"))) {
            Push-Location $RootDir
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            try {
                $lastTag = (& git describe --tags --abbrev=0 2>$null | Select-Object -First 1)
                $range   = if ($LASTEXITCODE -eq 0 -and $lastTag) { "$lastTag..HEAD" } else { "-n 8" }
                $commits = & git log $range --no-merges --pretty=format:"- %s" 2>$null
                if ($LASTEXITCODE -eq 0 -and $commits) {
                    $latestPlain = @($commits)
                }
            } finally {
                $global:LASTEXITCODE = 0
                $ErrorActionPreference = $prevEap
                Pop-Location
            }
        }
    }

    $plainBlock = if ($latestPlain.Count -gt 0) {
        "Release v$ResolvedVer`n" + ($latestPlain -join "`n")
    } else {
        "Release v$ResolvedVer"
    }

    return [pscustomobject]@{
        changenote = $plainBlock
        bbSections = $bbSections
    }
}

$Root = Split-Path $PSScriptRoot -Parent

$ResolvedVer = $Version.Trim() -replace '^v', ''
if (-not $ResolvedVer) {
    $ResolvedVer = (Get-Content (Join-Path $Root "VERSION") -TotalCount 1).Trim()
}

if ($Build) {
    & (Join-Path $Root "build.ps1")
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed"
    }
}

$ReleaseBinDir = Join-Path $Root "build\release"
$CoreFiles = @("GloriousRepublicModLoader.exe", "grml_runtime.dll", "grml_offsets.ini")
foreach ($f in $CoreFiles) {
    $p = Join-Path $ReleaseBinDir $f
    if (-not (Test-Path $p) -or (Get-Item $p).Length -le 0) {
        throw "Missing or empty build output: $p — run .\build.ps1 (or pass -Build)"
    }
}

$MetaPath = Join-Path $Root "steamcmd\workshop.json"
$meta = if (Test-Path $MetaPath) {
    Get-Content $MetaPath -Raw -Encoding UTF8 | ConvertFrom-Json
} else {
    [pscustomobject]@{
        appId           = "784150"
        publishedFileId = "0"
        workshopTitle   = "Glorious Republic Mod Loader (GRML)"
        visibility      = "2"
    }
}

$resolvedId = $PublishedFileId.Trim()
if (-not $resolvedId -and $env:WORKSHOP_PUBLISHED_FILE_ID) {
    $resolvedId = $env:WORKSHOP_PUBLISHED_FILE_ID.Trim()
}
if (-not $resolvedId -and $meta.publishedFileId) {
    $resolvedId = ([string]$meta.publishedFileId).Trim()
}
if (-not $resolvedId) {
    $resolvedId = "0"
}

$resolvedVis = if ($Visibility) { $Visibility } elseif ($meta.visibility) { [string]$meta.visibility } else { "2" }
$workshopTitle = if ($meta.workshopTitle) { [string]$meta.workshopTitle } else { "Glorious Republic Mod Loader (GRML)" }

$StageDir   = Join-Path $Root "release\GRML_v${ResolvedVer}"
$ContentDir = Join-Path $StageDir "content"

if (Test-Path $StageDir) {
    Remove-Item $StageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $ContentDir | Out-Null

# 1. Copy core binaries, offsets & LICENSE into content/
foreach ($f in $CoreFiles) {
    Copy-Item (Join-Path $ReleaseBinDir $f) $ContentDir -Force
}
Copy-Item (Join-Path $Root "LICENSE") $ContentDir -Force

# 2. Generate/copy previewimage.png (< 1 MB required by Steam)
$PreviewStage   = Join-Path $StageDir "previewimage.png"
$PreviewContent = Join-Path $ContentDir "previewimage.png"
$PreviewSrc     = Join-Path $Root "steamcmd\previewimage.png"
$GenScript      = Join-Path $PSScriptRoot "generate_preview.ps1"
if (Test-Path $GenScript) {
    $regen = (-not (Test-Path $PreviewSrc)) -or ((Get-Item $GenScript).LastWriteTimeUtc -gt (Get-Item $PreviewSrc).LastWriteTimeUtc)
    if ($regen) {
        & $GenScript
    }
}
if (-not (Test-Path $PreviewSrc)) {
    throw "Preview image not found at $PreviewSrc"
}
Copy-Item $PreviewSrc $PreviewStage -Force
Copy-Item $PreviewSrc $PreviewContent -Force

$previewSize = (Get-Item $PreviewStage).Length
if ($previewSize -gt 1048576) {
    throw "previewimage.png exceeds Steam's 1 MB limit ($previewSize bytes)"
}

# 3. Copy workshopconfig.ini into content/
$CfgSrc = Join-Path $Root "steamcmd\workshopconfig.ini"
if (Test-Path $CfgSrc) {
    $cfgText = Get-Content $CfgSrc -Raw -Encoding UTF8
    if ($resolvedId -and $resolvedId -ne "0") {
        $cfgText = $cfgText -replace '(?m)^\$ITEM_ID\s+\S+', "`$ITEM_ID $resolvedId"
    }
    $cfgText = $cfgText -replace '(?m)^\$VISIBILITY\s+\S+', "`$VISIBILITY $resolvedVis"
    $cfgText = $cfgText -replace '(?m)^\$ITEM_NAME\s+".*"', "`$ITEM_NAME `"$workshopTitle`""
    $cfgText = $cfgText -replace '\{VERSION\}', $ResolvedVer
    [System.IO.File]::WriteAllText((Join-Path $ContentDir "workshopconfig.ini"), $cfgText, (New-Object System.Text.UTF8Encoding $false))
}

# 4. Render clean workshop_item.vdf OUTSIDE content/
$changelogData = Get-GrmlChangelogData -RootDir $Root -ResolvedVer $ResolvedVer
$note = if ($Changenote) { $Changenote } else { $changelogData.changenote }
$VdfSrc = Join-Path $Root "steamcmd\workshop_item.vdf"
if (Test-Path $VdfSrc) {
    $contentSlash = $ContentDir -replace '\\', '/'
    $previewSlash = $PreviewStage -replace '\\', '/'
    $vdf = Get-Content $VdfSrc -Raw -Encoding UTF8
    $vdf = $vdf.Replace('{WORKSHOP_TITLE}', (ConvertTo-VdfString $workshopTitle))
    $vdf = $vdf.Replace('{VERSION}', (ConvertTo-VdfString $ResolvedVer))
    $vdf = $vdf.Replace('{PUBLISHED_FILE_ID}', (ConvertTo-VdfString $resolvedId))
    $vdf = $vdf.Replace('{CONTENT_DIR}', (ConvertTo-VdfString $contentSlash))
    $vdf = $vdf.Replace('{PREVIEW_FILE}', (ConvertTo-VdfString $previewSlash))
    $vdf = $vdf.Replace('{VISIBILITY}', (ConvertTo-VdfString $resolvedVis))
    $vdf = $vdf.Replace('{CHANGENOTE}', (ConvertTo-VdfString $note))

    # Steam Workshop caps ISteamUGC::SetItemDescription at 8,000 characters.
    $maxDescChars = 7900
    $baseDescLen  = 0
    $vdfWithoutChangelog = $vdf.Replace('{CHANGELOG_SECTION}', '')
    if ($vdfWithoutChangelog -match '(?s)"description"\s+"([^"]*)"\s+"language"') {
        $baseDescLen = $Matches[1].Length
    }
    $fittedChangelog = ""
    $sectionsList = @($changelogData.bbSections)
    if ($sectionsList.Count -gt 0 -and $baseDescLen -gt 0) {
        $header    = "`n`n[h1]Recent Changelog[/h1]"
        $candidate = $header
        $added     = 0
        foreach ($secObj in $sectionsList) {
            $cleanSec = ConvertTo-VdfString $secObj.bb
            $next = if ($added -eq 0) { $candidate + $cleanSec } else { $candidate + "`n" + $cleanSec }
            if (($baseDescLen + $next.Length) -le $maxDescChars) {
                $candidate = $next
                $added++
            } else {
                # If even the latest release section exceeds the remaining description budget,
                # include as many top highlights as fit rather than dropping Recent Changelog.
                if ($added -eq 0 -and $secObj.bbItems.Count -gt 0) {
                    $secPrefix = "[b]$(ConvertTo-VdfString $secObj.title)[/b][list]"
                    $moreTail  = "`n[*] [i]...and more — see full release notes on GitHub.[/i]`n[/list]"
                    $partial   = $candidate + $secPrefix
                    $keptItems = 0
                    foreach ($itemLine in $secObj.bbItems) {
                        $cleanItem = ConvertTo-VdfString $itemLine
                        $withItem  = $partial + "`n" + $cleanItem
                        if (($baseDescLen + $withItem.Length + $moreTail.Length) -le $maxDescChars) {
                            $partial = $withItem
                            $keptItems++
                        } else {
                            break
                        }
                    }
                    if ($keptItems -gt 0) {
                        $candidate = $partial + $moreTail
                        $added++
                    }
                }
                break
            }
        }
        if ($added -gt 0) {
            $fittedChangelog = $candidate
        }
    }
    $vdf = $vdf.Replace('{CHANGELOG_SECTION}', $fittedChangelog)

    $parsedVdf = Test-VdfSyntax -VdfText $vdf
    if ($parsedVdf.Contains('description')) {
        $finalLen = ([string]$parsedVdf['description']).Length
        if ($finalLen -gt 8000) {
            throw "Steam Workshop description exceeds 8,000-char limit ($finalLen chars)"
        }
        Write-Host "  Description : $finalLen / 8000 chars"
    }

    [System.IO.File]::WriteAllText((Join-Path $StageDir "workshop_item.vdf"), $vdf, (New-Object System.Text.UTF8Encoding $false))
}

# 5. Create clean standalone ZIP for GitHub Releases / manual install
$ZipStage = Join-Path $StageDir "zip_tmp"
New-Item -ItemType Directory -Force -Path $ZipStage | Out-Null
foreach ($f in $CoreFiles) {
    Copy-Item (Join-Path $ReleaseBinDir $f) $ZipStage -Force
}
Copy-Item (Join-Path $Root "LICENSE") $ZipStage -Force
$ZipPath = Join-Path $StageDir "GRML-v${ResolvedVer}-win64.zip"
Compress-Archive -Path "$ZipStage\*" -DestinationPath $ZipPath -Force
Remove-Item $ZipStage -Recurse -Force

Write-Host "Staged GRML v$ResolvedVer -> $StageDir" -ForegroundColor Green
Write-Host "  Workshop ID : $resolvedId"
Write-Host "  Visibility  : $resolvedVis (0=Public, 1=Friends, 2=Hidden)"
Write-Host "  Archive zip : $ZipPath"
