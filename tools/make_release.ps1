# Assembles the release folder (what the release zip holds). MPJRecomp.exe is the one
# program: `--prepare` builds the game from the player's copy (the launcher's prepare step), plain it plays.
# No game code or data in it: the player builds the recomp from their own copy (builder\setup.py).
#
#   powershell -ExecutionPolicy Bypass -File tools\make_release.ps1 [-Out <folder>] [-Zip]
#
# Needs this PC's build of the runtime first (cmake --build <work>\build\system: mpj.exe, mpjrt.dll and the graphics /
# input / audio DLLs in <work>\gen\bin). Paths from mpj_paths.ini (work, tools) unless given.
param(
  [string]$Work = '',
  [string]$Tools = '',
  [string]$Out = '',
  [string]$Version = '0.1.2',
  [switch]$Zip
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
function Get-MpjPath([string]$Key) {
  $v = [Environment]::GetEnvironmentVariable('MPJ_' + $Key.ToUpper())
  if ($v) { return $v }
  $ini = Join-Path $repo 'mpj_paths.ini'
  if (Test-Path $ini) {
    foreach ($line in Get-Content $ini) { if ($line -match "^\s*$Key\s*=\s*(.+?)\s*$") { return $Matches[1] } }
  }
  throw "no -$Key given and none in MPJ_$($Key.ToUpper()) or mpj_paths.ini"
}
if (-not $Work) { $Work = Get-MpjPath work }
if (-not $Tools) { $Tools = Get-MpjPath tools }
if (-not $Out) { $Out = Join-Path (Split-Path -Parent $Work.TrimEnd('\')) "MPJRecomp-v$Version-Windows-x64" }
if (Test-Path $Out) { throw "$Out exists - give another -Out or remove it first" }
$llvm = Join-Path $Tools 'llvm-mingw'
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $ninja) {
  foreach ($p in ((Get-MpjPath path) -split ';')) { if (Test-Path (Join-Path $p 'ninja.exe')) { $ninja = Join-Path $p 'ninja.exe' } }
}
if (-not $ninja) { throw 'ninja.exe not found (PATH or path in mpj_paths.ini)' }

function Copy-Tree([string]$From, [string]$To, [string[]]$Skip = @()) {
  New-Item -ItemType Directory -Force $To | Out-Null
  & robocopy $From $To /E /NFL /NDL /NJH /NJS /NP /XD __pycache__ /XF $Skip | Out-Null
  if ($LASTEXITCODE -ge 8) { throw "robocopy $From -> $To failed ($LASTEXITCODE)" }
}

# 1. the builder: setup.py, the translator, the headers and the override list the generated C needs
$b = Join-Path $Out 'builder'
New-Item -ItemType Directory -Force $b | Out-Null
Copy-Item (Join-Path $repo 'builder\setup.py') $b
Copy-Tree (Join-Path $repo 'translation') (Join-Path $b 'translation')
Copy-Tree (Join-Path $repo 'system\include') (Join-Path $b 'system\include')
New-Item -ItemType Directory -Force (Join-Path $b 'system\hle') | Out-Null
Copy-Item (Join-Path $repo 'system\hle\overrides.txt'), (Join-Path $repo 'system\hle\lookups.txt') (Join-Path $b 'system\hle')

# 2. the runtime, built from our code (+ SDL3, glslang)
$rt = Join-Path $Out 'runtime'
New-Item -ItemType Directory -Force $rt | Out-Null
$sys = Join-Path $Work 'build\system'
Copy-Item (Join-Path $sys 'mpj.exe'), (Join-Path $sys 'mpjrt.dll'), (Join-Path $sys 'libmpjrt.dll.a') $rt
foreach ($n in 'mpjgfx.dll', 'mpjinput.dll', 'mpjaudio.dll', 'wt_glslang.dll', 'SDL3.dll') {
  Copy-Item (Join-Path $Work "gen\bin\$n") $rt
}
# wt_glslang.dll must hold glslang itself (built from source, graphics/CMakeLists.txt): the SDK's glslang.dll would need
# the Visual C++ runtime, which players cannot be asked to install
$imports = & (Join-Path $Tools 'llvm-mingw\bin\llvm-objdump.exe') -p (Join-Path $rt 'wt_glslang.dll') | Select-String -CaseSensitive 'DLL Name: '
if ($imports -match 'DLL Name: glslang') { throw 'wt_glslang.dll still imports glslang.dll: build glslang 16.2.0 into <tools>\glslang-16.2.0 first' }
$lic = Join-Path $Out 'licenses'
New-Item -ItemType Directory -Force $lic | Out-Null
$gl = Join-Path $Tools '_download_glslang\src\glslang-16.2.0\LICENSE.txt'
if (Test-Path $gl) { Copy-Item $gl (Join-Path $lic 'glslang-LICENSE.txt') } else { throw "glslang's LICENSE.txt not found at $gl" }

# 3. the toolchain: llvm-mingw for x86_64 only (no other targets, debugger, language server), its Python; ninja
$tc = Join-Path $Out 'toolchain'
$skip = @('liblldb.dll', 'lldb*.exe', 'clangd.exe', 'clang-tidy.exe', '*widl.exe', 'aarch64-*', 'armv7-*', 'i686-*',
          'arm64ec-*', '*uwp*', 'libclang_rt.asan*')
Copy-Tree (Join-Path $llvm 'bin') (Join-Path $tc 'llvm-mingw\bin') $skip
foreach ($d in 'include', 'lib', 'x86_64-w64-mingw32', 'python') { Copy-Tree (Join-Path $llvm $d) (Join-Path $tc "llvm-mingw\$d") }
Get-ChildItem $llvm -File | Where-Object { $_.Name -match 'LICENSE|README' } | Copy-Item -Destination (Join-Path $tc 'llvm-mingw')
Copy-Item $ninja $tc
# ninja is Apache-2.0: the licence text (the same text heads LLVM's LICENSE.TXT, before the LLVM exceptions)
$apache = (Get-Content (Join-Path $llvm 'LICENSE.TXT'))[4..205]
Set-Content -Encoding ascii (Join-Path $lic 'ninja-LICENSE.txt') (@('Ninja (https://github.com/ninja-build/ninja) is licensed under the Apache License, Version 2.0:', '') + $apache)

# 4. MPJRecomp.exe, built here with the same toolchain (a window program: no console); the
#    version (part of the build stamp: a new release builds again, the same one says "Already built")
$res = Join-Path ([IO.Path]::GetTempPath()) "mpj_recomp_res_$PID.o"
& (Join-Path $llvm 'bin\llvm-windres.exe') -I (Join-Path $repo 'builder') (Join-Path $repo 'builder\mpj_recomp.rc') -O coff -o $res
if ($LASTEXITCODE) { throw 'MPJRecomp.exe resources did not build' }
& (Join-Path $llvm 'bin\clang.exe') -O2 -municode -mwindows -o (Join-Path $Out 'MPJRecomp.exe') (Join-Path $repo 'builder\mpj_recomp.c') `
  (Join-Path $repo 'builder\launcher_settings.c') (Join-Path $repo 'builder\launcher_update.c') `
  (Join-Path $repo 'builder\launcher_ui.c') (Join-Path $repo 'builder\launcher_logs.c') $res `
  -lcomctl32 -lole32 -luuid -lwinhttp -lbcrypt -lshell32 -luxtheme -ldwmapi -lgdiplus
$rc = $LASTEXITCODE
Remove-Item $res -ErrorAction SilentlyContinue
if ($rc) { throw 'MPJRecomp.exe did not build' }
Set-Content -Encoding ascii -NoNewline -Path (Join-Path $Out 'VERSION') -Value $Version   # named: positional wrote nothing here

Copy-Item (Join-Path $repo 'LICENSE'), (Join-Path $repo 'THIRD_PARTY.md') $Out
$mb = (Get-ChildItem $Out -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
"release folder $Out ({0:N0} MB)" -f $mb
if ($Zip) {
  $z = "$Out.zip"
  if (Test-Path $z) { throw "$z exists - remove it first" }
  # Windows' own tar (bsdtar): zip entries with / (Windows PowerShell's Compress-Archive writes \, which other unzip
  # tools take as part of the name)
  Push-Location $Out
  try { & "$env:SystemRoot\System32\tar.exe" -a -c -f $z * } finally { Pop-Location }
  if ($LASTEXITCODE) { throw "tar failed ($LASTEXITCODE)" }
  "zip $z ({0:N0} MB)" -f ((Get-Item $z).Length / 1MB)
}
