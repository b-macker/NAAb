"""Probe (not merged): put data into a Mach-O executable before it is signed.
macho_pack.py IN OUT PAYLOAD MODE   MODE: append | linkedit | patch
linkedit: the data goes after the string table, and the string table and the
__LINKEDIT segment are lengthened to cover it, so codesign accepts the file."""
import struct, sys
src, out, payload, mode = sys.argv[1:5]
b = bytearray(open(src, "rb").read()); p = open(payload, "rb").read()
if mode == "patch":
    a, c = b"NAAb Block Assembly", b"NAAb Blocc Assembly"
    n = b.count(a); assert n >= 1, "text not found"
    b = b.replace(a, c); print("patched", n)
elif mode == "append":
    b += p
else:
    assert struct.unpack("<I", b[:4])[0] == 0xfeedfacf
    ncmds = struct.unpack("<I", b[16:20])[0]; o = 32; seg = sym = None
    for _ in range(ncmds):
        cmd, size = struct.unpack("<2I", b[o:o+8])
        if cmd == 0x19 and b[o+8:o+24].rstrip(b"\0") == b"__LINKEDIT": seg = o
        if cmd == 0x2: sym = o
        assert cmd != 0x1d, "still signed: run codesign --remove-signature first"
        o += size
    while len(b) % 16: b += b"\0"
    b += p
    while len(b) % 16: b += b"\0"
    stroff = struct.unpack("<I", b[sym+16:sym+20])[0]
    b[sym+20:sym+24] = struct.pack("<I", len(b) - stroff)
    fileoff = struct.unpack("<Q", b[seg+40:seg+48])[0]; fs = len(b) - fileoff
    b[seg+48:seg+56] = struct.pack("<Q", fs)
    b[seg+32:seg+40] = struct.pack("<Q", (fs + 0x3fff) & ~0x3fff)
open(out, "wb").write(b)
