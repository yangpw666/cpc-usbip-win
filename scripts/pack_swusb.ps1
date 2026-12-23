param(
  [ValidateSet("Release", "Debug")]
  [string]$Configuration = "Release",
  [string]$Pfx = "",
  [string]$PfxPassword = "usbip",
  [switch]$SkipBuild,
  [switch]$SkipSign
)

# Builds the WDM vhci driver and its installer, then packages them as SWUSB:
#   dist\SWUSB\{SWUSB.sys,SWUSB.inf,SWUSB_root.inf,SWUSB.cat,mg-usbip.exe,SWUSB_attacher.exe,
#               SWUSB_test.cer}
#   dist\SWUSB-x64.zip
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
if (-not $Pfx) { $Pfx = Join-Path $root "driver\usbip_test.pfx" }
$platform = "x64"
$out = Join-Path $root "$Configuration\$platform"
$dist = Join-Path $root "dist\SWUSB"
$zip = Join-Path $root "dist\SWUSB-$platform.zip"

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
  if (-not $pick) { throw "$name not found (install WDK or restore usbip-win2 packages)" }
  return $pick.FullName
}

$inf2cat = Find-Tool "Inf2Cat.exe"
$signtool = Find-Tool "signtool.exe"
$env:PATH = "$(Split-Path -Parent $inf2cat);$(Split-Path -Parent $signtool);$env:PATH"

if (-not $SkipBuild) {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
  $msbuild = & $vswhere -latest -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
  if (-not $msbuild) { throw "MSBuild not found" }
  # gencat.bat signs inside the build; signing is done below so the catalog matches the final sys.
  $env:USBIP_WIN_SKIP_SIGN = "1"
  foreach ($proj in @("driver\vhci\usbip_vhci.vcxproj", "userspace\src\usbip\usbip.vcxproj",
                      "userspace\src\attacher\attacher.vcxproj")) {
    Write-Host "[swusb][I] build $proj $Configuration|$platform"
    & $msbuild (Join-Path $root $proj) /nologo /m /v:minimal `
      "/p:Configuration=$Configuration" "/p:Platform=$platform" "/p:SolutionDir=$root\"
    if ($LASTEXITCODE -ne 0) { throw "build failed: $proj" }
  }
}

if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory -Force $dist | Out-Null
foreach ($f in @("SWUSB.sys", "SWUSB.inf", "SWUSB_root.inf", "mg-usbip.exe", "SWUSB_attacher.exe")) {
  $src = Join-Path $out $f
  if (-not (Test-Path $src)) { throw "missing build output $src" }
  Copy-Item $src $dist
}

if (-not $SkipSign) {
  Write-Host "[swusb][I] sign SWUSB.sys with $Pfx"
  & $signtool sign /fd SHA256 /f $Pfx /p $PfxPassword (Join-Path $dist "SWUSB.sys")
  if ($LASTEXITCODE -ne 0) { throw "signtool failed for SWUSB.sys" }
}

Write-Host "[swusb][I] inf2cat"
& $inf2cat "/driver:$dist" "/os:10_X64" /uselocaltime
if ($LASTEXITCODE -ne 0) { throw "inf2cat failed" }
# inf2cat lower-cases the catalog name; NTFS is case-preserving, so rename via a temp name.
$cat = Join-Path $dist "SWUSB.cat"
Move-Item (Join-Path $dist "swusb.cat") "$cat.tmp"
Move-Item "$cat.tmp" $cat

if (-not $SkipSign) {
  & $signtool sign /fd SHA256 /f $Pfx /p $PfxPassword (Join-Path $dist "SWUSB.cat")
  if ($LASTEXITCODE -ne 0) { throw "signtool failed for SWUSB.cat" }
  $cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($Pfx, $PfxPassword)
  [IO.File]::WriteAllBytes((Join-Path $dist "SWUSB_test.cer"), $cert.Export("Cert"))
}

if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $dist "*") -DestinationPath $zip
Write-Host "[swusb][I] packaged $dist -> $zip"
Get-ChildItem $dist | Select-Object Name, Length | Format-Table -AutoSize
