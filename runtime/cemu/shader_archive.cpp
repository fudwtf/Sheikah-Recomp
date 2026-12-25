#include "Common/precompiled.h"

#include "core/bridge.h"
#include "menu/ui.h"
#include "os/os.h"
#include "prepare.h"
#include "Cafe/CafeSystem.h"
#include "config/ActiveSettings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

int LatteShaderCache_PrecompilePixelShader(const uint32* regs, const uint8* code, uint32 codeSize, const uint8* unitDims, uint32 unitCount);

namespace {

constexpr uint32_t kUnits = 18;
constexpr uint32_t kPsRegs = 41;
constexpr uint32_t kVsRegs = 52;
constexpr uint32_t kProgramSize = 0x4C;

struct PixelVariant {
    std::array<uint32_t, kPsRegs> regs{};
    std::array<uint8_t, kUnits> dims{};
    const uint8_t* code = nullptr;
    uint32_t size = 0;
};

struct State {
    std::vector<std::vector<uint8_t>> archives;
    std::vector<PixelVariant> variants;
    std::unordered_map<uint64_t, std::pair<const uint8_t*, uint32_t>> code;
    std::deque<std::vector<uint8_t>> owned;
    size_t next = 0;
    int compiled = 0, known = 0, failed = 0;
    std::chrono::steady_clock::time_point start;
};
State* g_state = nullptr;

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

bool yaz0(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    if (n < 16 || memcmp(src, "Yaz0", 4) != 0) {
        out.assign(src, src + n);
        return true;
    }
    uint32_t size = be32(src + 4);
    out.assign(size, 0);
    size_t s = 16, d = 0;
    while (d < size) {
        if (s >= n) return false;
        uint8_t code = src[s++];
        for (int bit = 0; bit < 8 && d < size; bit++) {
            if (code & (0x80 >> bit)) {
                if (s >= n) return false;
                out[d++] = src[s++];
                continue;
            }
            if (s + 1 >= n) return false;
            uint8_t b1 = src[s], b2 = src[s + 1];
            s += 2;
            size_t dist = (size_t(b1 & 0xF) << 8 | b2) + 1;
            size_t len = b1 >> 4;
            if (len == 0) {
                if (s >= n) return false;
                len = size_t(src[s++]) + 0x12;
            } else {
                len += 2;
            }
            if (dist > d) return false;
            for (; len && d < size; len--, d++) out[d] = out[d - dist];
        }
    }
    return true;
}

bool sarc_files(const std::vector<uint8_t>& data, std::string_view suffix, std::vector<std::pair<std::string, std::vector<uint8_t>>>& out) {
    const uint8_t* p = data.data();
    if (data.size() < 0x20 || memcmp(p, "SARC", 4) != 0 || be16(p + 6) != 0xFEFF) return false;
    uint32_t dataOff = be32(p + 0xC);
    const uint8_t* sfat = p + 0x14;
    if (memcmp(sfat, "SFAT", 4) != 0) return false;
    uint16_t count = be16(sfat + 6);
    const uint8_t* nodes = sfat + 0xC;
    const uint8_t* sfnt = nodes + count * 16;
    if (size_t(sfnt + 8 - p) > data.size() || memcmp(sfnt, "SFNT", 4) != 0) return false;
    const uint8_t* names = sfnt + 8;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* node = nodes + i * 16;
        uint32_t attr = be32(node + 4), start = be32(node + 8), end = be32(node + 12);
        if (!(attr & 0x01000000)) continue;
        const char* name = (const char*)names + (attr & 0xFFFF) * 4;
        std::string_view nv(name, strnlen(name, 256));
        if (nv.size() < suffix.size() || nv.substr(nv.size() - suffix.size()) != suffix) continue;
        if (size_t(dataOff) + end > data.size() || start > end) return false;
        std::vector<uint8_t> file;
        if (!yaz0(p + dataOff + start, end - start, file)) return false;
        out.emplace_back(std::string(nv), std::move(file));
    }
    return true;
}

struct Fsha {
    const std::vector<uint8_t>& d;
    bool in(size_t o, size_t n) const { return o && o + n <= d.size(); }
    uint32_t u32(size_t o) const { return be32(d.data() + o); }
    uint16_t u16(size_t o) const { return be16(d.data() + o); }
    size_t off(size_t o) const {
        int32_t v = int32_t(u32(o));
        return v ? size_t(int64_t(o) + v) : 0;
    }
    template <class F> bool dict(size_t o, F&& f) const {
        if (!in(o, 8)) return false;
        int32_t n = int32_t(u32(o + 4));
        if (n < 0 || !in(o + 8, size_t(n + 1) * 16)) return false;
        for (int32_t i = 1; i <= n; i++)
            if (!f(off(o + 8 + i * 16 + 12))) return false;
        return true;
    }
};

