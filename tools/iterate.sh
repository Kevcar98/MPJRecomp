# emit (only if overrides/lifter changed) + build runtime + build modules + boot; prints the tail of the report
# Paths: MPJ_DUMP / MPJ_WORK / MPJ_TOOLS, else mpj_paths.ini at the repo root (dump, work, tools, path).
set -e
cd "$(dirname "$0")/.."
ini() { sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" mpj_paths.ini 2>/dev/null | tr -d '\r' | head -1; }
DUMP=$(cygpath -m "${MPJ_DUMP:-$(ini dump)}"); WORK=$(cygpath -m "${MPJ_WORK:-$(ini work)}"); TOOLS=$(cygpath -m "${MPJ_TOOLS:-$(ini tools)}")
[ -n "$DUMP" ] && [ -n "$WORK" ] || { echo "set dump and work in mpj_paths.ini (or MPJ_DUMP / MPJ_WORK)"; exit 1; }
EXTRA=$(ini path); [ -n "$EXTRA" ] && PATH="$(cygpath -u -p "$EXTRA"):$PATH"
PY="$TOOLS/venv/Scripts/python.exe"; [ -x "$PY" ] || PY=python
if [ "$1" = "emit" ]; then "$PY" -m translation.lifter emit --dump "$DUMP" --work "$WORK" 2>&1 | grep -E "emitted|Error|Traceback"; fi
if ! cmake --build "$WORK"/build/system > /tmp/mpj_cmake.txt 2>&1; then grep -E "error|FAILED" /tmp/mpj_cmake.txt | grep -v LNK4217 | head -20; echo "BUILD FAILED"; exit 1; fi
# the runtime by content, not by date (a manual copy into gen/bin once made ninja's copy rule skip newer builds)
cmake -E copy_if_different "$WORK"/build/system/mpjrt.dll "$WORK"/build/system/mpj.exe "$WORK"/gen/bin/
# a ninja failure must stop the loop (once, a folder in gen/ that was no module made every build fail unnoticed)
if ! ninja -C "$WORK"/gen > /tmp/mpj_ninja.txt 2>&1; then grep -E "error|FAILED" /tmp/mpj_ninja.txt | head -20; echo "NINJA FAILED"; exit 1; fi
tail -1 /tmp/mpj_ninja.txt
cd "$WORK" && rm -f run/*.log
set +e
# automated runs keep their window off-screen and out of the taskbar (graphics/wt/display.c); a manual mpj.exe shows it
WT_SHOW=${WT_SHOW:-0} timeout ${MPJ_TIMEOUT:-300} ./gen/bin/mpj.exe "$DUMP" "$WORK" > run/console.txt 2>&1
echo "exit $?"
grep -v "^  x" run/console.txt | sed -n '/^FATAL/,$p;/^boot: main thread finished/p' | head -30
echo "--- imports (last 15 of $(wc -l < run/imports.log))"; tail -15 run/imports.log
echo "--- svc"; grep "first svc" run/svc.log | tail -8
