# Replays exactly what CI does (.github/workflows/build.yaml calls this script):
# translation check, NuGet restore, Release x64 build, then the unit tests.
# Works in Windows PowerShell 5.1 and in pwsh. Any missing tool is a failure.
#
# Machines without the Windows SDK 10.0.19041.0 / v142 toolset the project targets (for example a
# PC with only Visual Studio 2022 Build Tools) build with the newest installed SDK and v143; the
# script says so on the console.

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Invoke-Step([string]$name, [scriptblock]$action) {
	Write-Host "==> $name"
	& $action
	if ($LASTEXITCODE -ne 0) { throw "$name failed (exit $LASTEXITCODE)" }
}

$python = Get-Command python -ErrorAction SilentlyContinue
if (-not $python) { throw "python not found" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found" }
$msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) { throw "MSBuild.exe not found" }

$overrides = @()
$sdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10\Include"
if (-not (Test-Path "$sdkRoot\10.0.19041.0")) {
	$sdk = Get-ChildItem $sdkRoot -Directory | Where-Object { $_.Name -like "10.*" } | Sort-Object { [version]$_.Name } | Select-Object -Last 1
	if (-not $sdk) { throw "no Windows 10 SDK found" }
	$overrides = @("-p:WindowsTargetPlatformVersion=$($sdk.Name)", "-p:PlatformToolset=v143")
	Write-Host "Windows SDK 10.0.19041.0 missing: building with $($overrides -join ' ')"
}

Invoke-Step "Translation check" { & python translate/build_translations.py --check }
Invoke-Step "Translation build" { & python translate/build_translations.py }

$nuget = Get-Command nuget -ErrorAction SilentlyContinue
if ($nuget) {
	Invoke-Step "NuGet restore" { & nuget restore AudioPlaybackConnector.sln -NonInteractive }
} else {
	# The restore target of MSBuild reads packages.config the same way as nuget.exe.
	Invoke-Step "NuGet restore" { & $msbuild AudioPlaybackConnector.sln -t:restore -p:RestorePackagesConfig=true -nologo -v:minimal }
}

Invoke-Step "Build Release x64" { & $msbuild AudioPlaybackConnector.sln -p:Configuration=Release -p:Platform=x64 -nologo -v:minimal @overrides }
Invoke-Step "Build tests" { & $msbuild tests/AudioStallPolicyTests.vcxproj -p:Configuration=Release -p:Platform=x64 -nologo -v:minimal @overrides }
Invoke-Step "Unit tests" { & "$root\tests\bin\x64\AudioStallPolicyTests.exe" }

Write-Host "verify: all steps passed"