uint8_t latte_dim(uint8_t gx2Type) {
    switch (gx2Type) {
    case 0: return 0;
    case 3: return 2;
    case 4: case 13: return 3;
    case 10: case 12: return 5;
    default: return 1;
    }
}

uint64_t fnv(const uint8_t* p, uint32_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ n;
}

bool collect(const std::vector<uint8_t>& data, std::unordered_set<std::string>& seen, std::vector<PixelVariant>& out,
             std::unordered_map<uint64_t, std::pair<const uint8_t*, uint32_t>>& index) {
    Fsha f{data};
    if (data.size() < 0x40 || memcmp(data.data(), "FSHA", 4) != 0) return false;
    if (data[4] < 3 || (data[4] == 3 && data[5] < 5)) return false;
    if (f.u16(0x26) & 0x20) return false;
    return f.dict(f.off(0x2C), [&](size_t model) {
        if (!f.in(model, 0x5C)) return false;
        uint16_t programs = f.u16(model + 6);
        size_t samplerDict = f.off(model + 0x2C + 7 * 4);
        size_t programArray = f.off(model + 0x2C + 11 * 4);
        std::array<uint8_t, 256> samplerType{};
        samplerType.fill(1);
        if (samplerDict && !f.dict(samplerDict, [&](size_t s) {
                if (!f.in(s, 4)) return false;
                samplerType[data[s]] = data[s + 1];
                return true;
            }))
            return false;
        if (!f.in(programArray, size_t(programs) * kProgramSize)) return false;
        for (uint32_t i = 0; i < programs; i++) {
            size_t prog = programArray + i * kProgramSize;
            size_t vs = f.off(prog + 0x34);
            if (vs && f.in(vs, kVsRegs * 4 + 8)) {
                uint32_t vsSize = f.u32(vs + kVsRegs * 4);
                size_t vsCode = f.off(vs + kVsRegs * 4 + 4);
                if (vsSize && f.in(vsCode, vsSize)) index.emplace(fnv(data.data() + vsCode, vsSize), std::make_pair(data.data() + vsCode, vsSize));
            }
            size_t ps = f.off(prog + 0x40);
            if (!ps) continue;
            if (!f.in(ps, kPsRegs * 4 + 12)) return false;
            PixelVariant v;
            for (uint32_t r = 0; r < kPsRegs; r++) v.regs[r] = f.u32(ps + r * 4);
            v.size = f.u32(ps + kPsRegs * 4);
            size_t code = f.off(ps + kPsRegs * 4 + 4);
            if (!v.size || !f.in(code, v.size)) continue;
            v.code = data.data() + code;
            index.emplace(fnv(v.code, v.size), std::make_pair(v.code, v.size));
            v.dims.fill(1);
            uint8_t samplers = data[prog + 2];
            size_t locations = f.off(prog + 0x2C);
            if (samplers && !f.in(locations, size_t(samplers) * 4)) return false;
            for (uint32_t s = 0; s < samplers; s++) {
                int8_t unit = int8_t(data[locations + s * 4 + 2]);
                if (unit >= 0 && unit < int8_t(kUnits)) v.dims[unit] = latte_dim(samplerType[s]);
            }
            std::string key((const char*)v.code, v.size);
            key.append((const char*)v.regs.data(), sizeof(v.regs));
            key.append((const char*)v.dims.data(), v.dims.size());
            if (seen.insert(std::move(key)).second) out.push_back(v);
        }
        return true;
    });
}

bool read_file(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    out.resize((size_t)f.tellg());
    f.seekg(0);
    return out.empty() || (bool)f.read((char*)out.data(), (std::streamsize)out.size());
}

using LeafFn = std::function<bool(const std::string&, const std::vector<uint8_t>&)>;

bool expand(const std::string& name, std::vector<uint8_t> data, const std::vector<std::string>* only, const LeafFn& leaf, int depth = 0) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> members;
    if (depth < 4 && sarc_files(data, "", members)) {
        data = {};
        for (auto& [member, bytes] : members) {
            std::string child = name + "|" + member;
            if (only && std::none_of(only->begin(), only->end(), [&](auto& w) { return w.starts_with(child); })) continue;
            if (!expand(child, std::move(bytes), only, leaf, depth + 1)) return false;
        }
        return true;
    }
    return leaf(name, data);
}

