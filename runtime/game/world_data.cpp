#include "world_data.h"
#include "core/runtime.h"
#include "menu/ui.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <memory>
#include <thread>

namespace {
using Bytes = std::vector<uint8_t>;
std::atomic<const WorldData*> g_data{nullptr};

struct Bad {};

struct View {
    const uint8_t* p = nullptr;
    size_t n = 0;
    void need(size_t o, size_t c) const { if (o > n || c > n - o) throw Bad{}; }
    uint8_t u8(size_t o) const { need(o, 1); return p[o]; }
    uint32_t u16(size_t o) const { need(o, 2); return p[o] << 8 | p[o + 1]; }
    uint32_t u32(size_t o) const { need(o, 4); return (uint32_t)p[o] << 24 | p[o + 1] << 16 | p[o + 2] << 8 | p[o + 3]; }
    std::string str(size_t o) const {
        need(o, 1);
        const void* e = memchr(p + o, 0, n - o);
        if (!e) throw Bad{};
        return std::string((const char*)p + o, (const char*)e);
    }
    View sub(size_t o, size_t c) const { need(o, c); return {p + o, c}; }
};

Bytes read_file(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

Bytes unpack(View v) {
    if (v.n < 16 || memcmp(v.p, "Yaz0", 4) != 0) return Bytes(v.p, v.p + v.n);
    const size_t size = v.u32(4);
    if (size > 64u << 20) throw Bad{};
    Bytes out;
    out.reserve(size);
    size_t i = 16;
    while (out.size() < size) {
        const uint8_t code = v.u8(i++);
        for (int bit = 0; bit < 8 && out.size() < size; bit++) {
            if (code & (0x80 >> bit)) { out.push_back(v.u8(i++)); continue; }
            const uint32_t w = v.u16(i);
            i += 2;
            size_t len = w >> 12;
            const size_t back = (w & 0xFFF) + 1;
            len = len ? len + 2 : v.u8(i++) + 0x12u;
            if (back > out.size()) throw Bad{};
            for (; len && out.size() < size; len--) out.push_back(out[out.size() - back]);
        }
    }
    return out;
}

template <class F>
void sarc_each(View v, F fn) {
    if (v.n < 0x20 || memcmp(v.p, "SARC", 4) != 0) throw Bad{};
    const uint32_t data = v.u32(12), count = v.u16(0x1A);
    const size_t nodes = 0x20, names = nodes + 16 * count + 8;
    for (uint32_t i = 0; i < count; i++) {
        const size_t o = nodes + 16 * i;
        fn(v.str(names + (v.u32(o + 4) & 0xFFFFFF) * 4), v.sub(data + v.u32(o + 8), v.u32(o + 12) - v.u32(o + 8)));
    }
}

View sarc_find(View v, const char* want) {
    View found;
    sarc_each(v, [&](const std::string& name, View file) {
        if (!found.p && name.find(want) != std::string::npos) found = file;
    });
    if (!found.p) throw Bad{};
    return found;
}

std::string utf8(View v, size_t o, size_t e) {
    std::string s;
    for (; o + 1 < e; o += 2) {
        const uint32_t c = v.u16(o);
        if (!c) break;
        if (c == 0x0E) { o += 6 + v.u16(o + 6); continue; }
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 63)); }
        else { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    }
    return s;
}

std::map<std::string, std::string> read_messages(View v) {
    std::map<std::string, uint32_t> labels;
    std::vector<std::string> texts;
    for (size_t i = 32; i + 16 <= v.n;) {
        const uint32_t size = v.u32(i + 4);
        const size_t b = i + 16;
        if (!memcmp(v.p + i, "LBL1", 4)) {
            for (uint32_t g = 0, n = v.u32(b); g < n; g++) {
                size_t p = b + v.u32(b + 8 + 8 * g);
                for (uint32_t c = v.u32(b + 4 + 8 * g); c; c--) {
                    const uint8_t len = v.u8(p);
                    const View name = v.sub(p + 1, len);
                    labels[std::string((const char*)name.p, len)] = v.u32(p + 1 + len);
                    p += 5 + len;
                }
            }
        } else if (!memcmp(v.p + i, "TXT2", 4)) {
            const uint32_t n = v.u32(b);
            for (uint32_t k = 0; k < n; k++)
                texts.push_back(utf8(v, b + v.u32(b + 4 + 4 * k), b + (k + 1 < n ? v.u32(b + 8 + 4 * k) : size)));
        }
        i = (b + size + 15) & ~(size_t)15;
    }
    std::map<std::string, std::string> out;
    for (auto& [k, i] : labels)
        if (i < texts.size()) out[k] = texts[i];
    return out;
}

