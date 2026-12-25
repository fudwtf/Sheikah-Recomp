#include "mod_patches.h"
#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>

namespace {
constexpr uint32_t kTextStart = 0x02000000, kTextEnd = 0x04400000, kDataStart = 0x10000000, kDataEnd = 0x10600000;
using Bytes = std::map<uint32_t, uint8_t>;

struct Bad { std::string why; };

std::string lower(std::string v) {
    for (auto& c : v) c = (char)tolower((unsigned char)c);
    return v;
}

bool is_patch(const fs::path& p) {
    const std::string e = lower(u8s(p.extension()));
    return e == ".ips" || e == ".pchtxt";
}

std::vector<fs::path> patch_files(const fs::path& mod) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(mod, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() == 0 && it->is_directory(ec)) {
            const std::string n = lower(u8s(it->path().filename()));
            if (n == "content" || n == "romfs" || n == "aoc") it.disable_recursion_pending();
        }
        if (it->is_regular_file(ec) && is_patch(it->path())) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool switch_build_id(const std::string& name) {
    return name.size() >= 32 && name.size() <= 64 &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) { return isxdigit(c); });
}

void put(Bytes& out, uint64_t at, uint8_t v) {
    if (at < kTextStart) at += kTextStart;
    if (!(at >= kTextStart && at < kTextEnd) && !(at >= kDataStart && at < kDataEnd)) {
        char b[64];
        snprintf(b, sizeof b, "address %llX is outside the game", (unsigned long long)at);
        throw Bad{b};
    }
    out[(uint32_t)at] = v;
}

void read_ips(const fs::path& file, Bytes& out) {
    if (switch_build_id(u8s(file.stem()))) throw Bad{"made for the Switch version, whose code cannot run here"};
    std::ifstream f(file, std::ios::binary);
    const std::vector<uint8_t> d{std::istreambuf_iterator<char>(f), {}};
    const bool wide = d.size() > 5 && !memcmp(d.data(), "IPS32", 5);
    if (!wide && (d.size() <= 5 || memcmp(d.data(), "PATCH", 5))) throw Bad{"not an IPS file"};
    size_t p = 5;
    auto take = [&](int n) {
        if (p + n > d.size()) throw Bad{"the file is cut short"};
        uint32_t v = 0;
        while (n--) v = v << 8 | d[p++];
        return v;
    };
    for (;;) {
        const int n = wide ? 4 : 3;
        if (p + n <= d.size() && !memcmp(d.data() + p, wide ? "EEOF" : "EOF", n)) return;
        const uint32_t at = take(n), size = take(2);
        if (size) {
            for (uint32_t i = 0; i < size; i++) put(out, (uint64_t)at + i, (uint8_t)take(1));
        } else {
            const uint32_t run = take(2), v = take(1);
            for (uint32_t i = 0; i < run; i++) put(out, (uint64_t)at + i, (uint8_t)v);
        }
    }
}

void read_pchtxt(const fs::path& file, Bytes& out) {
    std::ifstream f(file);
    std::string line;
    bool on = true;
    int64_t shift = 0;
    int number = 0;
    while (std::getline(f, line)) {
        number++;
        bool quoted = false;
        for (size_t i = 0; i < line.size(); i++) {
            if (line[i] == '"' && (!i || line[i - 1] != '\\')) quoted = !quoted;
            if (!quoted && line.compare(i, 2, "//") == 0) { line.resize(i); break; }
        }
        while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
        size_t i = 0;
        while (i < line.size() && isspace((unsigned char)line[i])) i++;
        line.erase(0, i);
        if (line.empty() || line[0] == '#') continue;
        auto fail = [&](const char* why) { throw Bad{"line " + std::to_string(number) + " " + why}; };
        if (line[0] == '@') {
            const std::string l = lower(line);
            if (l.rfind("@nsobid", 0) == 0 || l.rfind("@nrobid", 0) == 0) throw Bad{"made for the Switch version, whose code cannot run here"};
            if (l.rfind("@enabled", 0) == 0) on = true;
            else if (l.rfind("@disabled", 0) == 0) on = false;
            else if (l.rfind("@stop", 0) == 0) return;
            else if (l.rfind("@flag offset_shift", 0) == 0) shift = strtoll(l.c_str() + 18, nullptr, 0);
            continue;
        }
        if (!on) continue;
        char* rest = nullptr;
        uint64_t at = strtoull(line.c_str(), &rest, 16);
        if (rest == line.c_str() || !isspace((unsigned char)*rest)) fail("does not start with an address");
        at += shift;
        while (isspace((unsigned char)*rest)) rest++;
        if (*rest == '"') {
            for (rest++; *rest && *rest != '"'; rest++) {
                char c = *rest;
                if (c == '\\' && rest[1]) {
                    c = *++rest;
                    c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == '0' ? '\0' : c;
                }
                put(out, at++, (uint8_t)c);
            }
            if (*rest != '"') fail("has text without a closing quote");
            put(out, at, 0);
            continue;
        }
        int half = -1, count = 0;
        for (; *rest; rest++) {
            if (isspace((unsigned char)*rest)) continue;
            if (!isxdigit((unsigned char)*rest)) fail("has something that is not a byte");
            const int v = *rest <= '9' ? *rest - '0' : (*rest | 32) - 'a' + 10;
            if (half < 0) half = v;
            else { put(out, at++, (uint8_t)(half << 4 | v)); half = -1; count++; }
        }
        if (half >= 0 || !count) fail("has half a byte");
    }
}

