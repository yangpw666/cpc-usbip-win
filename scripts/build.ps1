param(
  [ValidateSet("Release", "Debug")]
  [string]$Configuration = "Release",
  [ValidateSet("x64", "x86", "Win32")]
  [string]$Platform = "x64",
  [ValidateSet("swusb", "all")]
  [string]$Target = "swusb",
  [switch]$Rebuild,
  [switch]$SkipSign
)

# Builds usbip-win / SWUSB with MSBuild.
# Intermediate files (.obj, .tlog, WPP) go to build\<Configuration>\<Platform>\<Project>\.
# Final binaries go to <Configuration>\<Platform>\ (Release\x64 by default).
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
if ($Platform -eq "Win32") { $Platform = "x86" }
$projPlatform = if ($Platform -eq "x86") { "Win32" } else { "x64" }

function Find-Tool([string]$name) {
  $candidates = @()
  $nuget = Join-Path (Split-Path -Parent $root) "usbip-win2\packages"
  if (Test-Path $nuget) {
    $candidates += Get-ChildItem $nuget -Recurse -Filter $name -ErrorAction SilentlyContinue |
      Where-Object { $_.FullName -match "\\(x64|x86)\\" }
  }
  $kits = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
  if (Test-Path $kits) {
    $candidates += Get-ChildItem $kits -Recurse -Filter $name -ErrorAction SilentlyContinue |
      Where-Object { $_.FullName -match "\\(x64|x86)\\" }
  }
  $pick = $candidates | Sort-Object { $_.FullName -match "\\x64\\" } -Descending |
    Sort-Object { $_.Directory.Parent.Name } -Descending | Select-Object -First 1
  if ($pick) { return $pick.FullName }
  return $null
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; install Visual Studio with MSBuild" }
$msbuild = & $vswhere -latest -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) { throw "MSBuild not found" }

foreach ($tool in @("Inf2Cat.exe", "signtool.exe")) {
  $found = Find-Tool $tool
  if ($found) {
    $env:PATH = "$(Split-Path -Parent $found);$env:PATH"
  }
}

if ($SkipSign) { $env:USBIP_WIN_SKIP_SIGN = "1" }

$msbuildArgs = @(
  "/nologo", "/m", "/v:minimal",
  "/p:Configuration=$Configuration",
  "/p:SolutionDir=$root\"
)
if ($Rebuild) { $msbuildArgs = @("/t:Rebuild") + $msbuildArgs }

Write-Host "[build][I] MSBuild $msbuild"
Write-Host "[build][I] $Configuration|$Platform target=$Target intermediates=$root\build\$Configuration\$projPlatform"

if ($Target -eq "all") {
  & $msbuild (Join-Path $root "usbip_win.sln") @msbuildArgs "/p:Platform=$Platform"
  if ($LASTEXITCODE -ne 0) { throw "build failed: usbip_win.sln" }
} else {
  foreach ($proj in @(
      "driver\lib\libdrv.vcxproj",
      "driver\vhci\usbip_vhci.vcxproj",
      "userspace\lib\usbip_common.vcxproj",
      "userspace\src\usbip\usbip.vcxproj"
    )) {
    Write-Host "[build][I] $proj $Configuration|$projPlatform"
    & $msbuild (Join-Path $root $proj) @msbuildArgs "/p:Platform=$projPlatform"
    if ($LASTEXITCODE -ne 0) { throw "build failed: $proj" }
  }
}

$out = Join-Path $root "$Configuration\$projPlatform"
Write-Host "[build][I] outputs in $out"
if (Test-Path $out) {
  Get-ChildItem $out -File | Select-Object Name, Length | Format-Table -AutoSize
}
