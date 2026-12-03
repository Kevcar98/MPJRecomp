"""This PC's own paths for the build and the dev tools: the game dump, the work folder, the tools folder (llvm-mingw,
SDL3, venv). Read from the environment (MPJ_DUMP, MPJ_WORK, MPJ_TOOLS) or else from mpj_paths.ini at the repo root
(untracked, one per PC):

    [paths]
    dump = <folder with exefs\\ and romfs\\>
    work = <work folder>
    tools = <folder with llvm-mingw\\, SDL3\\, venv\\>

No path is built into the code; a value nobody set is None (callers then ask for it)."""
import configparser
import os
import shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INI = os.path.join(ROOT, "mpj_paths.ini")
_ini = None


def get(key):
    v = os.environ.get("MPJ_" + key.upper())
    if v:
        return v
    global _ini
    if _ini is None:
        _ini = configparser.ConfigParser()
        _ini.read(INI, encoding="utf-8")
    v = _ini.get("paths", key, fallback="").strip()
    return v or None


def dump():
    return get("dump")


def work():
    return get("work")


def tools():
    return get("tools")


def clang():
    """MPJ_CLANG, else llvm-mingw in the tools folder, else clang on PATH."""
    c = os.environ.get("MPJ_CLANG")
    if c:
        return c
    t = tools()
    if t and os.path.exists(os.path.join(t, "llvm-mingw", "bin", "clang.exe")):
        return os.path.join(t, "llvm-mingw", "bin", "clang.exe")
    return shutil.which("clang") or "clang"


def add_args(ap, dump_=True, work_=True):
    """--dump / --work with this PC's paths as defaults; required when there are none."""
    if dump_:
        d = dump()
        ap.add_argument("--dump", default=d, required=d is None, help="the game dump (exefs\\ and romfs\\)")
    if work_:
        w = work()
        ap.add_argument("--work", default=w, required=w is None, help="the work folder")