struct Byml {
    View v;
    std::vector<std::string> keys, strings;
    struct Node { uint8_t type = 0; uint32_t value = 0; };
    explicit Byml(View d) : v(d) {
        keys = table(v.u32(4));
        strings = table(v.u32(8));
    }
    std::vector<std::string> table(uint32_t o) const {
        std::vector<std::string> t;
        if (!o) return t;
        for (uint32_t i = 0, n = v.u32(o) & 0xFFFFFF; i < n; i++) t.push_back(v.str(o + v.u32(o + 4 + 4 * i)));
        return t;
    }
    Node root() const { const uint32_t o = v.u32(12); return {v.u8(o), o}; }
    uint32_t size(Node n) const { return n.type == 0xC0 || n.type == 0xC1 ? v.u32(n.value) & 0xFFFFFF : 0; }
    Node at(Node n, uint32_t i) const {
        const uint32_t c = size(n);
        return {v.u8(n.value + 4 + i), v.u32(n.value + 4 + ((c + 3) & ~3u) + 4 * i)};
    }
    Node get(Node n, const char* key) const {
        if (n.type != 0xC1) return {};
        for (uint32_t i = 0, c = size(n); i < c; i++) {
            const uint32_t k = v.u32(n.value + 4 + 8 * i);
            if ((k >> 8) < keys.size() && keys[k >> 8] == key) return {(uint8_t)k, v.u32(n.value + 8 + 8 * i)};
        }
        return {};
    }
    std::string text(Node n) const { return n.type == 0xA0 && n.value < strings.size() ? strings[n.value] : std::string(); }
    float number(Node n) const {
        float f = 0;
        if (n.type == 0xD2) memcpy(&f, &n.value, 4);
        else if (n.type == 0xD1) f = (float)(int32_t)n.value;
        return f;
    }
    void position(Node n, float& x, float& y, float& z) const {
        const Node t = get(n, "Translate");
        x = number(get(t, "X"));
        y = number(get(t, "Y"));
        z = number(get(t, "Z"));
    }
};

const char* kind_of(const std::string& icon) {
    static const char* const kinds[][2] = {{"Tower", "Towers"}, {"Dungeon", "Shrines"}, {"Village", "Towns"}, {"Hatago", "Stables"},
        {"Labo", "Tech labs"}, {"CheckPoint", "Landmarks"}, {"StartPoint", "Landmarks"}, {"Castle", "Landmarks"}};
    for (auto& k : kinds)
        if (icon == k[0]) return k[1];
    return nullptr;
}

void read_items(std::vector<WorldItem>& out, View msg) {
    static const char* const kinds[] = {"WeaponSmallSword", "WeaponLargeSword", "WeaponSpear", "WeaponBow", "WeaponShield", "ArmorHead", "ArmorUpper", "ArmorLower", "Item", "Bullet"};
    std::map<std::string, WorldItem> found;
    for (const char* kind : kinds)
        for (auto& [label, text] : read_messages(sarc_find(msg, ("ActorType/" + std::string(kind) + ".msbt").c_str()))) {
            const size_t cut = label.size() > 5 ? label.size() - 5 : 0;
            if (!cut || label.compare(cut, 5, "_Name") || text.empty()) continue;
            const std::string actor = label.substr(0, cut);
            const bool good = actor.rfind("Weapon_", 0) == 0 || actor.rfind("Armor_", 0) == 0 || actor.rfind("Item_", 0) == 0 || actor.rfind("Animal_Insect_", 0) == 0 ||
                              actor == "BeeHome" || actor == "NormalArrow" || actor == "FireArrow" || actor == "IceArrow" || actor == "ElectricArrow" || actor == "BombArrow_A" ||
                              actor == "AncientArrow";
            if (good && actor.find("Default") == std::string::npos) found[actor] = {actor, text, "", 0};
        }
    const Bytes file = read_file(resolve_guest_path("/vol/content/Actor/ActorInfo.product.sbyml"));
    const Bytes raw = unpack({file.data(), file.size()});
    const Byml b({raw.data(), raw.size()});
    const auto actors = b.get(b.root(), "Actors");
    for (uint32_t i = 0, n = b.size(actors); i < n; i++) {
        const auto a = b.at(actors, i);
        const std::string name = b.text(b.get(a, "name"));
        const auto it = found.find(name);
        if (it == found.end()) continue;
        it->second.set = b.text(b.get(a, "seriesArmorSeriesType"));
        it->second.stars = (int)b.get(a, "armorStarNum").value;
        it->second.life = (int)b.get(a, "generalLife").value;
        out.push_back(it->second);
    }
    std::sort(out.begin(), out.end(), [](const WorldItem& a, const WorldItem& c) { return a.name != c.name ? a.name < c.name : a.stars < c.stars; });
    std::map<std::string, int> same;
    for (auto& i : out)
        if (const int n = same[i.name]++; n && i.stars > 1) i.name += " +" + std::to_string(i.stars - 1);
        else if (n) i.name += " (" + i.actor + ")";
}

