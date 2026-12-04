# Builds sf2.dll with MSVC and installs the addon next to RetroVirtualMachine.exe.
#   .\build.ps1 -RvmDir G:\Amstrad
#   .\build.ps1 -NoInstall      only build build\sf2.dll (used by setup\build-setup.ps1)
#   .\build.ps1 -Test           also build and run the test harness
param(
  [string]$RvmDir = "G:\Amstrad",
  [switch]$NoInstall,
  [switch]$Test
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$candidates = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = $candidates | ForEach-Object { Join-Path $_ "VC\Auxiliary\Build\vcvars64.bat" } |
  Where-Object { (Test-Path $_) -and (Test-Path (Join-Path (Split-Path $_) "vcvarsall.bat")) } | Select-Object -First 1
if (-not $vcvars) { throw "MSVC (C++ build tools) not found" }

$out = Join-Path $here "build"
New-Item -ItemType Directory -Force $out | Out-Null
$cmd = "`"$vcvars`" >nul 2>nul && cl /nologo /O2 /W3 /LD /MT `"$here\src\sf2.c`" /Fo`"$out\\`" /Fe`"$out\sf2.dll`" /link /NOLOGO"
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host "Built $out\sf2.dll"
if ($Test) {
  $cmd = "`"$vcvars`" >nul 2>nul && cl /nologo /W3 `"$here\test\harness.c`" /Fo`"$out\\`" /Fe`"$out\harness.exe`""
  cmd /c $cmd
  if ($LASTEXITCODE -ne 0) { throw "harness build failed" }
  & "$out\harness.exe" "$out\sf2.dll" $out
  if ($LASTEXITCODE -ne 0) { throw "tests failed" }
}
if ($NoInstall) { return }

Copy-Item "$here\lua" $RvmDir -Recurse -Force   # device module + wrapper machine classes
$dest = Join-Path $RvmDir "lua\rvm\machine\amstradcpc\devices\misc\symbiface2"
New-Item -ItemType Directory -Force $dest | Out-Null
Copy-Item "$out\sf2.dll" $dest -Force
Write-Host "Installed to $dest"
