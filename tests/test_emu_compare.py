"""GDB RSP client test against an in-process fake stub (no emulator)."""

import socket
import threading
import unittest

from tools.emu_compare import Rsp, checksum, frame, unescape

MEM_BASE = 0x8504000
MEM = bytes((i * 7) & 0xFF for i in range(0x3000))


def fake_stub(server):
    conn, _ = server.accept()
    buf = b""
    while True:
        data = conn.recv(4096)
        if not data:
            return
        buf += data
        while b"#" in buf and len(buf) >= buf.index(b"#") + 3:
            buf = buf.lstrip(b"+")
            h = buf.index(b"#")
            body = buf[1:h].decode()
            buf = buf[h + 3:]
            conn.sendall(b"+")
            if body.startswith("qSupported"):
                reply = "PacketSize=400;qXfer:features:read+"
            elif body == "?":
                reply = "S05"
            elif body.startswith("qRcmd,"):
                text = bytes.fromhex(body[6:]).decode()
                conn.sendall(frame("O" + f"cmd={text}\n".encode().hex()))
                reply = "OK"
            elif body.startswith("m"):
                a, n = (int(x, 16) for x in body[1:].split(","))
                if a < MEM_BASE or a + n > MEM_BASE + len(MEM):
                    reply = "E01"
                else:
                    reply = MEM[a - MEM_BASE:a - MEM_BASE + n].hex()
            elif body == "D":
                conn.sendall(frame("OK"))
                conn.close()
                return
            else:
                reply = ""
            conn.sendall(frame(reply))


class RspTests(unittest.TestCase):
    def setUp(self):
        self.server = socket.socket()
        self.server.bind(("127.0.0.1", 0))
        self.server.listen(1)
        self.t = threading.Thread(target=fake_stub, args=(self.server,), daemon=True)
        self.t.start()
        self.r = Rsp("127.0.0.1", self.server.getsockname()[1], timeout=5)

    def tearDown(self):
        self.r.detach()
        self.server.close()

    def test_handshake_and_monitor(self):
        self.r.handshake()
        self.assertEqual(self.r.packet_size, 0x400)
        self.assertEqual(self.r.monitor("get info"), "cmd=get info\n")

    def test_read_mem_chunked(self):
        self.r.handshake()
        got = self.r.read_mem(MEM_BASE + 0x10, 0x2000)  # > packet size, several chunks
        self.assertEqual(got, MEM[0x10:0x2010])

    def test_read_mem_refused(self):
        self.r.handshake()
        self.assertIsNone(self.r.read_mem(MEM_BASE - 0x100, 0x10))


class EncodingTests(unittest.TestCase):
    def test_checksum_frame(self):
        self.assertEqual(frame("OK"), b"$OK#9a")
        self.assertEqual(checksum(b"OK"), 0x9A)

    def test_unescape_and_rle(self):
        self.assertEqual(unescape(b"a}\x03"), b"a#")
        self.assertEqual(unescape(b"0* "), b"0" * 4)  # ' ' = 32 -> 3 repeats


if __name__ == "__main__":
    unittest.main()
