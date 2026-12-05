# Prints, as JSON, what the next release should be: the last release of this repository,
# the commits since then sorted by Conventional Commits type, the suggested bump and tag.
# Read-only: it fetches nothing and changes nothing. Windows PowerShell 5.1 compatible.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

function ConvertTo-VersionParts([string]$Tag) {
    # Accepts v1.2.3 and v1.2.3.4; pre-releases such as v1.4.0-beta are ignored.
    if ($Tag -match '^v?(\d+)\.(\d+)\.(\d+)(?:\.(\d+))?$') {
        $fourth = 0
        if ($Matches[4]) { $fourth = [int]$Matches[4] }
        return , @([int]$Matches[1], [int]$Matches[2], [int]$Matches[3], $fourth)
    }
    return $null
}

function Compare-VersionParts($Left, $Right) {
    for ($i = 0; $i -lt 4; $i++) {
        if ($Left[$i] -ne $Right[$i]) { return [Math]::Sign($Left[$i] - $Right[$i]) }
    }
    return 0
}

$originUrl = (git remote get-url origin).Trim()
if ($originUrl -notmatch 'github\.com[:/](.+?)(?:\.git)?$') { throw "origin is not a GitHub URL: $originUrl" }
$repo = $Matches[1]

# Last release = highest version among this repository's GitHub releases (drafts count: the
# workflow creates drafts) whose tag exists locally.
# Assigned without @(): in PowerShell 5.1, @(... | ConvertFrom-Json) wraps the whole array
# in a one-element array.
$releases = gh release list --repo $repo --limit 100 --json tagName,isDraft,isPrerelease | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw 'gh release list failed' }
$lastTag = $null
$lastParts = $null
foreach ($release in $releases) {
    if ($release.isPrerelease) { continue }
    $parts = ConvertTo-VersionParts $release.tagName
    if (-not $parts) { continue }
    git rev-parse -q --verify "refs/tags/$($release.tagName)" *> $null
    if ($LASTEXITCODE -ne 0) { continue }
    if (-not $lastParts -or (Compare-VersionParts $parts $lastParts) -gt 0) {
        $lastTag = $release.tagName
        $lastParts = $parts
    }
}

# Base for numbering = highest version among every tag known here (local tags include the
# parent repository's when it was fetched) and on origin, so a new tag never reuses or
# sorts below an existing one.
$tagNames = @(git tag --list)
$tagNames += @(git ls-remote --tags origin | ForEach-Object {
        if ($_ -match 'refs/tags/([^\^]+)') { $Matches[1] }
    })
$baseTag = $null
$baseParts = @(0, 0, 0, 0)
foreach ($name in ($tagNames | Sort-Object -Unique)) {
    $parts = ConvertTo-VersionParts $name
    if ($parts -and (Compare-VersionParts $parts $baseParts) -gt 0) {
        $baseTag = $name
        $baseParts = $parts
    }
}

$range = 'HEAD'
if ($lastTag) { $range = "$lastTag..HEAD" }
$raw = git -c i18n.logOutputEncoding=utf-8 log --no-merges "--format=%h%x1f%s%x1f%b%x1e" $range | Out-String
$groups = [ordered]@{ breaking = @(); feat = @(); fix = @(); other = @(); unclassified = @() }
foreach ($record in ($raw -split [char]0x1e)) {
    $fields = $record.Trim() -split [char]0x1f
    if ($fields.Count -lt 2 -or -not $fields[0]) { continue }
    $entry = "$($fields[0]) $($fields[1])"
    $body = ''
    if ($fields.Count -ge 3) { $body = $fields[2] }
    if ($fields[1] -match '^(\w+)(\([^)]*\))?(!)?: ') {
        $type = $Matches[1]
        if ($Matches[3] -or $body -match '(?m)^BREAKING[ -]CHANGE:') { $groups.breaking += $entry }
        elseif ($type -eq 'feat') { $groups.feat += $entry }
        elseif ($type -eq 'fix' -or $type -eq 'perf') { $groups.fix += $entry }
        else { $groups.other += $entry }
    }
    else {
        $groups.unclassified += $entry
    }
}

$bump = 'none'
if ($groups.fix.Count -gt 0) { $bump = 'patch' }
if ($groups.feat.Count -gt 0) { $bump = 'minor' }
if ($groups.breaking.Count -gt 0) { $bump = 'major' }

function Get-NextTag([string]$Kind) {
    switch ($Kind) {
        'major' { return "v$($baseParts[0] + 1).0.0" }
        'minor' { return "v$($baseParts[0]).$($baseParts[1] + 1).0" }
        default { return "v$($baseParts[0]).$($baseParts[1]).$($baseParts[2] + 1)" }
    }
}

[ordered]@{
    repo             = $repo
    lastRelease      = $lastTag
    baseTag          = $baseTag
    range            = $range
    suggestedBump    = $bump
    nextTagIfPatch   = Get-NextTag 'patch'
    nextTagIfMinor   = Get-NextTag 'minor'
    nextTagIfMajor   = Get-NextTag 'major'
    commits          = $groups
} | ConvertTo-Json -Depth 4
