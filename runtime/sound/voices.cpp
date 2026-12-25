#include "core/runtime.h"
#include "menu/ui.h"
#include "game/world_data.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>

namespace {
using Bytes = std::vector<uint8_t>;

Bytes read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

bool write_all(const fs::path& p, const Bytes& d) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)d.data(), (std::streamsize)d.size());
    return f.good();
}

uint32_t get(const Bytes& d, size_t o) { return o + 4 > d.size() ? 0 : (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; }
void put(Bytes& d, size_t o, uint32_t v) {
    if (o + 4 > d.size()) return;
    for (int i = 0; i < 4; i++) d[o + i] = (uint8_t)(v >> (24 - 8 * i));
}
bool tag(const Bytes& d, size_t o, const char* t) { return o + 4 <= d.size() && memcmp(d.data() + o, t, 4) == 0; }

struct Line {
    size_t data = 0, mark = 0;
    std::string name;
};

bool bank_line(const Bytes& d, uint32_t i, Line& out) {
    const uint32_t n = get(d, 12);
    const size_t at = get(d, 16 + n * 4ull + i * 8ull);
    if (i >= n || get(d, 20 + n * 4ull + i * 8ull) != 0xFFFFFFFFu || !tag(d, at, "AMTA")) return false;
    out.data = at + get(d, at + 12);
    out.mark = at + get(d, at + 16);
    const size_t names = at + get(d, at + 24);
    if (!tag(d, out.data, "DATA") || !tag(d, out.mark, "MARK") || !tag(d, names, "STRG")) return false;
    if (out.data + 0x24 > d.size() || out.mark + 12 + get(d, out.mark + 8) * 16ull > d.size()) return false;
    const size_t s = names + 8, e = std::find(d.begin() + std::min(s, d.size()), d.end(), 0) - d.begin();
    if (e >= d.size()) return false;
    out.name.assign(d.begin() + s, d.begin() + e);
    return true;
}

bool keep_subtitles(Bytes& own, const Bytes& voice) {
    if (!tag(own, 0, "BARS") || !tag(voice, 0, "BARS")) return false;
    std::map<std::string, Line> lines;
    Line a;
    for (uint32_t i = 0; i < get(voice, 12); i++) {
        if (!bank_line(voice, i, a)) return false;
        lines.emplace(a.name, a);
    }
    for (uint32_t i = 0; i < get(own, 12); i++) {
        if (!bank_line(own, i, a)) return false;
        const auto it = lines.find(a.name);
        if (it == lines.end()) continue;
        const Line& v = it->second;
        const size_t n = 8 + (size_t)get(voice, v.data + 4);
        if (get(own, a.data + 4) + 8ull != n || a.data + n > own.size() || v.data + n > voice.size()) continue;
        const uint64_t was = get(own, a.data + 0x20), now = get(voice, v.data + 0x20);
        std::copy_n(voice.begin() + v.data, n, own.begin() + a.data);
        if (!was) continue;
        for (uint32_t m = 0; m < get(own, a.mark + 8); m++)
            for (size_t f : {8, 12}) {
                const size_t at = a.mark + 12 + m * 16ull + f;
                put(own, at, (uint32_t)((get(own, at) * now + was / 2) / was));
            }
    }
    return true;
}

fs::path layer_file(const std::string& volume, const std::string& rest) {
    std::error_code ec;
    const fs::path rel = u8p(rest);
    if (volume == "aoc") {
        const fs::path p = g_cfg.dlc_dir / "content" / rel;
        return !g_cfg.dlc_dir.empty() && fs::is_regular_file(p, ec) ? p : fs::path();
    }
    for (const fs::path& root : {g_cfg.update_dir, g_cfg.base_dir})
        if (!root.empty() && fs::is_regular_file(root / "content" / rel, ec)) return root / "content" / rel;
    return {};
}

std::string g_voices;

fs::path made_folder(const std::string& want) { return g_cfg.user_root / "cache" / "voices" / want; }

struct Spoken {
    std::string prefix, folder, tail;
};

bool split_voice(const std::string& rest, Spoken& out) {
    size_t at = rest.compare(0, 6, "Voice/") == 0 ? 0 : rest.find("/Voice/");
    if (at == std::string::npos) return false;
    if (at || rest[0] == '/') at++;
    const size_t folder = at + 6, slash = rest.find('/', folder);
    if (slash == std::string::npos) return false;
    out = {rest.substr(0, folder), rest.substr(folder, slash - folder), rest.substr(slash + 1)};
    return out.folder != "Common";
}

bool ends_with(const std::string& s, const char* e) {
    const size_t n = strlen(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}

fs::path spoken_file(const std::string& want, const std::string& volume, const std::string& rest) {
    Spoken s;
    if (!split_voice(rest, s) || s.folder == want) return {};
    const fs::path voice = layer_file(volume, s.prefix + want + "/" + s.tail);
    if (voice.empty() || !ends_with(s.tail, ".bars")) return voice;
    const fs::path mine = layer_file(volume, rest);
    if (mine.empty()) return voice;
    Bytes own = read_all(mine);
    if (!keep_subtitles(own, read_all(voice))) return voice;
    const fs::path made = made_folder(want) / volume / u8p(rest);
    std::error_code ec;
    if (fs::file_size(made, ec) == own.size() && !ec) return made;
    return write_all(made, own) ? made : voice;
}

fs::path spoken_pack(const std::string& want, const std::string& rest) {
    const fs::path mine = layer_file("content", rest);
    if (mine.empty()) return {};
    Bytes d = read_all(mine);
    if (!tag(d, 0, "SARC") || d.size() < 0x20) return {};
    const uint32_t start = get(d, 12), count = get(d, 0x18) & 0xFFFF;
    const size_t names = 0x20 + count * 16ull + 8;
    if (start > d.size() || names > start) return {};
    Bytes out(d.begin(), d.begin() + start);
    bool changed = false;
    for (uint32_t i = 0; i < count; i++) {
        const size_t node = 0x20 + i * 16ull, at = names + (get(d, node + 4) & 0xFFFFFF) * 4ull;
        const size_t from = start + (size_t)get(d, node + 8), to = start + (size_t)get(d, node + 12);
        const size_t end = std::find(d.begin() + std::min(at, d.size()), d.end(), 0) - d.begin();
        if (to > d.size() || from > to || end >= d.size()) return {};
        Bytes file(d.begin() + from, d.begin() + to);
        Spoken s;
        if (split_voice(std::string(d.begin() + at, d.begin() + end), s) && s.folder != want)
            {
                for (const char* text : {"US", "EU", "JP"}) {
                    const fs::path other = layer_file("content", std::string("Pack/TitleBG_") + text + want.substr(2) + ".pack");
                    if (other.empty()) continue;
                    const Bytes o = read_all(other);
                    const uint32_t ostart = get(o, 12), ocount = get(o, 0x18) & 0xFFFF;
                    for (uint32_t k = 0; k < ocount; k++) {
                        const size_t onode = 0x20 + k * 16ull, oat = 0x20 + ocount * 16ull + 8 + (get(o, onode + 4) & 0xFFFFFF) * 4ull;
                        const size_t oend = std::find(o.begin() + std::min(oat, o.size()), o.end(), 0) - o.begin();
                        const size_t of = ostart + (size_t)get(o, onode + 8), ot = ostart + (size_t)get(o, onode + 12);
                        if (oend >= o.size() || ot > o.size() || of > ot || std::string(o.begin() + oat, o.begin() + oend) != "Voice/" + want + "/" + s.tail) continue;
                        file.assign(o.begin() + of, o.begin() + ot);
                        changed = true;
                    }
                }
            }
        while (out.size() % 0x20) out.push_back(0);
        put(out, node + 8, (uint32_t)out.size() - start);
        out.insert(out.end(), file.begin(), file.end());
        put(out, node + 12, (uint32_t)out.size() - start);
    }
    if (!changed) return {};
    put(out, 8, (uint32_t)out.size());
    const fs::path made = made_folder(want) / "content" / u8p(rest);
    return write_all(made, out) ? made : fs::path();
}

void grow_pack_entries(const std::string& want, const std::string& rest, const fs::path& made, const std::function<void(const std::string&, size_t, size_t)>& grow) {
    const Bytes a = read_all(layer_file("content", rest)), b = read_all(made);
    grow(rest, a.size(), b.size());
    const uint32_t count = get(a, 0x18) & 0xFFFF;
    for (uint32_t i = 0; i < count; i++) {
        const size_t node = 0x20 + i * 16ull, at = 0x20 + count * 16ull + 8 + (get(a, node + 4) & 0xFFFFFF) * 4ull;
        const size_t end = std::find(a.begin() + std::min(at, a.size()), a.end(), 0) - a.begin();
        if (end < a.size()) grow(std::string(a.begin() + at, a.begin() + end), get(a, node + 12) - get(a, node + 8), get(b, node + 12) - get(b, node + 8));
    }
    (void)want;
}

fs::path size_table(const std::string& want, const std::string& rest) {
    const fs::path mine = layer_file("content", rest);
    if (mine.empty()) return {};
    Bytes d = yaz0_unpack(read_all(mine));
    if (!tag(d, 0, "RSTB")) return {};
    const uint32_t count = get(d, 4);
    std::map<uint32_t, size_t> where;
    for (uint32_t i = 0; i < count; i++) where[get(d, 12 + i * 8ull)] = 16 + i * 8ull;
    int raised = 0;
    auto grow = [&](std::string name, size_t was, size_t now) {
        if (now <= was) return;
        if (ends_with(name, ".ssarc")) name.erase(name.size() - 5, 1);
        const auto it = where.find(crc32_of(name));
        if (it == where.end()) return;
        put(d, it->second, get(d, it->second) + (uint32_t)((now - was + 63) & ~31ull));
        raised++;
    };
    std::error_code ec;
    for (const std::string& text : voice_folders(false)) {
        if (text == want) continue;
        for (const fs::path& root : {g_cfg.base_dir, g_cfg.update_dir})
            for (auto& e : fs::directory_iterator(root / "content" / "Voice" / u8p(text), ec)) {
                const std::string file = u8s(e.path().filename());
                if (!ends_with(file, ".bars")) continue;
                const std::string name = "Voice/" + text + "/" + file;
                const fs::path got = spoken_file(want, "content", name), own = layer_file("content", name);
                if (!got.empty() && own == e.path()) grow(name, (size_t)fs::file_size(own, ec), (size_t)fs::file_size(got, ec));
            }
    }
    const std::string pack = "Pack/TitleBG_" + game_language() + ".pack";
    if (const fs::path made = spoken_pack(want, pack); !made.empty()) grow_pack_entries(want, pack, made, grow);
    logf("voices: %s, %d sizes raised", want.c_str(), raised);
    Bytes out = {'Y', 'a', 'z', '0'};
    out.resize(16);
    put(out, 4, (uint32_t)d.size());
    for (size_t i = 0; i < d.size(); i += 8) {
        out.push_back(0xFF);
        for (size_t k = 0; k < 8; k++) out.push_back(i + k < d.size() ? d[i + k] : 0);
    }
    const fs::path made = made_folder(want) / "content" / u8p(rest);
    return write_all(made, out) ? made : fs::path();
}
}

std::vector<std::string> voice_folders(bool complete) {
    std::map<std::string, int> found;
    std::error_code ec;
    for (const fs::path& root : {g_cfg.base_dir, g_cfg.update_dir})
        for (auto& e : fs::directory_iterator(root / "content" / "Voice", ec)) {
            const std::string n = u8s(e.path().filename());
            if (n.size() != 4 || !e.is_directory(ec)) continue;
            for (auto& f : fs::directory_iterator(e.path(), ec)) (void)f, found[n]++;
        }
    std::vector<std::string> out;
    for (auto& [n, files] : found)
        if (files >= 100 || !complete) out.push_back(n);
    return out;
}

void voices_choose() {
    const std::string v = settings().voice_language;
    const auto all = voice_folders();
    g_voices = std::find(all.begin(), all.end(), v) == all.end() ? std::string() : v;
}

fs::path voice_file(const char* volume, const std::string& rest) {
    const std::string& want = g_voices;
    if (want.empty()) return {};
    if (!strcmp(volume, "content")) {
        if (ends_with(rest, "ResourceSizeTable.product.srsizetable")) return size_table(want, rest);
        if (rest == "Pack/TitleBG_" + game_language() + ".pack") return spoken_pack(want, rest);
    }
    return spoken_file(want, volume, rest);
}