bool expand_file(const std::filesystem::path& file, const std::string& guest, const std::vector<std::string>* only, const LeafFn& leaf) {
    std::vector<uint8_t> raw, data;
    if (!read_file(file, raw) || !yaz0(raw.data(), raw.size(), data)) return true;
    raw = {};
    return expand(guest, std::move(data), only, leaf);
}

void add_owned(const uint8_t* p, uint32_t size, uint64_t hash) {
    auto& buf = g_state->owned.emplace_back(p, p + size);
    g_state->code.emplace(hash, std::make_pair(buf.data(), size));
}

}

static std::filesystem::path shader_note(const char* name) { return ActiveSettings::GetCachePath("{}", name); }

std::string shaders_precompiled() {
    std::ifstream f(shader_note("precompiled.txt"));
    std::string line;
    std::getline(f, line);
    return line;
}

bool shaders_ask_again() {
    std::ofstream f(shader_note("precompile.now"));
    return (bool)f;
}

void shaders_clear_if_asked() {
    std::error_code ec;
    if (!std::filesystem::remove(shader_note("precompile.now"), ec)) return;
    prepare_everything_now();
    for (auto& e : std::filesystem::directory_iterator(ActiveSettings::GetCachePath("shaderCache/precompiled"), ec))
        if (e.path().extension() == ".bin") std::filesystem::remove(e.path(), ec);
    logf("shader archive: every shader is compiled again");
}

sint32 SheikahShaderArchive_Begin() {
    auto start = std::chrono::steady_clock::now();
    std::filesystem::path pack = resolve_guest_path("/vol/content/Pack/Bootup_Graphics.pack");
    std::vector<uint8_t> raw, sarc;
    if (!read_file(pack, raw) || !yaz0(raw.data(), raw.size(), sarc)) {
        logf("shader archive: cannot read %s", pack.string().c_str());
        return 0;
    }
    raw.clear();
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    if (!sarc_files(sarc, ".sbfsha", files)) {
        logf("shader archive: %s is not a SARC archive", pack.string().c_str());
        return 0;
    }
    sarc.clear();
    auto* st = new State;
    std::unordered_set<std::string> seen;
    for (auto& [name, data] : files) {
        st->archives.push_back(std::move(data));
        size_t before = st->variants.size();
        if (!collect(st->archives.back(), seen, st->variants, st->code)) {
            logf("shader archive: %s: unsupported or damaged", name.c_str());
            st->variants.resize(before);
        }
    }
    st->start = start;
    logf("shader archive: %zu pixel shader variants, %zu programs in %zu archives (%.0f ms)", st->variants.size(), st->code.size(), files.size(),
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    if (getenv("SHEIKAH_NO_ARCHIVE_SHADERS") || !prepare_everything()) st->variants.clear();
    if (st->code.empty()) {
        delete st;
        return 0;
    }
    g_state = st;
    return sint32(st->variants.size());
}

struct SheikahCodeRef { uint64 hash; uint32 size; std::string source; uint32 offset; };

void SheikahShaderArchive_Locate(const std::map<uint64, std::vector<uint8>>& missing, std::vector<SheikahCodeRef>& found) {
    if (!g_state) return;
    std::unordered_multimap<uint64_t, const std::pair<const uint64, std::vector<uint8>>*> heads;
    for (auto& m : missing)
        if (m.second.size() >= 8) heads.emplace(*(const uint64_t*)m.second.data(), &m);
    std::unordered_set<uint64_t> done;
    std::vector<std::string> files = {"/vol/content/Pack/Bootup.pack", "/vol/content/Pack/Bootup_Graphics.pack", "/vol/content/Pack/Title.pack",
                                      "/vol/content/Pack/TitleBG.pack"};
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(resolve_guest_path("/vol/content/Effect"), ec))
        files.push_back("/vol/content/Effect/" + e.path().filename().string());
    for (auto& guest : files) {
        if (done.size() == heads.size()) break;
        expand_file(resolve_guest_path(guest), guest, nullptr, [&](const std::string& name, const std::vector<uint8_t>& d) {
            for (size_t o = 0; o + 8 <= d.size(); o += 4) {
                auto range = heads.equal_range(*(const uint64_t*)(d.data() + o));
                for (auto it = range.first; it != range.second; ++it) {
                    auto& [hash, code] = *it->second;
                    if (done.count(hash) || o + code.size() > d.size() || memcmp(d.data() + o, code.data(), code.size()) != 0) continue;
                    done.insert(hash);
                    add_owned(code.data(), uint32_t(code.size()), hash);
                    found.push_back({hash, uint32_t(code.size()), name, uint32_t(o)});
                }
            }
            return done.size() < heads.size();
        });
    }
}

