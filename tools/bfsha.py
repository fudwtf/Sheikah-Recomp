#!/usr/bin/env python3
import struct
import sys
from dataclasses import dataclass, field

VS_HEADER = 0x134
PS_HEADER = 0xE8
VS_REGS = 52
PS_REGS = 41


@dataclass
class Stage:
    regs: list[int]
    code: bytes
    mode: int
    header: bytes


@dataclass
class Program:
    index: int
    vs: Stage | None
    gs: Stage | None
    ps: Stage | None
    attrib_mask: int


@dataclass
class Model:
    name: str
    programs: list[Program] = field(default_factory=list)
    samplers: dict[str, tuple[int, int, int]] = field(default_factory=dict)
    attributes: dict[str, tuple[int, int, int, int]] = field(default_factory=dict)


class Reader:
    def __init__(self, data: bytes):
        self.d = data

    def u8(self, o): return self.d[o]
    def u16(self, o): return struct.unpack_from(">H", self.d, o)[0]
    def u32(self, o): return struct.unpack_from(">I", self.d, o)[0]
    def s32(self, o): return struct.unpack_from(">i", self.d, o)[0]

    def off(self, o):
        v = self.s32(o)
        return o + v if v else 0

    def string(self, o):
        if not o:
            return ""
        return self.d[o:self.d.index(b"\0", o)].decode("utf-8", "replace")

    def dict(self, o):
        if not o:
            return []
        n = self.s32(o + 4)
        out = []
        for i in range(1, n + 1):
            node = o + 8 + i * 16
            out.append((self.string(self.off(node + 8)), self.off(node + 12)))
        return out


def stage(r: Reader, o: int, nregs: int, hsize: int) -> Stage | None:
    if not o:
        return None
    regs = [r.u32(o + i * 4) for i in range(nregs)]
    base = nregs * 4
    size = r.u32(o + base)
    code_at = r.off(o + base + 4)
    mode = r.u32(o + base + 8)
    return Stage(regs, r.d[code_at:code_at + size], mode, r.d[o:o + hsize])


def parse(data: bytes) -> list[Model]:
    r = Reader(data)
    assert data[:4] == b"FSHA", "not an FSHA file"
    major, minor, micro = data[4], data[5], data[7]
    assert (major, minor) >= (3, 5), f"unsupported version {major}.{minor}.{micro}"
    flags = r.u16(0x26)
    assert not flags & 0x20, "display-list shaders are not supported"
    models = []
    for name, mo in r.dict(r.off(0x2C)):
        m = Model(name)
        prog_count = r.u16(mo + 6)
        offs = [r.off(mo + 0x2C + i * 4) for i in range(12)]
        sampler_dict, attrib_dict, programs = offs[7], offs[5], offs[11]
        for sname, so in r.dict(sampler_dict):
            m.samplers[sname] = (r.u8(so), r.u8(so + 1), r.u8(so + 2))
        for aname, ao in r.dict(attrib_dict):
            m.attributes[aname] = (r.u8(ao), r.u8(ao + 1), r.u8(ao + 2), struct.unpack_from(">b", data, ao + 3)[0])
        for i in range(prog_count):
            po = programs + i * 0x4C
            attrib_mask = r.u32(po + 4)
            base = po + 0x2C + 8
            vs = stage(r, r.off(base), VS_REGS, VS_HEADER)
            gs = stage(r, r.off(base + 4), 19, 0x4C + 12 + 56)
            ps = stage(r, r.off(base + 12), PS_REGS, PS_HEADER)
            m.programs.append(Program(i, vs, gs, ps, attrib_mask))
        models.append(m)
    return models


def main():
    total_vs, total_ps = set(), set()
    for path in sys.argv[1:]:
        with open(path, "rb") as f:
            models = parse(f.read())
        for m in models:
            vs = {p.vs.code for p in m.programs if p.vs}
            ps = {p.ps.code for p in m.programs if p.ps}
            gs = sum(1 for p in m.programs if p.gs)
            total_vs |= vs
            total_ps |= ps
            print(f"{path.split('/')[-1]} {m.name}: {len(m.programs)} programs, {len(vs)} unique VS, {len(ps)} unique PS, {gs} with GS, "
                  f"{len(m.samplers)} samplers, {len(m.attributes)} attributes")
    print(f"total unique: {len(total_vs)} VS, {len(total_ps)} PS")


if __name__ == "__main__":
    main()
