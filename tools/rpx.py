from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field

SHT_NULL = 0
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_STRTAB = 3
SHT_RELA = 4
SHT_NOBITS = 8
SHT_RPL_EXPORTS = 0x80000001
SHT_RPL_IMPORTS = 0x80000002
SHT_RPL_CRCS = 0x80000003
SHT_RPL_FILEINFO = 0x80000004

SHF_WRITE = 0x1
SHF_ALLOC = 0x2
SHF_EXECINSTR = 0x4
SHF_RPL_ZLIB = 0x08000000

STT_NOTYPE, STT_OBJECT, STT_FUNC, STT_SECTION, STT_FILE = range(5)
STT_TLS = 6

R_PPC_NONE = 0
R_PPC_ADDR32 = 1
R_PPC_ADDR16_LO = 4
R_PPC_ADDR16_HI = 5
R_PPC_ADDR16_HA = 6
R_PPC_REL24 = 10
R_PPC_REL14 = 11
R_PPC_DTPMOD32 = 68
R_PPC_DTPREL32 = 78
R_PPC_EMB_SDA21 = 109
R_PPC_EMB_RELSDA = 116
R_PPC_DIAB_SDA21_LO = 180
R_PPC_DIAB_SDA21_HI = 181
R_PPC_DIAB_SDA21_HA = 182
R_PPC_DIAB_RELSDA_LO = 183
R_PPC_DIAB_RELSDA_HI = 184
R_PPC_DIAB_RELSDA_HA = 185
R_PPC_GHS_REL16_HA = 251
R_PPC_GHS_REL16_HI = 252
R_PPC_GHS_REL16_LO = 253

@dataclass
class Section:
    index: int
    name: str
    type: int
    flags: int
    addr: int
    offset: int
    size: int
    link: int
    info: int
    addralign: int
    entsize: int
    data: bytes = b""

    @property
    def is_code(self) -> bool:
        return bool(self.flags & SHF_EXECINSTR) and self.type == SHT_PROGBITS

    @property
    def is_alloc(self) -> bool:
        return bool(self.flags & SHF_ALLOC)

@dataclass
class Symbol:
    name: str
    value: int
    size: int
    info: int
    other: int
    shndx: int

    @property
    def type(self) -> int:
        return self.info & 0xF

    @property
    def bind(self) -> int:
        return self.info >> 4

@dataclass
class Reloc:
    offset: int
    type: int
    sym: int
    addend: int

@dataclass
class Import:
    library: str
    name: str
    addr: int
    is_data: bool

@dataclass
class Rpx:
    path: str
    entry: int
    sections: list[Section] = field(default_factory=list)
    symbols: list[Symbol] = field(default_factory=list)
    symtab_index: int = -1
    imports: list[Import] = field(default_factory=list)
    exports: list[tuple[str, int, bool]] = field(default_factory=list)
    fileinfo: dict = field(default_factory=dict)

    def section_for(self, addr: int) -> Section | None:
        for s in self.sections:
            if s.is_alloc and s.size and s.addr <= addr < s.addr + s.size:
                return s
        return None

    def code_sections(self) -> list[Section]:
        return [s for s in self.sections if s.is_code and s.size]

    def relocs_for(self, target: Section) -> list[Reloc]:
        out: list[Reloc] = []
        for s in self.sections:
            if s.type == SHT_RELA and s.info == target.index:
                d = s.data
                for i in range(0, len(d), 12):
                    off, info, add = struct.unpack_from(">IIi", d, i)
                    out.append(Reloc(off, info & 0xFF, info >> 8, add))
        return out

FILEINFO_FIELDS = [
    "magic_version", "text_size", "text_align", "data_size", "data_align",
    "load_size", "load_align", "temp_size", "tramp_adjust", "sda_base",
    "sda2_base", "stack_size", "filename", "flags", "heap_size",
    "tag_offset", "min_version", "compression_level", "tramp_addition",
    "file_info_pad", "cafe_sdk_version", "cafe_sdk_revision",
    "tls_module_index", "tls_align_shift", "runtime_file_info_size",
]

def _cstr(blob: bytes, off: int) -> str:
    end = blob.index(b"\0", off)
    return blob[off:end].decode("ascii", "replace")

def load(path: str) -> Rpx:
    with open(path, "rb") as f:
        raw = f.read()
    if raw[:4] != b"\x7fELF" or raw[4] != 1 or raw[5] != 2:
        raise ValueError(f"{path}: not a big-endian ELF32 file")
    (e_type, e_machine, _ver, e_entry, _phoff, e_shoff, _flags, _ehsize,
     _phentsize, _phnum, e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from(
        ">HHIIIIIHHHHHH", raw, 16)
    if e_machine != 20:
        raise ValueError("not a PowerPC ELF")
    rpx = Rpx(path=path, entry=e_entry)
    for i in range(e_shnum):
        (name, typ, flags, addr, off, size, link, info, align, entsize) = struct.unpack_from(
            ">IIIIIIIIII", raw, e_shoff + i * e_shentsize)
        sec = Section(i, "", typ, flags, addr, off, size, link, info, align, entsize)
        if typ != SHT_NOBITS and size:
            blob = raw[off:off + size]
            if flags & SHF_RPL_ZLIB:
                inflated = struct.unpack_from(">I", blob)[0]
                blob = zlib.decompress(blob[4:])
                assert len(blob) == inflated, sec
                sec.size = inflated
            sec.data = blob
        rpx.sections.append(sec)
    shstr = rpx.sections[e_shstrndx].data
    for s in rpx.sections:
        nm = struct.unpack_from(">I", raw, e_shoff + s.index * e_shentsize)[0]
        s.name = _cstr(shstr, nm) if shstr else ""

    for s in rpx.sections:
        if s.type == SHT_SYMTAB:
            rpx.symtab_index = s.index
            strtab = rpx.sections[s.link].data
            for i in range(0, len(s.data), 16):
                nm, val, sz, info, other, shndx = struct.unpack_from(">IIIBBH", s.data, i)
                rpx.symbols.append(Symbol(_cstr(strtab, nm) if nm else "", val, sz, info, other, shndx))
        elif s.type == SHT_RPL_FILEINFO and s.data:
            n = min(len(FILEINFO_FIELDS), len(s.data) // 4)
            vals = struct.unpack_from(f">{n}I", s.data)
            rpx.fileinfo = dict(zip(FILEINFO_FIELDS, vals))
        elif s.type == SHT_RPL_EXPORTS and s.data:
            count = struct.unpack_from(">I", s.data)[0]
            is_data = s.name.startswith(".d")
            for i in range(count):
                addr, nmoff = struct.unpack_from(">II", s.data, 8 + i * 8)
                rpx.exports.append((_cstr(s.data, nmoff & 0x7FFFFFFF), addr, is_data))

    for sym in rpx.symbols:
        if 0 < sym.shndx < len(rpx.sections):
            sec = rpx.sections[sym.shndx]
            if sec.type == SHT_RPL_IMPORTS and sym.name and sym.type != STT_SECTION:
                lib = sec.name.split("_", 1)[1] if "_" in sec.name else sec.name
                rpx.imports.append(Import(lib, sym.name, sym.value, sec.name.startswith(".d")))
    return rpx
