# Builds one self-contained folder to copy to another PC of yours for online play (docs/ONLINE_TWO_PCS.md):
#   <Out>\work\...            the built game (gen\bin without import libraries / tests), overrides, layout, config,
#                             mpj.ini (nickname -Nickname), a copy of the save with its own player id
#   <Out>\dump\               put your own dump here (exefs\, romfs\) - not copied by this script
#   <Out>\play_online.ps1     the launcher (from tools\)
#   <Out>\Play.bat            starts the game (asks nothing; edit it to add -Peer / -Pad)
#   <Out>\Firewall (run as admin).bat
#   <Out>\README.txt
# Personal use: your own PCs and your own dump only; never share the folder.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_portable.ps1 [-Out <folder>]  (default: MPJ_portable beside the work folder) [-Nickname Player2] [-Cache]
param(
  [string]$Work = '',
  [string]$Out = '',
  [string]$Nickname = 'Player2',
  [switch]$Cache
)
$ErrorActionPreference = 'Stop'
# this PC's paths when not given: MPJ_DUMP / MPJ_WORK, else mpj_paths.ini at the repo root (tools/localpaths.py)
function Get-MpjPath([string]$Key) {
  $v = [Environment]::GetEnvironmentVariable('MPJ_' + $Key.ToUpper())
  if ($v) { return $v }
  $ini = Join-Path (Split-Path -Parent (Split-Path -Parent $PSCommandPath)) 'mpj_paths.ini'
  if (Test-Path $ini) {
    foreach ($line in Get-Content $ini) { if ($line -match "^\s*$Key\s*=\s*(.+?)\s*$") { return $Matches[1] } }
  }
  throw "no -$Key given and none in MPJ_$($Key.ToUpper()) or mpj_paths.ini"
}
if (-not $Work) { $Work = Get-MpjPath work }
if (-not $Out) { $Out = Join-Path (Split-Path -Parent $Work.TrimEnd('\')) 'MPJ_portable' }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not (Test-Path (Join-Path $Work 'gen\bin\mpj.exe'))) { throw "no build in $Work\gen\bin" }
if (Test-Path (Join-Path $Out 'work\save')) { throw "$Out already has a save - remove the folder first (or give another -Out)" }

$w = Join-Path $Out 'work'
New-Item -ItemType Directory -Force (Join-Path $w 'gen\bin'), (Join-Path $w 'run'), (Join-Path $Out 'dump') | Out-Null

# the game: every DLL / exe the game loads, not the import libraries (*.dll.a), tests or debug text
Get-ChildItem (Join-Path $Work 'gen\bin') -File | Where-Object {
  ($_.Extension -eq '.dll' -or $_.Name -eq 'mpj.exe')
} | Copy-Item -Destination (Join-Path $w 'gen\bin')
Copy-Item (Join-Path $Work 'gen\overrides.txt'), (Join-Path $Work 'gen\hle_keys.txt') (Join-Path $w 'gen')
foreach ($f in 'layout.txt', 'layout.json') { if (Test-Path (Join-Path $Work $f)) { Copy-Item (Join-Path $Work $f) $w } }
if (Test-Path (Join-Path $Work 'config')) {
  Copy-Item (Join-Path $Work 'config') $w -Recurse
  # this PC's [players] lines reserve slots for this PC's pads (by GUID); on another PC its pad would land after them
  # (e.g. player 3) and the game reads player 1: every slot back to auto there
  $ci = Join-Path $w 'config\controllers.ini'
  if (Test-Path $ci) {
    $t = (Get-Content $ci) -replace '^(player[1-8])\s*=.*$', '$1 = auto'
    [System.IO.File]::WriteAllLines($ci, [string[]]$t, (New-Object System.Text.UTF8Encoding $false))
  }
}
if (Test-Path (Join-Path $Work 'mpj.ini')) {
  $ini = (Get-Content (Join-Path $Work 'mpj.ini')) -replace '^nickname\s*=.*$', "nickname = $Nickname"
  [System.IO.File]::WriteAllLines((Join-Path $w 'mpj.ini'), [string[]]$ini, (New-Object System.Text.UTF8Encoding $false))
}
if ($Cache -and (Test-Path (Join-Path $Work 'cache'))) { Copy-Item (Join-Path $Work 'cache') $w -Recurse }

# the save: a copy with its own player id (a copied save would be "the same player" and the host refuses the guest)
if (Test-Path (Join-Path $Work 'save\bqSaveData')) {
  New-Item -ItemType Directory -Force (Join-Path $w 'save') | Out-Null
  $id = ([System.IO.File]::ReadAllBytes((Join-Path $Work 'save\bqSaveData')))[0x4f8..0x507]
  $new = [byte[]]$id.Clone(); $new[15] = $new[15] -bxor (Get-Random -Minimum 1 -Maximum 256)
  foreach ($f in 'bqSaveData', 'bqSaveData2') {
    $src = Join-Path $Work "save\$f"
    if (-not (Test-Path $src)) { continue }
    $b = [System.IO.File]::ReadAllBytes($src); $n = 0
    for ($i = 0; $i -le $b.Length - 16; $i++) {
      $same = $true
      for ($k = 0; $k -lt 16; $k++) { if ($b[$i + $k] -ne $id[$k]) { $same = $false; break } }
      if ($same) { for ($k = 0; $k -lt 16; $k++) { $b[$i + $k] = $new[$k] }; $n++ }
    }
    [System.IO.File]::WriteAllBytes((Join-Path $w "save\$f"), $b)
    "save $f`: own player id ($n place(s))"
  }
}

Copy-Item (Join-Path $here 'play_online.ps1') $Out
Set-Content -Encoding ascii (Join-Path $Out 'Play.bat') @'
@echo off
rem Starts the game for online play. Add -Peer <other PC's ZeroTier/Radmin address> and/or -Pad 360 / -Pad one.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0play_online.ps1" -Dump "%~dp0dump" -Work "%~dp0work"
pause
'@
Set-Content -Encoding ascii (Join-Path $Out 'Firewall (run as admin).bat') @'
@echo off
rem Once per PC, as administrator: lets the game receive UDP (link 47100..47107, game 12345).
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0play_online.ps1" -Firewall -Work "%~dp0work"
pause
'@
Set-Content -Encoding ascii (Join-Path $Out 'README.txt') @"
MPJ recomp - online play with another PC (personal use, your own dump only; never share this folder)

1. Put your own dump into the dump folder:  dump\exefs\...  and  dump\romfs\...
2. Once: right-click "Firewall (run as admin).bat" -> Run as administrator.
3. Install if missing: Microsoft Visual C++ Redistributable 2015-2022 (x64).
   Windows "N" editions only: the Media Feature Pack.
4. Start Play.bat. Same home network: nothing else. ZeroTier / Radmin VPN: edit Play.bat and add
   -Peer <the other PC's address there> to the powershell line. A controller of your choice: add -Pad 360 or -Pad one.
5. In the game: one PC creates the room (Online Match -> Create Room), the other joins it (Join a Room) with a
   different character; when both are in the room, the host walks to the balloon and presses A.
Logs: work\run (ldn.log: "link: JOIN" on the host, "link: WELCOME" on the guest).
Nickname: work\mpj.ini, line nickname = ...
"@
"portable folder: $Out"
"size: {0:N0} MB" -f ((Get-ChildItem $Out -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
