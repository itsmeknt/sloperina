"""Name AI node classes from a converted game module (tools/nso2elf.py's ELF).

    python elfnames.py <main.elf> <vtable offset> [more vtable offsets...]

An AIB node class names itself in its vtable: one slot returns a C string, and that getter is `adrp x0, page; add x0,
x0, #off; ret` (or `adrp` + `ldr`). So a class's name can be read without running the game: this decodes the slots'
first instructions and prints any string they hand back, which for a node vtable is its class's name.

Vtable offsets are the ones the mod prints as `vt +0x...` (live, `drownnodes`) or `main+0x...` (docs): both are
offsets from the module's base, and the ELF maps text at 0, so they are ELF addresses.
"""
import struct
import sys
from pathlib import Path

SLOTS = 64


class Module:
    def __init__(self, path):
        self.data = Path(path).read_bytes()
        self.segments = []
        for i in range(32):
            at = 64 + 56 * i
            if at + 56 > len(self.data):
                break
            p_type, _flags, off, vaddr, _paddr, filesz, _memsz, _align = struct.unpack_from("<IIQQQQQQ",
                                                                                         self.data, at)
            if p_type != 1:  # PT_LOAD
                continue
            self.segments.append((vaddr, filesz, off))

    def read(self, vaddr, size):
        """The bytes at an address: from whichever load segment holds them, else None."""
        out = bytearray()
        while size > 0:
            for start, filesz, off in self.segments:
                if start <= vaddr < start + filesz:
                    take = min(size, start + filesz - vaddr)
                    at = off + (vaddr - start)
                    out += self.data[at:at + take]
                    vaddr += take
                    size -= take
                    break
            else:
                return None
        return bytes(out)

    def u32(self, vaddr):
        b = self.read(vaddr, 4)
        return None if b is None else struct.unpack("<I", b)[0]

    def u64(self, vaddr):
        b = self.read(vaddr, 8)
        return None if b is None else struct.unpack("<Q", b)[0]

    def cstring(self, vaddr, limit=64):
        b = self.read(vaddr, limit)
        if not b:
            return None
        end = b.find(b"\0")
        if end <= 0:
            return None
        text = b[:end].decode("utf-8", "replace")
        if len(text) < 3 or not all(32 <= ord(c) < 127 for c in text):
            return None
        return text


def returned_string(module, fn):
    """The C string a tiny getter returns (`adrp` + `add`/`ldr` + `ret`), else None."""
    page = None
    for i in range(6):
        ins = module.u32(fn + 4 * i)
        if ins is None:
            return None
        if page is None and (ins & 0x9F000000) == 0x90000000:  # adrp xD, page
            imm = ((ins >> 5) & 0x7FFFF) << 2 | ((ins >> 29) & 3)
            if imm & (1 << 20):  # sign extend 21 bits
                imm -= 1 << 21
            page = ((fn + 4 * i) & ~0xFFF) + (imm << 12)
        elif page is not None and (ins & 0xFF800000) == 0x91000000:  # add xD, xD, #imm12
            return module.cstring(page + ((ins >> 10) & 0xFFF))
        elif page is not None and (ins & 0xFFC00000) == 0xF9400000:  # ldr xD, [xD, #imm]
            target = module.u64(page + ((ins >> 10) & 0xFFF) * 8)
            return None if target is None else module.cstring(target)
        elif page is not None and ins == 0xD65F03C0:  # ret with nothing added
            return module.cstring(page)
    return None


def main():
    args = sys.argv[1:]
    if len(args) < 2:
        raise SystemExit(__doc__)
    module = Module(args[0])
    for given in args[1:]:
        vtable = int(given, 0)
        found = []
        for slot in range(SLOTS):
            fn = module.u64(vtable + 8 * slot)
            if not fn:
                continue
            name = returned_string(module, fn)
            if name:
                found.append((slot, name))
        # A class names itself in the vtable's last slot (62 for a node, a little earlier for an element); the other
        # getters are its attributes' names.
        named = dict(found)
        if not found:
            print("vtable +%#x: (no name getter found)" % vtable)
            continue
        primary = named.get(62) or found[-1][1]
        others = ["slot %d: %r" % (slot, name) for slot, name in found if name != primary]
        print("vtable +%#x: class %r%s" % (vtable, primary, ("; also " + ", ".join(others)) if others else ""))


if __name__ == "__main__":
    main()
