# Helper run by the SYMBiFACE II setup. Edits Retro Virtual Machine's machine list and machine files.
#
#   register   -MachineDir <folder>   Creates "Amstrad CPC 6128 SYMBiFACE II.rvm" there and adds it to
#                                     RVM's machine list, unless RVM already lists a machine with the
#                                     board. RVM loads the addon at startup only through such a
#                                     machine, so this is what makes "Expansions > SYMBiFACE II" show
#                                     in its menu.
#   unregister                        Before the addon files are removed: removes the machine that
#                                     "register" created from the list, and takes the board out of
#                                     every other machine (it gets the 1MB expansion's or the M4's
#                                     wrapper class back if it still has one of those, else its stock
#                                     class), so RVM can still open it without the addon.
#
# RVM rewrites machines.lson when it exits, so RVM must be closed while this runs.
param(
  [Parameter(Mandatory)][ValidateSet('register', 'unregister')][string]$Action,
  [string]$MachineDir,
  [string]$AddonDir,
  [string]$ConfigDir
)
$ErrorActionPreference = 'Stop'
# (Windows PowerShell 5.1 has no script path inside the param block)
if (-not $AddonDir) { $AddonDir = Split-Path -Parent $MyInvocation.MyCommand.Path }
if (-not $ConfigDir) { $ConfigDir = Join-Path $env:APPDATA 'Retro Virtual Machine v2.x' }
$utf8 = New-Object System.Text.UTF8Encoding($false)
$listFile = Join-Path $ConfigDir 'machines.lson'
$marker = Join-Path $AddonDir 'setup-machine.txt'   # the machine "register" created
$device = 'rvm.machine.amstradcpc.devices.misc.symbiface2'

function Read-List {
  if (-not (Test-Path $listFile)) { return @() }
  $text = [IO.File]::ReadAllText($listFile)
  $paths = @()
  foreach ($m in [regex]::Matches($text, "'((?:\\.|[^'\\])*)'")) {
    $paths += ($m.Groups[1].Value -replace '\\(.)', '$1')
  }
  return $paths
}

function Write-List([string[]]$paths) {
  New-Item -ItemType Directory -Force $ConfigDir | Out-Null
  $items = $paths | ForEach-Object { "  '" + ($_ -replace '\\', '\\' -replace "'", "\'") + "'" }
  $body = if ($items) { "{`n" + ($items -join ",`n") + "`n}" } else { "{`n`n}" }
  [IO.File]::WriteAllText($listFile, $body, $utf8)
}

function Test-Sf2Machine([string]$path) {
  (Test-Path -LiteralPath $path) -and ((Get-Content -LiteralPath $path -Raw) -match "\.amstradcpc\.(symbiface2\.|devices\.misc\.symbiface2')")
}

# Remove the board and its wrapper class from one machine file (keeps a .sf2bak copy)
function Remove-Sf2FromMachine([string]$path) {
  $lines = [Collections.Generic.List[string]](Get-Content -LiteralPath $path)
  $changed = $false
  $pattern = "^\s*class : '" + [regex]::Escape($device) + "',?\s*$"
  while ($true) {
    $i = -1
    for ($k = 0; $k -lt $lines.Count; $k++) {
      if ($lines[$k] -match $pattern) { $i = $k; break }
    }
    if ($i -lt 0) { break }
    $indent = ($lines[$i] -replace '^(\s*).*$', '$1').Length - 2
    $pad = ' ' * [Math]::Max($indent, 0)
    $start = $i; while ($start -gt 0 -and $lines[$start] -ne "$pad{") { $start-- }
    $end = $i; while ($end -lt $lines.Count - 1 -and $lines[$end] -notmatch "^$pad\},?\s*$") { $end++ }
    if ($lines[$start] -ne "$pad{" -or $lines[$end] -notmatch "^$pad\},?\s*$") { throw "Unexpected layout in $path" }
    $hadComma = $lines[$end].TrimEnd().EndsWith(',')
    $lines.RemoveRange($start, $end - $start + 1)
    # the entry before the removed one may now be the last: drop its comma
    if (-not $hadComma -and $start -gt 0 -and $lines[$start - 1] -eq "$pad},") { $lines[$start - 1] = "$pad}" }
    $changed = $true
  }
  # the wrapper class: the SmartWatch's if the machine still has one, else the 1MB expansion's, else
  # the M4's if it still has an M4 Board, else stock
  $all = $lines -join "`n"
  $to = if ($all -match "'rvm\.machine\.amstradcpc\.devices\.misc\.smartwatch'") { "'rvm.machine.amstradcpc.smartwatch." }
        elseif ($all -match "'rvm\.machine\.amstradcpc\.devices\.mem\.ram1mb'") { "'rvm.machine.amstradcpc.ram1mb." }
        elseif ($all -match "'rvm\.machine\.amstradcpc\.devices\.misc\.m4'") { "'rvm.machine.amstradcpc.m4." }
        else { "'rvm.machine.amstradcpc." }
  for ($k = 0; $k -lt $lines.Count; $k++) {
    if ($lines[$k] -match "'rvm\.machine\.amstradcpc\.symbiface2\.") {
      $lines[$k] = $lines[$k] -replace "'rvm\.machine\.amstradcpc\.symbiface2\.", $to
      $changed = $true
    }
  }
  if ($changed) {
    Copy-Item -LiteralPath $path -Destination "$path.sf2bak" -Force
    [IO.File]::WriteAllText($path, ($lines -join "`r`n") + "`r`n", $utf8)
    Write-Output "Removed the SYMBiFACE II from $path (copy kept as $path.sf2bak)"
  }
}

switch ($Action) {
  'register' {
    if (-not $MachineDir) { throw '-MachineDir is required' }
    $paths = Read-List
    $existing = $paths | Where-Object { Test-Sf2Machine $_ } | Select-Object -First 1
    if ($existing) { Write-Output "RVM already has a machine with the SYMBiFACE II: $existing"; return }
    New-Item -ItemType Directory -Force $MachineDir | Out-Null
    $machine = Join-Path $MachineDir 'Amstrad CPC 6128 SYMBiFACE II.rvm'
    if (-not (Test-Path -LiteralPath $machine)) {
      $rvm = @(
        '{',
        "  class : 'rvm.machine.amstradcpc.symbiface2.cpc6128',",
        '  devices : {',
        '    {',
        "      class : '$device',",
        '      mouse : true',
        '    }',
        '  }',
        '}')
      [IO.File]::WriteAllText($machine, ($rvm -join "`r`n") + "`r`n", $utf8)
    }
    if ($paths -notcontains $machine) { Write-List (@($paths) + $machine) }
    [IO.File]::WriteAllText($marker, $machine, $utf8)
    Write-Output "Added $machine to RVM's machine list"
  }
  'unregister' {
    $created = if (Test-Path $marker) { ([IO.File]::ReadAllText($marker)).Trim() } else { '' }
    $paths = Read-List
    $keep = @()
    foreach ($p in $paths) {
      if ($created -and $p -eq $created) {
        if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
        $dir = Split-Path -Parent $p
        if ((Test-Path -LiteralPath $dir) -and -not (Get-ChildItem -LiteralPath $dir -Force)) { Remove-Item -LiteralPath $dir }
        Write-Output "Removed $p from RVM's machine list"
        continue
      }
      if (Test-Sf2Machine $p) { Remove-Sf2FromMachine $p }
      $keep += $p
    }
    if ($keep.Count -ne $paths.Count) { Write-List $keep }
    if (Test-Path $marker) { Remove-Item $marker -Force }
  }
}
