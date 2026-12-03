# Starts this PC's copy of the recomp for online play with another PC over the local route (NOTES > A' step 4):
# one copy per PC, both as instance 0. Who creates the room and who joins is chosen in the game's menus; -Peer helps
# the guest find the host on a virtual LAN (ZeroTier, Radmin VPN), where the LAN broadcast may not get through.
#
#   powershell -ExecutionPolicy Bypass -File tools\play_online.ps1                       # LAN: nothing else needed
#   powershell -ExecutionPolicy Bypass -File tools\play_online.ps1 -Peer 10.x.x.x  # the other PC's ZeroTier / Radmin IP
#   powershell -ExecutionPolicy Bypass -File tools\play_online.ps1 -Pad 360               # this copy uses only that pad
#
# Once per PC (as administrator): -Firewall adds a Windows Firewall rule that lets mpj.exe receive UDP (the link on
# 47100..47107, the game on 12345 and up). Without it Windows asks the first time; answer Allow for the networks used.
#
# The two PCs must be two different players: each its own save (a copied save has the same player id and the host
# refuses the guest; -NewPlayerId changes this PC's id, keeping a backup) and different characters.
param(
  [string]$Dump = '',
  [string]$Work = '',
  [string]$Peer = '',
  [string]$Pad = '',
  [switch]$Firewall,
  [switch]$NewPlayerId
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
if (-not $Dump) { $Dump = Get-MpjPath dump }
if (-not $Work) { $Work = Get-MpjPath work }
$exe = Join-Path $Work 'gen\bin\mpj.exe'
if (-not (Test-Path $exe)) { throw "no $exe - build the recomp first (or give -Work)" }

if ($Firewall) {
  $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
  if (-not $admin) { throw "-Firewall needs an administrator PowerShell" }
  Get-NetFirewallRule -DisplayName 'MPJ recomp online (UDP in)' -ErrorAction SilentlyContinue | Remove-NetFirewallRule
  New-NetFirewallRule -DisplayName 'MPJ recomp online (UDP in)' -Direction Inbound -Program $exe -Protocol UDP -Action Allow -Profile Any | Out-Null
  "firewall: inbound UDP allowed for $exe"
  return
}

if ($NewPlayerId) {
  $save = Join-Path $Work 'save'
  $bak = Join-Path $Work ('save_backup_' + (Get-Date -Format 'yyyyMMdd_HHmmss'))
  Copy-Item $save $bak -Recurse
  $id = ([System.IO.File]::ReadAllBytes((Join-Path $save 'bqSaveData')))[0x4f8..0x507]
  $new = [byte[]]$id.Clone(); $new[15] = $new[15] -bxor (Get-Random -Minimum 1 -Maximum 256)
  foreach ($f in 'bqSaveData', 'bqSaveData2') {
    $p = Join-Path $save $f
    if (-not (Test-Path $p)) { continue }
    $b = [System.IO.File]::ReadAllBytes($p); $n = 0
    for ($i = 0; $i -le $b.Length - 16; $i++) {
      $same = $true
      for ($k = 0; $k -lt 16; $k++) { if ($b[$i + $k] -ne $id[$k]) { $same = $false; break } }
      if ($same) { for ($k = 0; $k -lt 16; $k++) { $b[$i + $k] = $new[$k] }; $n++ }
    }
    [System.IO.File]::WriteAllBytes($p, $b)
    "save $f`: player id changed in $n place(s)"
  }
  "backup of the old save: $bak"
  return
}

function Resolve-Pad($p) {
  if (-not $p) { return '' }
  if ($p -match '^[0-9a-fA-F]{32}$') { return $p }
  $names = @{ '360' = 'Xbox 360 Controller'; 'one' = 'Xbox One Controller' }
  $name = $names[$p.ToLower()]
  if (-not $name) { throw "pad '$p': give a 32-digit GUID, 360 or one" }
  $log = Join-Path $Work 'run\console.txt'
  if (Test-Path $log) {
    $m = Select-String -Path $log -Pattern ('nn::pad: (connected|ignored) "' + $name + '".*?\b([0-9a-f]{32})\b') | Select-Object -First 1
    if ($m) { return $m.Matches[0].Groups[2].Value }
  }
  throw "pad '$p': no '$name' in $log - start the game once with that controller plugged in, or give its GUID"
}
$padGuid = Resolve-Pad $Pad

Get-Process mpj -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500
$psi = New-Object System.Diagnostics.ProcessStartInfo
$console = Join-Path $Work 'run\console.txt'
New-Item -ItemType Directory -Force (Join-Path $Work 'run') | Out-Null
$psi.FileName = 'cmd.exe'
$psi.Arguments = ('/c ""{0}" "{1}" "{2}" > "{3}" 2>&1"' -f $exe, ($Dump -replace '\\', '/'), ($Work -replace '\\', '/'), $console)
$psi.CreateNoWindow = $true
$psi.WorkingDirectory = $Work
$psi.UseShellExecute = $false
$psi.EnvironmentVariables['MPJ_NIFM_FAKE'] = '1'
$psi.EnvironmentVariables['MPJ_PIA_LOCAL'] = '1'
# MPJ_NET_INSTANCE stays unset: instance 0, and the pads are not tied to the window focus (that is for two copies on one PC)
$psi.EnvironmentVariables['WT_SHOW'] = '1'
if ($Peer) { $psi.EnvironmentVariables['MPJ_LDN_PEERS'] = $Peer }
if ($padGuid) { $psi.EnvironmentVariables['MPJ_PAD_ONLY'] = $padGuid }
$p = [System.Diagnostics.Process]::Start($psi)
"started (pid $($p.Id)), work $Work" + $(if ($Peer) { ", peer $Peer" } else { '' }) + $(if ($padGuid) { ", pad $padGuid" } else { '' })
"logs: $Work\run (ldn.log shows the link: 'link: JOIN ...' on the host, 'link: WELCOME ...' on the guest)"
