# Builds the DLL, then the installer: setup\Output\SF2-RVM-Setup-<version>.exe
#   .\setup\build-setup.ps1
param(
  [string]$Iscc
)
$ErrorActionPreference = "Stop"
& (Join-Path $PSScriptRoot "..\build.ps1") -NoInstall
if (-not $Iscc) {
  $Iscc = @("${env:ProgramFiles}\Inno Setup 7\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
            "${env:ProgramFiles}\Inno Setup 6\ISCC.exe", "${env:LOCALAPPDATA}\Programs\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $Iscc) { throw "Inno Setup (ISCC.exe) not found" }
& $Iscc /Q (Join-Path $PSScriptRoot "SF2.iss")
if ($LASTEXITCODE -ne 0) { throw "ISCC failed" }
Get-ChildItem (Join-Path $PSScriptRoot "Output\*.exe") | ForEach-Object { Write-Host "Built $($_.FullName)" }
