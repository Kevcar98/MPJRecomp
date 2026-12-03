"""Keys for the game's own functions and data in the source (translation/lifter/hlekeys.py). Developer tool: reads the
owner's own dump and prints or writes only keys (hashes), never the game's bytes, names or addresses.

  python tools/hle_keys.py key main+0x<offset>      the key of a function (or a place in one) of main
  python tools/hle_keys.py key 0x<guest address>    the key of a guest address (function or data)
  python tools/hle_keys.py key _ZN2bq...            the h: key of a symbol name
  python tools/hle_keys.py convert FILE...          rewrite: game addresses and the game's own mangled names -> keys
  python tools/hle_keys.py check                    the tree holds no game address or game name; every key resolves

Game names here: mangled names of the game (bq::) and its engine (bex::). The console's SDK (nn::, its Pia and movie
libraries) and the C / C++ runtime keep their names: public interfaces every Switch emulator names.
Defaults for --dump / --work: this PC's paths (tools/localpaths.py, mpj_paths.ini)."""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
from translation.loader import module as module_mod  # noqa: E402
from translation.lifter import hlekeys  # noqa: E402
from tools import localpaths  # noqa: E402

MAIN_BASE = 0x7100000000
KEYS_TXT = os.path.join(ROOT, "system", "hle", "lookups.txt")
GAME_NAME = re.compile(r"_ZN?K?[0-9]*(?:N|K)*[0-9]*(?:2bq|3bex)[0-9][0-9A-Za-z_]*|_ZN[0-9A-Za-z_]*(?:2bq|3bex)[0-9][0-9A-Za-z_]*")
MAIN_OFF = re.compile(r"main\+0x([0-9a-fA-F]+)")
GUEST = re.compile(r"0x(71[0-9a-fA-F]{8})(?![0-9a-fA-F])(ull|ULL)?")
SKIP_DIRS = ("graphics/wt/", "input/wt/")             # upstream (Witch Time), as it ships
SKIP_FILES = ("NOTES.md", "CLAUDE.md", "tools/hle_keys.py", "translation/lifter/hlekeys.py")


class Keys:
    def __init__(self, dump, work):
        self.m = module_mod.load_nso(os.path.join(dump, "exefs", "main"), "main")
        self.r = hlekeys.Resolver(self.m, work)
        self.text_end = self.m.segments[0][1] + self.m.segments[0][2]
        self.cache = {}

    def of_offset(self, off):
        if off not in self.cache:
            if off < self.text_end and self.r.entry_containing(off):
                k = self.r.func_key(off)
            else:
                k = self.r.data_key(off)
            assert self.r.resolve(k)[0] == off, (hex(off), k)
            self.cache[off] = k
        return self.cache[off]


def is_game_name(s):
    return bool(GAME_NAME.fullmatch(s))


def convert_text(t, K, used):
    def main_off(mo):
        k = K.of_offset(int(mo.group(1), 16))
        used.add(k)
        return k

    def guest(mo):
        off = int(mo.group(1), 16) - MAIN_BASE
        if off == 0:
            return mo.group(0)                           # main's base: the runtime's own layout, not the game's
        k = K.of_offset(off)
        used.add(k)
        return 'MPJ_KEY("%s")' % k if mo.group(2) else k

    def name(mo):
        k = hlekeys.name_key(mo.group(0))
        used.add(k)
        return k

    t = MAIN_OFF.sub(main_off, t)
    t = GUEST.sub(guest, t)
    t = re.sub(r"_Z[0-9A-Za-z_]+", lambda mo: name(mo) if is_game_name(mo.group(0)) else mo.group(0), t)
    return t


def tracked():
    out = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True).stdout.split()
    return [f for f in out if not f.startswith(SKIP_DIRS) and f not in SKIP_FILES]


def load_keys_txt():
    keys = set()
    if os.path.exists(KEYS_TXT):
        with open(KEYS_TXT, encoding="utf-8") as f:
            for line in f:
                keys |= hlekeys.keys_in(line.split("#", 1)[0])
    return keys


def write_keys_txt(keys):
    with open(KEYS_TXT, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Keys of the game's own functions and data that the host code (system/runtime) uses outside\n"
                "# overrides.txt. translation.lifter emit resolves them in the player's copy (gen/hle_keys.txt).\n"
                "# Written by tools/hle_keys.py convert; tools/hle_keys.py check keeps it complete.\n")
        for k in sorted(keys):
            f.write(k + "\n")


def cmd_key(a, K):
    s = a.what
    if s.startswith("main+0x"):
        print(K.of_offset(int(s[7:], 16)))
    elif s.startswith("0x"):
        print(K.of_offset(int(s, 16) - MAIN_BASE))
    else:
        print(hlekeys.name_key(s))


def cmd_convert(a, K):
    overrides = os.path.normpath(os.path.join(ROOT, "system", "hle", "overrides.txt"))
    extra = load_keys_txt()
    for path in a.files:
        with open(path, encoding="utf-8", newline="") as f:     # keep the file's line ends
            t = f.read()
        used = set()
        n = convert_text(t, K, used)
        if n != t:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(n)
        if os.path.normpath(os.path.abspath(path)) != overrides:
            extra |= used
        print(f"{path}: {len(used)} keys")
    write_keys_txt(extra)


def cmd_check(a, K):
    bad = 0
    keys = set()
    for f in tracked():
        try:
            t = open(os.path.join(ROOT, f), encoding="utf-8").read()
        except (UnicodeDecodeError, FileNotFoundError):
            continue
        for n, line in enumerate(t.splitlines(), 1):
            hits = [mo.group(0) for mo in MAIN_OFF.finditer(line)]
            hits += [mo.group(0) for mo in GUEST.finditer(line) if int(mo.group(1), 16) != MAIN_BASE]
            hits += [s for s in re.findall(r"_Z[0-9A-Za-z_]+", line) if is_game_name(s)]
            hits += re.findall(r"\b(?:bex|bq)::\w+", line)
            for h in hits:
                print(f"{f}:{n}: {h[:12]}...")         # where, not what: never print a whole game name or address
                bad += 1
        if f != "system/hle/lookups.txt":
            keys |= hlekeys.keys_in(t)
    listed = load_keys_txt() | {line for _, line in _override_keys()}
    missing = sorted(k for k in keys if k not in listed and not any(k in x for x in listed))
    for k in missing:
        print(f"key {k} used in the source but in neither overrides.txt nor system/hle/lookups.txt")
        bad += 1
    for k in sorted(listed):
        try:
            off, _ = K.r.resolve(k)
            if off is None and not k.startswith("h:"):
                raise hlekeys.KeyError_("no place")
        except hlekeys.KeyError_ as e:
            print(f"key {k} does not resolve: {e}")
            bad += 1
    print(f"{len(listed)} keys, {bad} problems")
    return 1 if bad else 0


def _override_keys():
    from translation.lifter import driver
    return [(o, line) for o, line in driver.override_entries() if line[:2] in ("h:", "f:", "d:")]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    localpaths.add_args(ap)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("key"); p.add_argument("what")
    p = sub.add_parser("convert"); p.add_argument("files", nargs="+")
    sub.add_parser("check")
    a = ap.parse_args()
    K = Keys(a.dump, a.work)
    sys.exit({"key": cmd_key, "convert": cmd_convert, "check": cmd_check}[a.cmd](a, K) or 0)


if __name__ == "__main__":
    main()