std::mutex g_text_mtx;
std::map<std::string, std::string> g_text;

void load() {
    char aoc[96];
    snprintf(aoc, sizeof aoc, "/vol/aoc0005000c%08x/0010/Map/MainField/Static.smubin", (uint32_t)game_title_id());
    Bytes map = read_file(resolve_guest_path(aoc));
    if (map.empty()) map = read_file(resolve_guest_path("/vol/content/Map/MainField/Static.smubin"));
    if (map.empty()) { logf("world: no map file found"); return; }
    auto data = std::make_unique<WorldData>();
    const Bytes raw = unpack({map.data(), map.size()});
    const Byml b({raw.data(), raw.size()});

    std::map<std::string, std::string> names;
    try {
        const Bytes pack = read_file(resolve_guest_path("/vol/content/Pack/Bootup_" + game_language() + ".pack"));
        const View msg = sarc_find({pack.data(), pack.size()}, "Message/Msg_");
        const Bytes texts = unpack(msg);
        names = read_messages(sarc_find({texts.data(), texts.size()}, "StaticMsg/LocationMarker.msbt"));
        {
            std::lock_guard lk(g_text_mtx);
            g_text = names;
        }
        try { read_items(data->items, {texts.data(), texts.size()}); } catch (Bad) { logf("world: the list of items could not be read"); }
        logf("world: %zu items", data->items.size());
    } catch (Bad) { logf("world: place names could not be read"); }

    struct Start { float x, y, z; };
    std::map<std::string, Start> starts;
    const auto sp = b.get(b.root(), "StartPos");
    for (uint32_t i = 0, n = b.size(sp); i < n; i++) {
        Start s{};
        b.position(b.at(sp, i), s.x, s.y, s.z);
        const std::string name = b.text(b.get(b.at(sp, i), "PosName"));
        if (name.empty()) continue;
        starts[name] = s;
        for (const char* safe : {"StartPos_", "Goddess", "OldKorok_", "Warp", "Hatago", "Oasis"})
            if (name.rfind(safe, 0) == 0) { data->starts.push_back({name, b.text(b.get(b.at(sp, i), "Map")), s.x, s.y, s.z}); break; }
    }
    const auto lm = b.get(b.root(), "LocationMarker");
    for (uint32_t i = 0, n = b.size(lm); i < n; i++) {
        const auto e = b.at(lm, i);
        const char* kind = kind_of(b.text(b.get(e, "Icon")));
        const std::string id = b.text(b.get(e, "MessageID"));
        if (!kind || id.empty()) continue;
        WorldPlace p;
        p.kind = kind;
        p.id = id;
        p.name = names.count(id) && !names[id].empty() ? names[id] : id;
        p.flag = b.text(b.get(e, "SaveFlag"));
        b.position(e, p.x, p.y, p.z);
        p.mark_x = p.x;
        p.mark_z = p.z;
        if (auto it = starts.find(b.text(b.get(e, "WarpDestPosName"))); it != starts.end()) {
            p.x = it->second.x;
            p.y = it->second.y;
            p.z = it->second.z;
        } else {
            float best = 200 * 200;
            const WorldPlace label = p;
            for (auto& s : data->starts) {
                const float d = (s.x - label.x) * (s.x - label.x) + (s.z - label.z) * (s.z - label.z);
                if (d >= best) continue;
                best = d;
                p.x = s.x;
                p.y = s.y;
                p.z = s.z;
            }
            p.from_air = best >= 200 * 200;
        }
        data->places.push_back(std::move(p));
    }
    std::sort(data->places.begin(), data->places.end(), [](const WorldPlace& a, const WorldPlace& c) { return a.name < c.name; });
    const auto kl = b.get(b.root(), "KorokLocation");
    for (uint32_t i = 0, n = b.size(kl); i < n; i++) {
        WorldKorok k;
        k.flag = crc32_of(b.text(b.get(b.at(kl, i), "Flag")));
        b.position(b.at(kl, i), k.x, k.y, k.z);
        data->koroks.push_back(k);
    }
    logf("world: %zu places and %zu Koroks from the game's map", data->places.size(), data->koroks.size());
    g_data = data.release();
}
}

