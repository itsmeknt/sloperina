"""Wrap a Switch NSO0 module as an ELF64 Ghidra can load (its sections at their memory offsets).

    python nso2elf.py <in.nso> <out.elf>     convert (needs the zbic package for firmware 22.0.0+'s modules)
    python nso2elf.py <in.nso>               only look at the header

A section is copied as is, or decompressed when the header's flags say it is compressed: bits 0-2 mark it, and bit 7
picks firmware 22.0.0+'s ZBIC (zstd with the BIC-coded entropy tables) over LZ4. An LZ4 section is one plain block (no
framing) of exactly the size the header gives, as hactool's nso_uncompress and elf2nso do; a ZBIC one needs the `zbic`
package (pip install zbic), which is the same decoder Atmosphere's loader uses.
"""
import struct
import sys
from pathlib import Path

HEADER = 0x100
SECTIONS = ("text", "rodata", "data")


def read_header(data):
    if data[:4] != b"NSO0":
        raise SystemExit("not an NSO0 module: the first four bytes are %r" % data[:4])
    flags = struct.unpack_from("<I", data, 0x0C)[0]
    segs = []
    for i, name in enumerate(SECTIONS):
        file_off, mem_off, size, _pad = struct.unpack_from("<4I", data, 0x10 + 0x10 * i)
        segs.append({"name": name, "file_off": file_off, "mem_off": mem_off, "size": size})
    packed = struct.unpack_from("<3I", data, 0x60)
    for i, seg in enumerate(segs):
        nxt = segs[i + 1]["file_off"] if i + 1 < len(segs) else len(data)
        seg["span"] = nxt - seg["file_off"]
        seg["packed"] = packed[i]
    return flags, segs


def lz4_block(src, want):
    """One LZ4 block (the format's plain block, no frame header) to exactly `want` bytes; None if it doesn't fit."""
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        token = src[i]
        i += 1
        literals = token >> 4
        if literals == 15:
            while True:
                x = src[i]
                i += 1
                literals += x
                if x != 255:
                    break
        out += src[i:i + literals]
        i += literals
        if i >= n:
            break
        if i + 1 >= n:
            return None
        offset = src[i] | (src[i + 1] << 8)
        i += 2
        length = token & 15
        if length == 15:
            while True:
                x = src[i]
                i += 1
                length += x
                if x != 255:
                    break
        length += 4
        at = len(out) - offset
        if offset == 0 or at < 0:
            return None
        for _ in range(length):
            out.append(out[at])
            at += 1
        if len(out) > want:
            return None
    return bytes(out) if len(out) == want else None


def section_bytes(seg, data, flags):
    """A section's bytes as they are in memory: copied, or decompressed (LZ4, or ZBIC when the header's bit 7 says)."""
    if seg["span"] == seg["size"]:
        return data[seg["file_off"]:seg["file_off"] + seg["size"]]
    packed = data[seg["file_off"]:seg["file_off"] + seg["span"]]
    if flags & 0x80:
        try:
            import zbic  # (firmware 22.0.0+'s zstd variant: the BIC-coded entropy tables need its decoder)
        except ImportError:
            raise SystemExit("%s: the module is ZBIC-compressed (header flags %#x); pip install zbic" % (seg["name"], flags))
        raw = zbic.decompress(packed)
    else:
        raw = lz4_block(packed, seg["size"])
    if raw is None or len(raw) != seg["size"]:
        raise SystemExit("%s: its compressed block does not make %#x bytes" % (seg["name"], seg["size"]))
    return raw


def describe(flags, segs, data):
    print("flags %#x" % flags)
    for seg in segs:
        first = data[seg["file_off"]:seg["file_off"] + 8].hex()
        print("%-6s file %#9x mem %#9x size %#9x span %#9x packed %#9x  first %s%s"
              % (seg["name"], seg["file_off"], seg["mem_off"], seg["size"], seg["span"], seg["packed"], first,
                 "" if seg["span"] == seg["size"] else "  (compressed)"))


def write_elf(out, data, segs, flags):
    """An ELF64 for AArch64 with one PT_LOAD per section, at the section's memory offset (so `main` is 0). No
    sections: Ghidra reads the program headers, and the module has none of its own to name."""
    blobs = [section_bytes(seg, data, flags) for seg in segs]
    phnum = len(segs)
    payload_at = 64 + phnum * 56
    loads = []
    payload = bytearray()
    for seg, blob in zip(segs, blobs):
        while len(payload) % 8:
            payload.append(0)
        loads.append((seg, payload_at + len(payload)))
        payload += blob
    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    ehdr = ident + struct.pack("<HHIQQQIHHHHHH", 2, 183, 1, loads[0][0]["mem_off"], 64, 0, 0, 64, 56, phnum, 64,
                               phnum, 0)
    phdrs = b""
    for i, (seg, at) in enumerate(loads):
        phdrs += struct.pack("<IIQQQQQQ", 1, {"text": 5, "rodata": 4, "data": 6}[seg["name"]], at, seg["mem_off"],
                             seg["mem_off"], len(blobs[i]), seg["size"], 8)
    Path(out).write_bytes(ehdr + phdrs + bytes(payload))
    print("wrote %s: %d bytes" % (out, len(ehdr) + len(phdrs) + len(payload)))


def main():
    args = sys.argv[1:]
    if not args or len(args) > 2:
        raise SystemExit(__doc__)
    data = Path(args[0]).read_bytes()
    flags, segs = read_header(data)
    describe(flags, segs, data)
    if len(args) == 2:
        write_elf(args[1], data, segs, flags)


if __name__ == "__main__":
    main()
