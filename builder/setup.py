"""Builds the recomp on the player's PC from the player's own copy of the game.

    MPJRecomp.exe --prepare --game <dump> [--data <data>] [--keep] [--jobs N]

<dump>: the game, extracted (exefs\\ and romfs\\), version 2.2.0. <data>: where the build goes (<data>\\work); default
the recompdata folder beside MPJRecomp.exe. Prints one line per event for the launcher:
    progress <0..1> <text>           (`progress 1 Already built`: this release already built from this copy)
    wrong-input game <reason>        (exit 1: this copy cannot be used)
    error <text>                     (exit 1: the build failed)
and writes <data>\\work\\gen\\bin\\.built last (the launcher's `done` file; it holds the build stamp: release, copy, options). Nothing is written outside <data>; nothing is
downloaded; the game's files are only read.

Layout of the release folder (tools\\make_release.ps1):
    MPJRecomp.exe                 --prepare: runs toolchain\\llvm-mingw\\python\\bin\\python.exe -I builder\\setup.py ...
    builder\\setup.py             this file
    builder\\translation\\        the translator (loader, analysis, lifter)
    builder\\system\\include\\    headers for the generated C;  builder\\system\\hle\\  overrides.txt, lookups.txt
    runtime\\                     mpj.exe, mpjrt.dll, libmpjrt.dll.a, the graphics / input / audio DLLs, SDL3, glslang
    toolchain\\llvm-mingw\\       clang + lld (x86_64), and the Python this runs on;  toolchain\\ninja.exe
    VERSION                       the release version (make_release.ps1), part of the build stamp
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RELEASE = os.path.dirname(HERE)
RUNTIME = os.path.join(RELEASE, "runtime")
TOOLCHAIN = os.path.join(RELEASE, "toolchain")
CLANG = os.path.join(TOOLCHAIN, "llvm-mingw", "bin", "clang.exe")
NINJA = os.path.join(TOOLCHAIN, "ninja.exe")
VERSION_FILE = os.path.join(RELEASE, "VERSION")
NEED_FREE = 3 << 30                                     # generated C + objects + DLLs at the peak, with room to spare
sys.path.insert(0, HERE)


def say(*parts):
    print(" ".join(str(p) for p in parts), flush=True)


def progress(f, text):
    say("progress", "%.3f" % max(0.0, min(1.0, f)), text)


def fail(text):
    say("error", text)
    sys.exit(1)


def run_step(module, args, lo, hi, text, keep=()):
    """python -I -m <module> <args> on this Python, with this folder on sys.path; lines matching keep are passed on as
    progress text."""
    progress(lo, text)
    code = ("import runpy, sys; sys.path.insert(0, %r); sys.argv = [%r] + %r; "
            "runpy.run_module(%r, run_name='__main__', alter_sys=True)" % (HERE, module, list(args), module))
    env = dict(os.environ, MPJ_CLANG=CLANG, MPJ_RUNTIME=RUNTIME)
    env["PATH"] = os.path.join(TOOLCHAIN, "llvm-mingw", "bin") + os.pathsep + env.get("PATH", "")
    p = subprocess.Popen([sys.executable, "-I", "-c", code], cwd=HERE, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    tail = []
    for line in p.stdout:
        line = line.rstrip()
        tail = (tail + [line])[-20:]
        if any(k in line for k in keep):
            progress(lo, line.strip()[:200])
    if p.wait():
        for t in tail:
            say("log", t)
        fail("%s failed (exit %d)" % (text, p.returncode))
    progress(hi, text + ": done")


def check_game(game):
    """The copy: extracted exefs\\ and romfs\\, version 2.2.0, complete (the loader's own checks)."""
    for d in ("exefs", "romfs"):
        if not os.path.isdir(os.path.join(game, d)):
            say("wrong-input", "game", "no %s folder: give the extracted game (exefs and romfs folders)" % d)
            sys.exit(1)
    if not os.path.isfile(os.path.join(game, "exefs", "main")):
        say("wrong-input", "game", "exefs has no main: give the extracted game, with update 2.2.0 applied")
        sys.exit(1)
    from translation.loader import pipeline
    try:
        pipeline.load_all(game)
    except pipeline.LoadError as e:
        say("wrong-input", "game", "this copy cannot be used: %s (version 2.2.0 needed)" % e)
        sys.exit(1)


def set_ini_dump(work, game):
    """<work>\\mpj.ini: `dump = <game>` (so mpj.exe needs no arguments); other lines kept."""
    path = os.path.join(work, "mpj.ini")
    lines = []
    if os.path.exists(path):
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = [l for l in f.read().splitlines() if not re.match(r"\s*dump\s*=", l)]
    lines.append("dump = %s" % game)
    with open(path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write("\n".join(lines) + "\n")


def build_stamp(keep):
    """What a build is made from: this release, the copy (its main's build id), the options. A build with the
    same stamp is not made again (every new release runs the launcher's prepare step)."""
    from translation.loader import pipeline
    version = "dev"
    if os.path.isfile(VERSION_FILE):
        with open(VERSION_FILE, encoding="utf-8") as f:
            version = f.read().strip() or "dev"
    # the copy's folder is not part of it: the same build id builds the same game (the game still reads romfs from the
    # folder at run time: mpj.ini's dump line is set on every run)
    return ["release %s" % version, "main %s" % pipeline.EXPECTED_MAIN_BUILD_ID, "keep %d" % bool(keep)]


def read_stamp(done):
    """The stamp lines of an earlier build's .built (None: no finished build)."""
    try:
        with open(done, encoding="utf-8", errors="replace") as f:
            return [l for l in f.read().splitlines() if l and not l.startswith("built ")]
    except OSError:
        return None


def time_left(done, total, elapsed):
    """The compile's time left: the files still to go at the pace so far, plus the last steps (linking the big module
    DLLs, ~3 min after 14 min of files in the 2026-12-03 build here) as a quarter of the time so far. Checked against
    that build's log: 1 to 4 min over all the way (the first files are the slowest), never under."""
    if done < 20 or elapsed < 20:
        return "working out the time left"
    left = elapsed / done * (total - done) + 0.25 * elapsed
    if done >= total - 5:                                 # the links themselves: no pace to go by
        return "linking, a few minutes"
    if left < 60:
        return "under a minute left"
    return "about %d min left" % round(left / 60)


def ninja(gen, jobs, lo, hi):
    progress(lo, "compiling the translated code (the longest part)")
    p = subprocess.Popen([NINJA, "-C", gen, "-k", "0", "-j", str(jobs)], stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    tail, last, t0 = [], -1.0, time.time()
    for line in p.stdout:
        line = line.rstrip()
        tail = (tail + [line])[-30:]
        m = re.match(r"\[(\d+)/(\d+)\]", line)
        if m and int(m.group(2)):
            f = int(m.group(1)) / int(m.group(2))
            if f - last >= 0.005:                          # every half percent
                last = f
                progress(lo + (hi - lo) * f, "compiling %s of %s (%s)" % (m.group(1), m.group(2),
                                                                         time_left(int(m.group(1)), int(m.group(2)), time.time() - t0)))
    if p.wait():
        for t in tail:
            say("log", t)
        fail("compiling failed (ninja exit %d)" % p.returncode)
    progress(hi, "compiled")


def main():
    ap = argparse.ArgumentParser(description="Build the recomp from your own copy of the game.")
    ap.add_argument("--game", required=True, help="the extracted game (exefs and romfs folders), v2.2.0")
    ap.add_argument("--data", help="where the build goes (<data>\\work); default recompdata "
                    "beside MPJRecomp.exe")
    ap.add_argument("--keep", action="store_true", help="keep the generated C and objects (faster rebuilds, +2 GB)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    data = a.data or os.path.join(RELEASE, "recompdata")
    game, data = os.path.abspath(a.game), os.path.abspath(data)
    work = os.path.join(data, "work")
    gen, binr = os.path.join(work, "gen"), os.path.join(work, "gen", "bin")
    done = os.path.join(binr, ".built")

    progress(0.0, "checking the game")
    for f in (CLANG, NINJA, os.path.join(RUNTIME, "mpj.exe"), os.path.join(RUNTIME, "libmpjrt.dll.a")):
        if not os.path.isfile(f):
            fail("this release is incomplete: %s is missing" % f)
    check_game(game)
    stamp = build_stamp(a.keep)
    if read_stamp(done) == stamp and os.path.isfile(os.path.join(binr, "mpj.exe")):
        set_ini_dump(work, game)                          # the copy may have moved
        progress(1.0, "Already built")
        return
    os.makedirs(binr, exist_ok=True)
    if os.path.exists(done):
        os.remove(done)                                   # rebuilding: not done until this run finishes
    free = shutil.disk_usage(work).free
    if free < NEED_FREE:
        fail("not enough free space on %s: %.1f GB free, %.1f GB needed" % (work[:3], free / 2**30, NEED_FREE / 2**30))

    args = ["--dump", game, "--work", work]
    run_step("translation.loader", args, 0.01, 0.03, "reading the game's modules", keep=("wrote",))
    run_step("translation.analysis", args, 0.03, 0.06, "finding the game's functions")
    run_step("translation.lifter", ["emit"] + args, 0.06, 0.14, "translating to C", keep=("emitted", "resolved"))

    progress(0.14, "copying the runtime")
    for n in os.listdir(RUNTIME):
        if n.lower().endswith((".dll", ".exe")):
            shutil.copy2(os.path.join(RUNTIME, n), os.path.join(binr, n))
    ninja(gen, a.jobs, 0.15, 0.95)

    progress(0.96, "finishing")
    set_ini_dump(work, game)
    if not a.keep:                                        # what the game does not need to run: the C, objects, ELFs
        for n in os.listdir(gen):
            p = os.path.join(gen, n)
            if os.path.isdir(p) and n != "bin":
                shutil.rmtree(p, ignore_errors=True)
        for n in os.listdir(binr):
            if n.endswith(".dll.a"):
                os.remove(os.path.join(binr, n))
        shutil.rmtree(os.path.join(work, "elf"), ignore_errors=True)
    with open(done, "w", encoding="utf-8") as f:
        f.write("".join("%s\n" % l for l in stamp) + "built %s\n" % time.strftime("%Y-%m-%d %H:%M"))
    progress(1.0, "done")


if __name__ == "__main__":
    main()
