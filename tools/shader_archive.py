#!/usr/bin/env python3
import struct
import sys
import os


def yaz0(data: bytes) -> bytes:
    if data[:4] != b"Yaz0":
        return data
    size = struct.unpack_from(">I", data, 4)[0]
    out = bytearray(size)
    src, dst = 16, 0
    while dst < size:
        code = data[src]
        src += 1
        for bit in range(8):
            if dst >= size:
                break
            if code & (0x80 >> bit):
                out[dst] = data[src]
                dst += 1
                src += 1
            else:
                b1, b2 = data[src], data[src + 1]
                src += 2
                dist = ((b1 & 0xF) << 8 | b2) + 1
                n = b1 >> 4
                if n == 0:
                    n = data[src] + 0x12
                    src += 1
                else:
                    n += 2
                for _ in range(n):
                    out[dst] = out[dst - dist]
                    dst += 1
    return bytes(out)


def sarc(data: bytes) -> dict[str, bytes]:
    data = yaz0(data)
    assert data[:4] == b"SARC", "not a SARC archive"
    bom = struct.unpack_from(">H", data, 6)[0]
    e = ">" if bom == 0xFEFF else "<"
    data_off = struct.unpack_from(e + "I", data, 0xC)[0]
    sfat = 0x14
    assert data[sfat:sfat + 4] == b"SFAT"
    count = struct.unpack_from(e + "H", data, sfat + 6)[0]
    nodes = sfat + 0xC
    sfnt = nodes + count * 16
    assert data[sfnt:sfnt + 4] == b"SFNT"
    names = sfnt + 8
    files = {}
    for i in range(count):
        _, attr, start, end = struct.unpack_from(e + "IIII", data, nodes + i * 16)
        if attr & 0x01000000:
            p = names + (attr & 0xFFFF) * 4
            name = data[p:data.index(b"\0", p)].decode()
        else:
            name = f"{i:04d}.bin"
        files[name] = data[data_off + start:data_off + end]
    return files


def main():
    if len(sys.argv) < 3:
        print("usage: shader_archive.py <pack> <out dir> [suffix ...]")
        return 1
    pack, out = sys.argv[1], sys.argv[2]
    suffixes = tuple(sys.argv[3:]) or (".sbfsha", ".sharcb", ".sharc", ".sharcfb", ".bfsha")
    with open(pack, "rb") as f:
        files = sarc(f.read())
    os.makedirs(out, exist_ok=True)
    for name, blob in files.items():
        if not name.endswith(suffixes):
            continue
        raw = yaz0(blob)
        path = os.path.join(out, name.replace("/", "_").replace(".sbfsha", ".bfsha"))
        with open(path, "wb") as f:
            f.write(raw)
        print(f"{name}: {len(blob)} -> {len(raw)} bytes, magic {raw[:4]!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
