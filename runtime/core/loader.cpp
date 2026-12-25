#include "runtime.h"
#include <fstream>
#include <zlib.h>

LoadedRpx g_rpx;

namespace {
struct Shdr { uint32_t name, type, flags, addr, offset, size, link, info, align, entsize; };
constexpr uint32_t SHT_SYMTAB = 2, SHT_RELA = 4, SHT_NOBITS = 8, SHT_RPL_IMPORTS = 0x80000002u,
                   SHT_RPL_FILEINFO = 0x80000004u;
constexpr uint32_t SHF_ALLOC = 2, SHF_TLS = 0x04000000u, SHF_RPL_ZLIB = 0x08000000u;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
}

void load_rpx(const fs::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) fatalf("cannot open %s", path.string().c_str());
    std::vector<uint8_t> raw((size_t)f.tellg());
    f.seekg(0);
    if (!f.read((char*)raw.data(), (std::streamsize)raw.size())) fatalf("cannot read %s", path.string().c_str());
    if (raw.size() < 0x34 || memcmp(raw.data(), "\x7f" "ELF\x01\x02", 6) != 0)
        fatalf("%s is not an RPX", path.string().c_str());
    g_rpx.entry = be32(&raw[0x18]);
    uint32_t shoff = be32(&raw[0x20]);
    uint16_t shentsize = be16(&raw[0x2E]), shnum = be16(&raw[0x30]);

    std::vector<Shdr> sh(shnum);
    std::vector<std::vector<uint8_t>> data(shnum);
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t* p = &raw[shoff + i * shentsize];
        Shdr& s = sh[i];
        uint32_t* fields = &s.name;
        for (int k = 0; k < 10; k++) fields[k] = be32(p + k * 4);
        if (s.type == SHT_NOBITS || !s.size) continue;
        const uint8_t* src = &raw[s.offset];
        if (s.flags & SHF_RPL_ZLIB) {
            uLongf out = be32(src);
            data[i].resize(out);
            if (uncompress(data[i].data(), &out, src + 4, s.size - 4) != Z_OK)
                fatalf("rpx: failed to inflate section %u", i);
            s.size = (uint32_t)out;
        } else {
            data[i].assign(src, src + s.size);
        }
    }

    g_rpx.text_start = 0xFFFFFFFF; g_rpx.data_start = 0xFFFFFFFF;
    uint32_t highest_data = 0;
    for (uint32_t i = 0; i < shnum; i++) {
        const Shdr& s = sh[i];
        if (!(s.flags & SHF_ALLOC) || !s.size || s.type == SHT_RPL_IMPORTS) continue;
        if (s.addr >= 0xC0000000u) continue;
        if (s.type == SHT_NOBITS) memset(g_mem + s.addr, 0, s.size);
        else memcpy(g_mem + s.addr, data[i].data(), s.size);
        if (s.flags & 4) {
            g_rpx.text_start = std::min(g_rpx.text_start, s.addr);
            g_rpx.text_end = std::max(g_rpx.text_end, s.addr + s.size);
        } else {
            g_rpx.data_start = std::min(g_rpx.data_start, s.addr);
            highest_data = std::max(highest_data, s.addr + s.size);
        }
        if (s.flags & SHF_TLS) { g_rpx.tls_start = s.addr; g_rpx.tls_size = s.size; }
    }
    g_rpx.data_end = highest_data;

    std::vector<uint32_t> symval;
    for (uint32_t i = 0; i < shnum; i++) {
        if (sh[i].type != SHT_SYMTAB) continue;
        const auto& d = data[i];
        for (size_t o = 0; o + 16 <= d.size(); o += 16) {
            uint32_t value = be32(&d[o + 4]);
            uint8_t info = d[o + 12];
            uint16_t shndx = be16(&d[o + 14]);
            if ((info & 0xF) == 3 && shndx < shnum) value = sh[shndx].addr;
            symval.push_back(value);
        }
    }

    size_t applied = 0;
    for (uint32_t i = 0; i < shnum; i++) {
        if (sh[i].type != SHT_RELA) continue;
        const Shdr& target = sh[sh[i].info];
        if (!(target.flags & SHF_ALLOC) || target.addr >= 0xC0000000u) continue;
        const auto& d = data[i];
        for (size_t o = 0; o + 12 <= d.size(); o += 12) {
            uint32_t off = be32(&d[o]), info = be32(&d[o + 4]);
            int32_t addend = (int32_t)be32(&d[o + 8]);
            uint32_t type = info & 0xFF, sym = info >> 8;
            uint32_t S = sym < symval.size() ? symval[sym] : 0;
            uint32_t v = S + (uint32_t)addend;
            switch (type) {
                case 1: wr32(off, v); break;
                case 4: wr16(off, (uint16_t)v); break;
                case 5: wr16(off, (uint16_t)(v >> 16)); break;
                case 6: wr16(off, (uint16_t)((v + 0x8000) >> 16)); break;
                case 68: wr32(off, 1); break;
                case 78: wr32(off, v >= g_rpx.tls_start ? v - g_rpx.tls_start : v); break;
                case 10: {
                    int32_t d = (int32_t)(v - off);
                    uint32_t ins = rd32(off);
                    if (d >= -0x2000000 && d < 0x2000000) wr32(off, (ins & 0xFC000003u) | ((uint32_t)d & 0x03FFFFFCu));
                    else g_rpx.far_branches.push_back({off, v});
                    break;
                }
                default: continue;
            }
            applied++;
        }
    }

    for (uint32_t i = 0; i < shnum; i++) {
        if (sh[i].type == SHT_RPL_FILEINFO && data[i].size() >= 0x30) {
            const uint8_t* fi = data[i].data();
            g_rpx.sda_base = be32(fi + 0x24);
            g_rpx.sda2_base = be32(fi + 0x28);
            g_rpx.stack_size = be32(fi + 0x2C);
        }
    }
    {
        uint16_t shstrndx = be16(&raw[0x32]);
        int32_t symtab = -1, strtab = -1;
        for (uint32_t i = 0; i < shnum; i++) {
            if (sh[i].type == SHT_SYMTAB) symtab = (int32_t)i;
            if (sh[i].type == 3 && i != shstrndx && strtab == -1) strtab = (int32_t)i;
        }
        auto add = [](uint32_t c, const void* p, size_t n) { return (uint32_t)crc32(c, (const Bytef*)p, (uInt)n); };
        uint32_t c = 0;
        static const uint8_t magic[4] = {0x7F, 0x52, 0x50, 0x58};
        c = add(c, magic, 4);
        int32_t count = shnum, names = shstrndx;
        c = add(c, &count, 4); c = add(c, &symtab, 4); c = add(c, &strtab, 4); c = add(c, &names, 4);
        for (uint32_t i = 0; i < shnum; i++) {
            const Shdr& s = sh[i];
            uint32_t fields[6] = {s.name, s.type, s.flags, s.addr, s.size, s.align};
            for (uint32_t v : fields) c = add(c, &v, 4);
            if (s.type != SHT_NOBITS && s.size && !data[i].empty()) c = add(c, data[i].data(), data[i].size());
            g_rpx.sections.push_back({s.addr, s.size, s.type, s.flags});
        }
        g_rpx.patch_crc = c;
    }
    g_mem2_base = (g_rpx.data_end + 0xFFFFF) & ~0xFFFFFu;
    logf("rpx: patch crc %08X", g_rpx.patch_crc);
    logf("rpx: entry %08X text %08X-%08X data %08X-%08X, %zu data relocations, sda %08X sda2 %08X",
         g_rpx.entry, g_rpx.text_start, g_rpx.text_end, g_rpx.data_start, g_rpx.data_end,
         applied, g_rpx.sda_base, g_rpx.sda2_base);
}
