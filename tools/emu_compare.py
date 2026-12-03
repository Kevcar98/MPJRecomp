#!/usr/bin/env python3
"""Compare the loader's output with a running Ryubing/Ryujinx game, via the
emulator's GDB stub (Options > Settings > Debug > Enable GDB Stub).

Prints counts, percentages, module names and addresses only. Never prints
memory contents. Standard library only; run from the repo root:

  1) Learn what the emulator has loaded:
       python -m tools.emu_compare info [--port 55555]
  2) Compare (bases as printed by step 1; NROs optional):
       python -m tools.emu_compare compare --dump <dump> \\
           --base main=0x... --base sdk=0x... --base subsdk0=0x... [--base <module>=0x...]

Connecting pauses the game; the script detaches at the end, which resumes it.
"""

import argparse
import collections
import hashlib
import socket
import struct
import sys


# --------------------------------------------------------------------------
# Minimal GDB remote serial protocol client
# --------------------------------------------------------------------------

def checksum(data):
    return sum(data) & 0xFF


def frame(payload):
    body = payload.encode("latin-1") if isinstance(payload, str) else payload
    return b"$" + body + b"#" + f"{checksum(body):02x}".encode()


class Rsp:
    def __init__(self, host, port, timeout=10.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.buf = b""
        self.ack = True
        self.packet_size = 0x1000

    def _recv_more(self):
        chunk = self.sock.recv(65536)
        if not chunk:
            raise ConnectionError("stub closed the connection")
        self.buf += chunk

    def read_packet(self):
        while True:
            # skip acks / noise until '$'
            while b"$" not in self.buf:
                self.buf = b""
                self._recv_more()
            self.buf = self.buf[self.buf.index(b"$"):]
            while b"#" not in self.buf or len(self.buf) < self.buf.index(b"#") + 3:
                self._recv_more()
            h = self.buf.index(b"#")
            body, cs = self.buf[1:h], self.buf[h + 1:h + 3]
            self.buf = self.buf[h + 3:]
            if int(cs, 16) != checksum(body):
                if self.ack:
                    self.sock.sendall(b"-")
                continue
            if self.ack:
                self.sock.sendall(b"+")
            return unescape(body)

    def send(self, payload):
        self.sock.sendall(frame(payload))

    def cmd(self, payload):
        self.send(payload)
        return self.read_packet()

    def handshake(self):
        sup = self.cmd("qSupported:multiprocess+;swbreak+;hwbreak+;vContSupported+")
        for item in sup.decode("latin-1").split(";"):
            if item.startswith("PacketSize="):
                self.packet_size = int(item.split("=")[1], 16)
        self.cmd("?")  # current stop reason
        return sup

    def monitor(self, text):
        """qRcmd: collect 'O<hex>' console output until OK / Exx."""
        self.send("qRcmd," + text.encode().hex())
        out = b""
        while True:
            p = self.read_packet()
            if p.startswith(b"O") and p != b"OK":
                out += bytes.fromhex(p[1:].decode())
            elif p == b"OK" or p == b"":
                return out.decode("utf-8", "replace")
            elif p.startswith(b"E"):
                raise RuntimeError(f"monitor {text!r} failed: {p!r}")
            else:  # some stubs return the text hex-encoded directly
                try:
                    return (out + bytes.fromhex(p.decode())).decode("utf-8", "replace")
                except ValueError:
                    return (out + p).decode("utf-8", "replace")

    def read_mem(self, addr, length):
        """Return bytes, or None for any chunk the stub refuses."""
        out = bytearray()
        step = max(0x100, (self.packet_size - 16) // 2)
        pos = 0
        while pos < length:
            n = min(step, length - pos)
            p = self.cmd(f"m{addr + pos:x},{n:x}")
            if p.startswith(b"E") or not p:
                return None
            out += bytes.fromhex(p.decode())
            pos += n
        return bytes(out)

    def detach(self):
        try:
            self.cmd("D")
        except Exception:
            pass
        self.sock.close()


def unescape(body):
    """RSP binary escape (0x7d) and run-length encoding ('*')."""
    out = bytearray()
    i = 0
    while i < len(body):
        c = body[i]
        if c == 0x7D:
            out.append(body[i + 1] ^ 0x20)
            i += 2
        elif c == 0x2A and out:  # '*' run length
            out += bytes([out[-1]]) * (body[i + 1] - 29)
            i += 2
        else:
            out.append(c)
            i += 1
    return bytes(out)


# --------------------------------------------------------------------------
# Commands
# --------------------------------------------------------------------------

def cmd_info(a):
    r = Rsp(a.host, a.port)
    try:
        r.handshake()
        print(f"connected, packet size {r.packet_size:#x}")
        print(r.monitor("get info"))
    finally:
        r.detach()


RO_MODULE_BASE_FIELD = 0x28  # ModuleObject.module_base (SDK 17.5.9; found on the emulator)


def find_loaded_nros(r, sdk, sdk_base, nros):
    """Walk nn::ro::detail::g_pManualLoadList in emulator memory. Returns
    {nro_name: base} for every loaded module whose build ID matches ours."""
    sym = next(s for s in sdk.symbols if s.name == "_ZN2nn2ro6detail17g_pManualLoadListE")
    by_id = {m.build_id: n for n, m in nros.items()}

    def q(addr):
        d = r.read_mem(addr, 8)
        return struct.unpack("<Q", d)[0] if d else 0

    head = q(sdk_base + sym.value)
    found = {}
    node = q(head) if head else 0
    for _ in range(300):
        if not node or node == head:
            break
        base = q(node + RO_MODULE_BASE_FIELD)
        hdr = r.read_mem(base, 0x60) if base else None
        if hdr and hdr[0x10:0x14] == b"NRO0":
            name = by_id.get(hdr[0x40:0x60].rstrip(b"\0").hex())
            if name:
                found[name] = base
        node = q(node)
    return found


def cmd_compare(a):
    from translation.loader import layout, link, pipeline
    from translation.loader.module import RELOC_NAMES

    emu = {}
    for kv in a.base:
        k, v = kv.split("=", 1)
        emu[k] = int(v, 16)
    exefs, nros, nro_order, _ = pipeline.load_all(a.dump)
    modules = {**exefs, **nros}

    r = Rsp(a.host, a.port)  # connecting pauses the game
    try:
        r.handshake()
        if "sdk" in emu:
            found = find_loaded_nros(r, exefs["sdk"], emu["sdk"], nros)
            for n, b in found.items():
                print(f"nn::ro manual list: {n} @ {b:#x}")
            emu.update(found)
        bases = layout.assign(exefs, nros, nro_order)
        bases.update(emu)  # put compared modules where the emulator put them
        boot, full = pipeline.scopes(exefs, nros, bases)
        loaded = [n for n in full if n in emu]
        res = link.link(modules, bases, boot, [n for n in full if n in boot or n in emu])
        for name in loaded:
            m = modules[name]
            base = bases[name]
            print(f"\n== {name} @ {base:#x} ==")
            ours = res.images[name]
            data_theirs, data_off = None, 0
            for seg, off, size in m.segments:
                theirs = r.read_mem(base + off, size)
                if theirs is None:
                    print(f"  {seg:5} unreadable")
                    continue
                same = hashlib.sha256(theirs).digest() == hashlib.sha256(ours[off:off + size]).digest()
                diff = 0 if same else sum(1 for x, y in zip(theirs, ours[off:off + size]) if x != y)
                print(f"  {seg:5} {size:>10,} B  identical={same}  differing bytes={diff:,} "
                      f"({100 * diff / max(size, 1):.3f}%)")
                if seg == "data":
                    data_theirs, data_off = theirs, off
            if data_theirs is None:
                print("  data unreadable; skipping slot checks")
                continue
            # relocated slots
            slots = collections.Counter()
            why = collections.Counter()
            spans = sorted((bases[n], bases[n] + modules[n].map_size, n) for n in loaded)

            def region(v):
                if v == 0:
                    return "zero"
                for lo, hi, n in spans:
                    if lo <= v < hi:
                        return n
                return "elsewhere (heap/other)"

            kinds = [("RELR", w, None) for w in m.relr] + \
                    [(RELOC_NAMES.get(rr.type, str(rr.type)), rr.offset, rr) for rr in m.rela + m.jmprel]
            for kind, where, rr in kinds:
                rel = where - data_off
                if 0 <= rel <= len(data_theirs) - 8:
                    t = struct.unpack_from("<Q", data_theirs, rel)[0]
                    o = struct.unpack_from("<Q", ours, where)[0]
                    if t != o and kind == "JUMP_SLOT" and t == base + m.u64(where):
                        slots[(kind, "lazy stub (not yet bound)")] += 1
                        continue
                    slots[(kind, t == o)] += 1
                    if t != o:
                        why[(kind, "ours->" + region(o), "emu->" + region(t))] += 1
                else:
                    slots[(kind, "outside data")] += 1
            for (kind, ok), n in sorted(slots.items(), key=str):
                print(f"  slots {kind:9} match={ok}: {n:,}")
            for k, n in why.most_common(12):
                print(f"    mismatch {k}: {n:,}")
            pre = res.stats[name]["preempted_slots"]
            if pre:
                c = collections.Counter()
                for where, v_global, v_own in pre:
                    rel = where - data_off
                    t = struct.unpack_from("<Q", data_theirs, rel)[0] if 0 <= rel <= len(data_theirs) - 8 else None
                    c["global (main first)" if t == v_global else
                      "own definition" if t == v_own else
                      "lazy stub (not yet bound)" if t == base + m.u64(where) else "neither"] += 1
                print(f"  preempted slots ({len(pre):,}): {dict(c)}")
    finally:
        r.detach()


def main():
    ap = argparse.ArgumentParser(prog="tools.emu_compare")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=55555)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    c = sub.add_parser("compare")
    c.add_argument("--dump", required=True)
    c.add_argument("--base", action="append", required=True, help="name=0xADDR")
    a = ap.parse_args()
    {"info": cmd_info, "compare": cmd_compare}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
