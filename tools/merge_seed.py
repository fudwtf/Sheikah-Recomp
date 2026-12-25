import struct
import sys
from pathlib import Path

NAMES = ("shaders.seed", "sources.seed", "pipelines.seed")


def read(path):
    d = path.read_bytes()
    magic, version, count = struct.unpack_from("<8sII", d)
    out, p = {}, 16
    for _ in range(count):
        a, b, n = struct.unpack_from("<QQI", d, p)
        p += 20
        out[a, b] = d[p:p + n]
        p += n
    return (magic, version), out


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: merge_seed.py <seed folder> <folder with new seeds>...")
    target, sources = Path(sys.argv[1]), [Path(a) for a in sys.argv[2:]]
    for name in NAMES:
        head, entries = read(target / name)
        before = len(entries)
        for folder in sources:
            if not (folder / name).exists():
                continue
            other, more = read(folder / name)
            if other != head:
                sys.exit(f"{folder / name} has another version")
            for key, data in more.items():
                entries.setdefault(key, data)
        body = b"".join(struct.pack("<QQI", *key, len(data)) + data for key, data in sorted(entries.items()))
        (target / name).write_bytes(struct.pack("<8sII", *head, len(entries)) + body)
        print(f"{name}: {before} -> {len(entries)}")


main()
