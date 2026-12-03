"""Shared loading steps: read and check every module from the dump."""

import glob
import os

from . import layout, module

EXPECTED_MAIN_BUILD_ID = "d70ce1726c979e45ed4200e9c2b23b2a258fdc18"


class LoadError(Exception):
    pass


def load_all(dump):
    """Return (exefs, nros, nro_order, nrr_count). Raises LoadError if the
    dump is not v2.2.0 or any module fails its hash / NRR check."""
    exefs_dir = os.path.join(dump, "exefs")
    romfs_dir = os.path.join(dump, "romfs")
    exefs = {}
    for name in layout.EXEFS_ORDER:
        p = os.path.join(exefs_dir, name)
        if os.path.exists(p):
            exefs[name] = module.load_nso(p, name)
    if exefs["main"].build_id != EXPECTED_MAIN_BUILD_ID:
        raise LoadError(f"main build ID {exefs['main'].build_id} is not v2.2.0")
    bad = [n for n, m in exefs.items() if not m.hashes_ok]
    if bad:
        raise LoadError(f"segment hash mismatch in {bad}")

    nrr_hashes = set()
    for p in glob.glob(os.path.join(romfs_dir, ".nrr", "*.nrr")):
        nrr_hashes |= module.load_nrr_hashes(p)
    nros = {}
    for p in sorted(glob.glob(os.path.join(romfs_dir, "nro", "**", "*.nro"), recursive=True)):
        stem = os.path.splitext(os.path.basename(p))[0]
        m = module.load_nro(p, stem)
        if m.file_sha256 not in nrr_hashes:
            raise LoadError(f"{stem}.nro is not listed in the NRR")
        nros[stem] = m
    nro_order = [os.path.splitext(n)[0] for n in exefs["main"].needed if n.endswith(".nrs")]
    missing = [n for n in nro_order if n not in nros]
    if missing:
        raise LoadError(f"main needs modules not in romfs: {missing[:10]}")
    return exefs, nros, nro_order, len(nrr_hashes)


def scopes(exefs, nros, bases):
    boot = [n for n in layout.EXEFS_ORDER if n in exefs and n != "rtld"]
    full = boot + sorted(nros, key=lambda n: bases[n])
    return boot, full