void SheikahShaderArchive_LoadSources(const std::vector<SheikahCodeRef>& refs) {
    if (!g_state) return;
    auto start = std::chrono::steady_clock::now();
    std::map<std::string, std::vector<const SheikahCodeRef*>> byLeaf;
    for (auto& r : refs)
        if (!g_state->code.count(r.hash)) byLeaf[r.source].push_back(&r);
    std::map<std::string, std::vector<std::string>> byFile;
    for (auto& [leaf, list] : byLeaf) byFile[leaf.substr(0, leaf.find('|'))].push_back(leaf);
    std::vector<const std::pair<const std::string, std::vector<std::string>>*> files;
    for (auto& f : byFile) files.push_back(&f);
    std::mutex mtx;
    std::atomic<size_t> next{0};
    size_t loaded = 0;
    auto work = [&] {
        for (size_t i; (i = next++) < files.size();) {
            const auto& [file, wanted] = *files[i];
            size_t missing = 0;
            for (auto& leaf : wanted) missing += byLeaf.at(leaf).size();
            const std::filesystem::path places[] = {resolve_guest_path(file), unmodded_guest_path(file)};
            for (int p = 0; p < 2 && missing && (!p || places[0] != places[1]); p++)
                expand_file(places[p], file, &wanted, [&](const std::string& name, const std::vector<uint8_t>& d) {
                    const auto it = byLeaf.find(name);
                    if (it == byLeaf.end()) return true;
                    for (auto* r : it->second) {
                        if (size_t(r->offset) + r->size > d.size() || fnv(d.data() + r->offset, r->size) != r->hash) continue;
                        std::lock_guard lk(mtx);
                        if (g_state->code.count(r->hash)) continue;
                        add_owned(d.data() + r->offset, r->size, r->hash);
                        loaded++;
                        missing--;
                    }
                    return true;
                });
        }
    };
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u); i++) threads.emplace_back(work);
    for (auto& t : threads) t.join();
    logf("shader archive: %zu of %zu programs loaded from %zu other game files (%.0f ms)", loaded, refs.size(), byFile.size(),
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

uint64 SheikahShaderArchive_Hash(const uint8* data, uint32 size) { return fnv(data, size); }

const uint8* SheikahShaderArchive_FindCode(uint64 hash, uint32 size) {
    if (!g_state) return nullptr;
    auto it = g_state->code.find(hash);
    return it != g_state->code.end() && it->second.second == size ? it->second.first : nullptr;
}

std::filesystem::path SheikahShaderArchive_SeedPath(const char* name, bool write) {
    if (const char* dir = getenv(write ? "SHEIKAH_WRITE_SEED" : "SHEIKAH_SEED_DIR")) return std::filesystem::path(dir) / name;
    if (write) return {};
    return os::beside("seed") / name;
}

bool SheikahShaderArchive_Next() {
    if (!g_state || g_state->next >= g_state->variants.size()) return false;
    const PixelVariant& v = g_state->variants[g_state->next++];
    int r = LatteShaderCache_PrecompilePixelShader(v.regs.data(), v.code, v.size, v.dims.data(), kUnits);
    (r > 0 ? g_state->compiled : r == 0 ? g_state->known : g_state->failed)++;
    return true;
}

void SheikahShaderArchive_End() {
    if (!g_state) return;
    logf("shader archive: %d compiled, %d already cached, %d failed (%.0f ms)", g_state->compiled, g_state->known, g_state->failed,
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_state->start).count());
    if (!g_state->variants.empty() && (g_state->compiled || shaders_precompiled().empty())) {
        char date[32] = {};
        const time_t now = time(nullptr);
        strftime(date, sizeof date, "%Y-%m-%d", localtime(&now));
        std::ofstream(shader_note("precompiled.txt")) << g_state->variants.size() << " shaders, " << date << "\n";
    }
    delete g_state;
    g_state = nullptr;
}
