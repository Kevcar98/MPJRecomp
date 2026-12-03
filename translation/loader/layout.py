"""Fixed guest addresses for every module.

exefs modules are laid out the way Horizon's loader does it: contiguous and
page-aligned, in the order rtld, main, subsdk*, sdk. rtld (the process entry)
walks memory upward with svcQueryMemory from its own end to find the other
modules, so there must be no gap. main sits exactly at 0x7100000000 (the base
Witch Time and most Switch tooling assume); rtld ends where main starts.

NRO modules get fixed 16 MiB slots from NRO_BASE, in main's DT_NEEDED order.
Real hardware and emulators pick NRO addresses at random, so only the offset
inside a module is comparable with an emulator, never the absolute address.
"""

MAIN_BASE = 0x71_0000_0000
PAGE = 0x1000
NRO_BASE = 0x78_0000_0000
NRO_SLOT = 0x100_0000            # 16 MiB per NRO
ADDRESS_SPACE_END = 0x80_0000_0000  # 39-bit (npdm address space type 3)

EXEFS_ORDER = ["rtld", "main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4",
               "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9", "sdk"]


def assign(exefs_modules, nro_modules, nro_order):
    """exefs_modules / nro_modules: {name: Module}. nro_order: list of NRO
    names (stems). Returns {name: base}."""
    bases = {}
    if "rtld" in exefs_modules:
        bases["rtld"] = MAIN_BASE - exefs_modules["rtld"].map_size
    addr = MAIN_BASE
    for name in EXEFS_ORDER[1:]:
        m = exefs_modules.get(name)
        if m is None:
            continue
        bases[name] = addr
        addr = (addr + m.map_size + PAGE - 1) & ~(PAGE - 1)
    if addr > NRO_BASE:
        raise ValueError("exefs modules overflow into the NRO region")
    extra = sorted(set(nro_modules) - set(nro_order))
    for slot, name in enumerate(list(nro_order) + extra):
        m = nro_modules[name]
        if m.map_size > NRO_SLOT:
            raise ValueError(f"{name}: {m.map_size:#x} bytes does not fit a {NRO_SLOT:#x} slot")
        bases[name] = NRO_BASE + slot * NRO_SLOT
    top = max(bases[n] + (exefs_modules.get(n) or nro_modules[n]).map_size for n in bases)
    if top > ADDRESS_SPACE_END:
        raise ValueError("layout exceeds the 39-bit address space")
    return bases
