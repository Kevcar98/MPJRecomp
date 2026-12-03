# Starts two copies of the recomp on this PC for an online game over the local route (NOTES > A' step 3): the host
# (instance 0, work folder $Work) and the guest (instance 1, work folder $Work2), each in its own window, no scripted
# input. Controllers: with -HostPad / -GuestPad each copy uses only its own pad (both can play at once); without them
# the pad drives the copy whose window has the focus (click or Alt+Tab), as the keyboard always does.
#
# In the game: host -> Online Match -> Create Room; guest -> pick a character the host does not use -> Online Match ->
# Join a Room -> the room; when both are in the room, the host walks to the balloon and presses A.
#
# The guest's work folder needs its own save whose player id differs from the host's (a copy of the host's save is
# refused as "the same player"; NOTES > part 2c). First use: -Setup creates $Work2 from $Work (layout, overrides,
# config, a copy of the save with a changed player id, gen\bin linked to the host's).
#
# Usage:  powershell -ExecutionPolicy Bypass -File tools\play_two.ps1 [-Setup] [-HostPad 360 -GuestPad one]
#                [-Dump <dump>] [-Work <work>] [-Work2 <work>2]
# -HostPad / -GuestPad: a device GUID as the game prints it at start ("nn::pad: connected ... GUID <guid>", run\console.txt),
# or 360 / one for an Xbox 360 / Xbox One controller (looked up in the last console.txt of the host copy).
param(
  [string]$Dump = '',
  [string]$Work = '',
  [string]$Work2 = '',
  [switch]$Setup,
  [string]$HostPad = '',
  [string]$GuestPad = '',
  [int]$GuestDelay = 5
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
if (-not $Work2) { $Work2 = $Work.TrimEnd('\') + '2' }
$exe = Join-Path $Work 'gen\bin\mpj.exe'
if (-not (Test-Path $exe)) { throw "no $exe - build the recomp first" }

if ($Setup) {
  if (-not (Test-Path (Join-Path $Work 'save\bqSaveData'))) { throw "no save in $Work\save - play once on the host copy first" }
  New-Item -ItemType Directory -Force (Join-Path $Work2 'gen'), (Join-Path $Work2 'run'), (Join-Path $Work2 'save') | Out-Null
  if (-not (Test-Path (Join-Path $Work2 'gen\bin'))) {
    New-Item -ItemType Junction -Path (Join-Path $Work2 'gen\bin') -Target (Join-Path $Work 'gen\bin') | Out-Null
  }
  if (Test-Path (Join-Path $Work 'config')) { Copy-Item (Join-Path $Work 'config') $Work2 -Recurse -Force }
  if (Test-Path (Join-Path $Work 'mpj.ini')) {          # the host's settings, the guest's own name
    $ini = (Get-Content (Join-Path $Work 'mpj.ini')) -replace '^nickname\s*=.*$', 'nickname = Guest'
    [System.IO.File]::WriteAllLines((Join-Path $Work2 'mpj.ini'), [string[]]$ini, (New-Object System.Text.UTF8Encoding $false))
  }
  # the guest's save: a copy of the host's with the player id's last byte changed everywhere it appears (the id is
  # the 16 bytes at bqSaveData +0x4f8, right after the account Uid)
  $id = ([System.IO.File]::ReadAllBytes((Join-Path $Work 'save\bqSaveData')))[0x4f8..0x507]
  foreach ($f in 'bqSaveData', 'bqSaveData2') {
    $src = Join-Path $Work "save\$f"
    if (-not (Test-Path $src)) { continue }
    $b = [System.IO.File]::ReadAllBytes($src)
    $n = 0
    for ($i = 0; $i -le $b.Length - 16; $i++) {
      $same = $true
      for ($k = 0; $k -lt 16; $k++) { if ($b[$i + $k] -ne $id[$k]) { $same = $false; break } }
      if ($same) { $b[$i + 15] = $b[$i + 15] -bxor 1; $n++ }
    }
    [System.IO.File]::WriteAllBytes((Join-Path $Work2 "save\$f"), $b)
    "guest save $f`: player id changed in $n place(s)"
  }
  "set up $Work2"
}

foreach ($w in $Work2) { if (-not (Test-Path (Join-Path $w 'gen\bin'))) { throw "$w is not set up - run with -Setup once" } }
# the guest uses the host's lifted code: same overrides and layout
Copy-Item (Join-Path $Work 'gen\overrides.txt'), (Join-Path $Work 'gen\hle_keys.txt') (Join-Path $Work2 'gen') -Force
Copy-Item (Join-Path $Work 'layout.txt') $Work2 -Force
if (Test-Path (Join-Path $Work 'layout.json')) { Copy-Item (Join-Path $Work 'layout.json') $Work2 -Force }

# a copy left from an earlier run keeps the logs open and makes a new one quit at once
Get-Process mpj -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500

function Resolve-Pad($p) {
  if (-not $p) { return '' }
  if ($p -match '^[0-9a-fA-F]{32}$') { return $p }
  $names = @{ '360' = 'Xbox 360 Controller'; 'one' = 'Xbox One Controller' }
  $name = $names[$p.ToLower()]
  if (-not $name) { throw "pad '$p': give a 32-digit GUID, 360 or one" }
  # "nn::pad: connected "<name>" (...) GUID <guid> -> ..." or, after a run with one pad per copy,
  # "nn::pad: ignored "<name>" <guid> (MPJ_PAD_ONLY = ...)": the first GUID after the name
  $logs = @((Join-Path $Work 'run\console.txt'), (Join-Path $Work2 'run\console.txt')) | Where-Object { Test-Path $_ }
  foreach ($log in $logs) {
    $m = Select-String -Path $log -Pattern ('nn::pad: (connected|ignored) "' + $name + '".*?\b([0-9a-f]{32})\b') | Select-Object -First 1
    if ($m) { return $m.Matches[0].Groups[2].Value }
  }
  throw "pad '$p': no '$name' in $($logs -join ', ') - start the game once with that controller plugged in, or give its GUID"
}
$hp = Resolve-Pad $HostPad; $gp = Resolve-Pad $GuestPad
if ($hp) { "host pad  $hp" }; if ($gp) { "guest pad $gp" }

function Start-Copy($inst, $work, $pad) {
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  # through cmd only to send the console output to <work>\run\console.txt (the game window opens as usual)
  $console = Join-Path $work 'run\console.txt'
  $psi.FileName = 'cmd.exe'
  $psi.Arguments = ('/c ""{0}" "{1}" "{2}" > "{3}" 2>&1"' -f $exe, ($Dump -replace '\\', '/'), ($work -replace '\\', '/'), $console)
  $psi.CreateNoWindow = $true
  $psi.WorkingDirectory = $Work                     # shared shader cache
  $psi.UseShellExecute = $false
  $psi.EnvironmentVariables['MPJ_NIFM_FAKE'] = '1'
  $psi.EnvironmentVariables['MPJ_PIA_LOCAL'] = '1'
  $psi.EnvironmentVariables['MPJ_NET_INSTANCE'] = "$inst"
  $psi.EnvironmentVariables['WT_SHOW'] = '1'
  if ($pad) { $psi.EnvironmentVariables['MPJ_PAD_ONLY'] = $pad }
  return [System.Diagnostics.Process]::Start($psi)
}
$h = Start-Copy 0 $Work $hp
"host  started (pid $($h.Id)), work $Work"
Start-Sleep -Seconds $GuestDelay
$g = Start-Copy 1 $Work2 $gp
"guest started (pid $($g.Id)), work $Work2"
"close both windows when done (or: taskkill /IM mpj.exe /F)"