uint32_t crc32_of(const std::string& s) {
    uint32_t c = ~0u;
    for (unsigned char ch : s) {
        c ^= ch;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

void world_data_start() {
    std::thread([] {
        try { load(); } catch (Bad) { logf("world: the map file is damaged"); }
    }).detach();
}

const WorldData* world_data() { return g_data; }

std::vector<uint8_t> yaz0_unpack(const std::vector<uint8_t>& d) {
    try {
        return unpack({d.data(), d.size()});
    } catch (const Bad&) {
        return {};
    }
}

struct FontSheet {
    std::vector<uint8_t> first;
    uint32_t width = 0, height = 0;
};

static std::vector<FontSheet> font_sheets() {
    std::vector<FontSheet> out;
    for (const char* region : {"US", "EU", "JP"}) try {
        const Bytes file = read_file(resolve_guest_path("/vol/content/Font/Font_" + std::string(region) + ".sbfarc"));
        const Bytes all = unpack({file.data(), file.size()});
        sarc_each({all.data(), all.size()}, [&](const std::string&, View f) {
            if (f.n < 0x60 || memcmp(f.p, "FFNT", 4) || memcmp(f.p + 0x34, "TGLP", 4)) return;
            const uint32_t size = f.u32(0x40), at = f.u32(0x50);
            if (at > f.n || size > f.n - at) return;
            out.push_back({{f.p + at, f.p + at + size}, f.u16(0x4C), f.u16(0x4E)});
        });
    } catch (...) {
    }
    return out;
}

std::string world_text(const std::string& label) {
    std::lock_guard lk(g_text_mtx);
    auto it = g_text.find(label);
    return it == g_text.end() ? std::string() : it->second;
}

std::vector<IconPicture> icon_pictures() {
    std::vector<IconPicture> out;
    for (auto& f : font_sheets())
        if (f.width == 128 && f.height == 1024) out.push_back({f.first, f.width, f.height, 1});
    struct Known { const char* name; uint32_t size; int code; };
    constexpr Known known[] = {{"Nt_KeyTexA_00", 48, 0xE040}, {"Nt_KeyTexB_00", 48, 0xE041}, {"Nt_KeyTexX_00", 48, 0xE042}, {"Nt_KeyTexY_00", 48, 0xE043},
                               {"Nt_KeyTexL_00", 48, 0xE044}, {"Nt_KeyTexZL_00", 48, 0xE046}, {"Nt_KeyTexLSt_01", 48, 0xE05E}, {"Nt_KeyTexLSt_00", 48, 0xE052},
                               {"ButtonIcon46_00", 46, 0xE049}, {"ButtonIconL46NN_00", 64, 0xE049}};
    try {
        constexpr const char* drawings[] = {"Nt_GamePadIllust_00", "Nt_GamePadIllust_01", "Nt_GamePadIllustS_00", "Nt_GamePadIllustS_01",
                                            "Nt_GamePadIllustS_02", "Nt_GamePadIllustS_03", "Nt_GamePadIllustS_04"};
        const Bytes file = read_file(resolve_guest_path("/vol/content/Pack/Bootup.pack"));
        sarc_each({file.data(), file.size()}, [&](const std::string& name, View pack) {
            if (name != "Layout/Common.sblarc") return;
            const Bytes all = unpack(pack);
            sarc_each({all.data(), all.size()}, [&](const std::string& path, View f) {
                for (auto& k : known)
                    if (path.starts_with("timg/" + std::string(k.name)) && f.n > 0x28 && !memcmp(f.p + f.n - 0x28, "FLIM", 4))
                        out.push_back({{f.p, f.p + f.u32(f.n - 4)}, k.size, k.size, k.code});
                for (int i = 0; i < (int)std::size(drawings); i++)
                    if (path.starts_with("timg/" + std::string(drawings[i]) + "^") && f.n > 0x28)
                        out.push_back({{f.p, f.p + f.u32(f.n - 4)}, f.u16(f.n - 12), f.u16(f.n - 10), 2 + i});
            });
        });
    } catch (...) {
    }
    logf("icons: %zu button pictures known", out.size());
    return out;
}
