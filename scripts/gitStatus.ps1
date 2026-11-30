# export-changes.ps1
$RepoPath = Split-Path -Parent $PSScriptRoot
$OutputFile = Join-Path $RepoPath "gitStatus.txt"
$Excludes = @(
    ":(exclude)src/launcher/ui/static/locales/"
    ":(exclude)gitStatus.txt"
)

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new()
Push-Location $RepoPath
try {
    # Temporarily track untracked files with intent-to-add so they appear in the diff
    $allUntracked = git ls-files --others --exclude-standard -- @Excludes
    if ($allUntracked) {
        git add -N -- $allUntracked
    }

    @(
        "=== GIT STATUS ==="
        git status --short -- @Excludes
        "`n=== GIT DIFF (STAGED, UNSTAGED & NEW FILES) ==="
        git diff HEAD -- @Excludes
    ) | Out-File -FilePath $OutputFile -Encoding utf8

    # Clean up temporary intent-to-add entries without touching already-staged files
    if ($allUntracked) {
        git reset -- $allUntracked | Out-Null
    }

    Write-Host "Exported latest changes to $OutputFile" -ForegroundColor Green
}
finally {
    Pop-Location
}