std::string pack_text(const Bytes& bytes) {
    std::string out;
    char b[64];
    for (auto it = bytes.begin(); it != bytes.end();) {
        const uint32_t at = it->first;
        uint32_t word = 0;
        int n = 0;
        auto e = it;
        for (; n < 4 && e != bytes.end() && e->first == at + n; n++, ++e) word = word << 8 | e->second;
        if (at % 4 == 0 && n == 4) {
            snprintf(b, sizeof b, "0x%08X = .int 0x%08X\n", at, word);
            it = e;
        } else {
            if (at < kDataStart) throw Bad{"it changes only part of an instruction"};
            snprintf(b, sizeof b, "0x%08X = .byte 0x%02X\n", at, it->second);
            ++it;
        }
        out += b;
    }
    return out;
}

void write_rules(const fs::path& dir, std::string title) {
    std::erase_if(title, [](char c) { return c == '\n' || c == '\r' || c == '"'; });
    std::ofstream(dir / "rules.txt", std::ios::binary)
        << "[Definition]\ntitleIds = 00050000101C9300,00050000101C9400,00050000101C9500\nname = " << title
        << "\npath = \"Mods/" << title << " code\"\ndescription = Made from this mod's patch files.\nversion = 6\n";
}
}

std::vector<fs::path> mod_packs_in(const fs::path& patches, const std::string& id, const std::string& name) {
    std::error_code ec;
    if (fs::exists(patches / "rules.txt", ec)) return {patches / "rules.txt"};
    std::vector<fs::path> packs, code;
    for (auto& e : fs::directory_iterator(patches, ec)) {
        if (e.is_directory(ec) && fs::exists(e.path() / "rules.txt", ec)) packs.push_back(e.path() / "rules.txt");
        if (e.is_regular_file(ec) && lower(u8s(e.path().extension())) == ".asm") code.push_back(e.path());
    }
    std::sort(packs.begin(), packs.end());
    if (code.empty()) return packs;
    const fs::path dir = g_cfg.user_root / "cache" / "mod_patches" / u8p(id + "_asm");
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    write_rules(dir, name);
    for (auto& f : code) {
        const std::string file = u8s(f.filename());
        fs::copy_file(f, dir / u8p(lower(file).starts_with("patch_") ? file : "patch_" + file), fs::copy_options::overwrite_existing, ec);
    }
    packs.push_back(dir / "rules.txt");
    return packs;
}

bool mod_patch_present(const fs::path& mod) { return !patch_files(mod).empty(); }

ModPatchResult mod_patch_build(const fs::path& mod, const std::string& id, const std::string& name) {
    ModPatchResult r;
    Bytes bytes;
    for (auto& f : patch_files(mod)) {
        try {
            if (lower(u8s(f.extension())) == ".ips") read_ips(f, bytes);
            else read_pchtxt(f, bytes);
        } catch (const Bad& e) {
            r.problem = u8s(f.filename()) + ": " + e.why;
            return r;
        }
    }
    std::string text;
    try { text = pack_text(bytes); } catch (const Bad& e) { r.problem = e.why; }
    if (r.problem.empty() && bytes.empty()) r.problem = "its patch files change nothing";
    if (!r.problem.empty()) return r;
    const fs::path dir = g_cfg.user_root / "cache" / "mod_patches" / u8p(id);
    std::error_code ec;
    fs::create_directories(dir, ec);
    write_rules(dir, name);
    std::ofstream asm_file(dir / "patch_code.asm", std::ios::binary);
    asm_file << "[ModCode_V208]\nmoduleMatches = 0x6267BFD0\n\n" << text;
    asm_file.close();
    if (!asm_file) { r.problem = "its patches could not be prepared"; return r; }
    r.pack = dir;
    r.bytes = (int)bytes.size();
    return r;
}
