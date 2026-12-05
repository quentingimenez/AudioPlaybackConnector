# Writes a version into the Windows resource file (the four places it appears), keeping the
# file's encoding and byte-order mark. Windows PowerShell 5.1 compatible.
#   set-rc-version.ps1 -Version 1.5.0 [-Path <rc file>]
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Path
)
$ErrorActionPreference = 'Stop'

if ($Version -notmatch '^v?(\d+)\.(\d+)\.(\d+)$') { throw "Version must look like 1.2.3, got: $Version" }
$major, $minor, $patch = $Matches[1], $Matches[2], $Matches[3]
$commaForm = "$major,$minor,$patch,0"
$dotForm = "$major.$minor.$patch.0"

if (-not $Path) {
    $root = (git rev-parse --show-toplevel).Trim()
    $Path = Join-Path $root 'AudioPlaybackConnector.rc'
}
$Path = (Resolve-Path $Path).Path

$bytes = [System.IO.File]::ReadAllBytes($Path)
if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
    $encoding = New-Object System.Text.UnicodeEncoding($false, $true)
}
elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
    $encoding = New-Object System.Text.UTF8Encoding($true)
}
else {
    $encoding = New-Object System.Text.UTF8Encoding($false)
}
$preamble = $encoding.GetPreamble()
$text = $encoding.GetString($bytes, $preamble.Length, $bytes.Length - $preamble.Length)

# Case-sensitive on purpose: FILEVERSION (statement) and "FileVersion" (string) are distinct.
$edits = @(
    @{ Pattern = '(?<=\bFILEVERSION\s+)\d+,\s*\d+,\s*\d+,\s*\d+'; Value = $commaForm },
    @{ Pattern = '(?<=\bPRODUCTVERSION\s+)\d+,\s*\d+,\s*\d+,\s*\d+'; Value = $commaForm },
    @{ Pattern = '(?<="FileVersion",\s*")[^"]*'; Value = $dotForm },
    @{ Pattern = '(?<="ProductVersion",\s*")[^"]*'; Value = $dotForm }
)
foreach ($edit in $edits) {
    $regex = New-Object System.Text.RegularExpressions.Regex($edit.Pattern)
    $count = $regex.Matches($text).Count
    if ($count -ne 1) { throw "Expected exactly one match for $($edit.Pattern), found $count" }
    $text = $regex.Replace($text, $edit.Value)
}

$body = $encoding.GetBytes($text)
$result = New-Object byte[] ($preamble.Length + $body.Length)
[Array]::Copy($preamble, 0, $result, 0, $preamble.Length)
[Array]::Copy($body, 0, $result, $preamble.Length, $body.Length)
[System.IO.File]::WriteAllBytes($Path, $result)
"$Path -> $dotForm"
