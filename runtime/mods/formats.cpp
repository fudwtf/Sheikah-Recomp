#include "formats.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <set>
#include <unordered_map>

namespace formats {
namespace {
struct Reader {
    const Bytes& d;
    bool little = false;
    void need(size_t at, size_t n) const { if (at > d.size() || n > d.size() - at) throw Unreadable{"it is cut short"}; }
    uint8_t u8(size_t at) const { need(at, 1); return d[at]; }
    uint16_t u16(size_t at) const { need(at, 2); return little ? d[at] | d[at + 1] << 8 : d[at] << 8 | d[at + 1]; }
    uint32_t u32(size_t at) const {
        need(at, 4);
        const uint32_t a = d[at], b = d[at + 1], c = d[at + 2], e = d[at + 3];
        return little ? a | b << 8 | c << 16 | e << 24 : a << 24 | b << 16 | c << 8 | e;
    }
    uint64_t u64(size_t at) const { return (uint64_t)u32(at) << 32 | u32(at + 4); }
    std::string text(size_t at) const {
        need(at, 1);
        const void* end = memchr(d.data() + at, 0, d.size() - at);
        if (!end) throw Unreadable{"it is cut short"};
        return {(const char*)d.data() + at, (const char*)end};
    }
    Bytes part(size_t at, size_t n) const { need(at, n); return {d.begin() + at, d.begin() + at + n}; }
};

struct Writer {
    Bytes d;
    bool little = false;
    size_t at() const { return d.size(); }
    void u8(uint32_t v) { d.push_back((uint8_t)v); }
    void u16(uint32_t v) { d.resize(d.size() + 2); set16(d.size() - 2, v); }
    void u32(uint32_t v) { d.resize(d.size() + 4); set32(d.size() - 4, v); }
    void set16(size_t at, uint32_t v) { d[at + little] = (uint8_t)(v >> 8); d[at + !little] = (uint8_t)v; }
    void set32(size_t at, uint32_t v) { for (int i = 0; i < 4; i++) d[at + (little ? i : 3 - i)] = (uint8_t)(v >> 8 * i); }
    void add(const Bytes& b) { d.insert(d.end(), b.begin(), b.end()); }
    void add(std::string_view s) { d.insert(d.end(), s.begin(), s.end()); }
    void align(size_t n, uint8_t fill = 0) { while (d.size() % n) d.push_back(fill); }
};

uint32_t crc(std::string_view s) { return (uint32_t)crc32(0, (const Bytef*)s.data(), (uInt)s.size()); }
}

uint32_t name_hash(std::string_view s) { return crc(s); }

bool starts_with(const Bytes& d, const char* magic) {
    const size_t n = strlen(magic);
    return d.size() >= n && !memcmp(d.data(), magic, n);
}

uint32_t unpacked_size(const Bytes& d) { return starts_with(d, "Yaz0") ? Reader{d}.u32(4) : (uint32_t)d.size(); }

Bytes unpack(const Bytes& d) {
    if (!starts_with(d, "Yaz0")) return d;
    const size_t size = Reader{d}.u32(4);
    if (size > 256u << 20) throw Unreadable{"it is too big"};
    Bytes out(size);
    size_t in = 16, to = 0;
    const auto next = [&] { if (in >= d.size()) throw Unreadable{"it is cut short"}; return d[in++]; };
    while (to < size) {
        const uint8_t flags = next();
        for (int bit = 7; bit >= 0 && to < size; bit--) {
            if (flags >> bit & 1) { out[to++] = next(); continue; }
            const uint32_t a = next(), b = next();
            const size_t back = ((a & 15) << 8 | b) + 1;
            size_t n = a >> 4 ? (a >> 4) + 2 : next() + 18u;
            if (back > to) throw Unreadable{"it is damaged"};
            for (; n && to < size; n--, to++) out[to] = out[to - back];
        }
    }
    return out;
}

Bytes pack(const Bytes& d) {
    constexpr size_t kReach = 4096, kLongest = 273, kTries = 24;
    Writer w;
    w.add(std::string_view("Yaz0"));
    w.u32((uint32_t)d.size());
    w.u32(0);
    w.u32(0);
    w.d.reserve(d.size() / 2 + 64);
    std::vector<int32_t> head(1 << 15, -1), before(d.size(), -1);
    const auto key = [&](size_t i) { return ((d[i] << 16 | d[i + 1] << 8 | d[i + 2]) * 0x9E3779B1u) >> 17; };
    const auto note = [&](size_t i) {
        if (i + 3 > d.size()) return;
        const uint32_t k = key(i);
        before[i] = head[k];
        head[k] = (int32_t)i;
    };
    for (size_t i = 0; i < d.size();) {
        const size_t flags = w.at();
        w.u8(0);
        for (int bit = 7; bit >= 0 && i < d.size(); bit--) {
            size_t best = 0, from = 0;
            if (i + 3 <= d.size()) {
                const size_t most = std::min(kLongest, d.size() - i);
                int32_t at = head[key(i)];
                for (size_t tries = 0; at >= 0 && i - at <= kReach && tries < kTries && best < most; tries++, at = before[at]) {
                    size_t n = 0;
                    while (n < most && d[at + n] == d[i + n]) n++;
                    if (n > best) best = n, from = at;
                }
            }
            if (best < 3) {
                w.d[flags] |= 1 << bit;
                note(i);
                w.u8(d[i++]);
                continue;
            }
            const size_t back = i - from - 1;
            if (best < 18) w.u8((uint32_t)((best - 2) << 4 | back >> 8)), w.u8((uint32_t)back);
            else w.u8((uint32_t)(back >> 8)), w.u8((uint32_t)back), w.u8((uint32_t)(best - 18));
            for (size_t n = 0; n < best; n++) note(i++);
        }
    }
    return std::move(w.d);
}

bool made_for_switch(const Bytes& d) {
    if (d.size() < 16) return false;
    if (starts_with(d, "FRES    ") || starts_with(d, "YB")) return true;
    if (starts_with(d, "SARC")) return d[6] == 0xFF;
    return starts_with(d, "RSTB") && d[7] == 0 && d[6] != 0;
}

Archive::File* Archive::find(const std::string& name) {
    const auto bare = [](std::string_view n) { return n.starts_with('/') ? n.substr(1) : n; };
    const auto it = std::find_if(files.begin(), files.end(), [&, want = bare(name)](const File& f) { return bare(f.name) == want; });
    return it == files.end() ? nullptr : &*it;
}

Archive read_archive(const Bytes& d) {
    if (!starts_with(d, "SARC") || made_for_switch(d)) throw Unreadable{"it is not a Wii U archive"};
    const Reader r{d};
    const uint32_t data = r.u32(12), count = r.u16(0x1A), names = 0x28 + 16 * count;
    Archive a;
    for (uint32_t i = 0; i < count; i++) {
        const size_t node = 0x20 + 16 * i;
        const uint32_t name = r.u32(node + 4), from = data + r.u32(node + 8), to = data + r.u32(node + 12);
        if (to < from || !(name >> 24)) throw Unreadable{"it is damaged"};
        a.files.push_back({r.text(names + (name & 0xFFFFFF) * 4), r.part(from, to - from), std::clamp(from & -from, 4u, 0x2000u)});
    }
    return a;
}

Bytes write_archive(const Archive& a) {
    constexpr uint32_t kMultiplier = 0x65;
    std::vector<std::pair<uint32_t, const Archive::File*>> order;
    for (auto& f : a.files) {
        uint32_t h = 0;
        for (signed char c : f.name) h = h * kMultiplier + c;
        order.emplace_back(h, &f);
    }
    std::sort(order.begin(), order.end(), [](auto& x, auto& y) { return x.first != y.first ? x.first < y.first : x.second->name < y.second->name; });
    uint32_t widest = 4;
    for (auto& f : a.files) widest = std::max(widest, f.align);
    Writer w;
    w.add(std::string_view("SARC\0\x14\xFE\xFF", 8));
    for (int i = 0; i < 2; i++) w.u32(0);
    w.u32(0x01000000);
    w.add(std::string_view("SFAT\0\x0C", 6));
    w.u16((uint32_t)order.size());
    w.u32(kMultiplier);
    w.d.resize(w.at() + 16 * order.size());
    w.add(std::string_view("SFNT\0\x08\0\0", 8));
    const size_t names = w.at();
    for (size_t i = 0; i < order.size(); i++) {
        w.set32(0x20 + 16 * i, order[i].first);
        const uint32_t twin = i && order[i - 1].first == order[i].first ? 2 : 1;
        w.set32(0x24 + 16 * i, twin << 24 | (uint32_t)(w.at() - names) / 4);
        w.add(order[i].second->name);
        w.u8(0);
        w.align(4);
    }
    w.align(widest);
    const size_t data = w.at();
    w.set32(12, (uint32_t)data);
    for (size_t i = 0; i < order.size(); i++) {
        w.align(order[i].second->align);
        w.set32(0x28 + 16 * i, (uint32_t)(w.at() - data));
        w.add(order[i].second->data);
        w.set32(0x2C + 16 * i, (uint32_t)(w.at() - data));
    }
    w.set32(8, (uint32_t)w.at());
    return std::move(w.d);
}

namespace {
struct TreeReader {
    Reader r;
    std::vector<std::string> keys, texts;

    std::vector<std::string> table(uint32_t at) const {
        std::vector<std::string> out;
        if (!at) return out;
        if (r.u8(at) != 0xC2) throw Unreadable{"it is damaged"};
        for (uint32_t i = 0, n = r.u32(at) & 0xFFFFFF; i < n; i++) out.push_back(r.text(at + r.u32(at + 4 + 4 * i)));
        return out;
    }

    Tree value(uint8_t type, uint32_t v, int depth) const {
        Tree t;
        t.type = type;
        switch (type) {
        case Tree::Text:
            if (v >= texts.size()) throw Unreadable{"it is damaged"};
            t.text = texts[v];
            break;
        case Tree::List: case Tree::Map: return holder(v, depth + 1);
        case Tree::Bool: case Tree::Int: case Tree::Float: case Tree::Uint: t.bits = v; break;
        case Tree::Long: case Tree::Ulong: case Tree::Double: t.bits = r.u64(v); break;
        case Tree::None: break;
        default: throw Unreadable{"it holds a kind of value that is not known"};
        }
        return t;
    }

    Tree holder(uint32_t at, int depth) const {
        if (depth > 64) throw Unreadable{"it is damaged"};
        Tree t;
        t.type = r.u8(at);
        const uint32_t n = r.u32(at) & 0xFFFFFF;
        r.need(at + 4, (size_t)n * 4);
        if (t.type == Tree::List) {
            const uint32_t values = at + 4 + ((n + 3) & ~3u);
            t.list.reserve(n);
            for (uint32_t i = 0; i < n; i++) t.list.push_back(value(r.u8(at + 4 + i), r.u32(values + 4 * i), depth));
        } else if (t.type == Tree::Map) {
            for (uint32_t i = 0; i < n; i++) {
                const uint32_t head = r.u32(at + 4 + 8 * i);
                if (head >> 8 >= keys.size()) throw Unreadable{"it is damaged"};
                t.map.emplace_hint(t.map.end(), keys[head >> 8], value((uint8_t)head, r.u32(at + 8 + 8 * i), depth));
            }
        } else throw Unreadable{"it is damaged"};
        return t;
    }
};

struct TreeWriter {
    Writer w;
    std::map<std::string, uint32_t> keys, texts;
    std::unordered_map<std::string, uint32_t> made;

    void collect(const Tree& t) {
        if (t.type == Tree::Text) texts.emplace(t.text, 0);
        for (auto& c : t.list) collect(c);
        for (auto& [k, c] : t.map) keys.emplace(k, 0), collect(c);
    }

    uint32_t table(std::map<std::string, uint32_t>& names) {
        if (names.empty()) return 0;
        const uint32_t at = (uint32_t)w.at();
        w.u32(0xC2000000 | (uint32_t)names.size());
        const size_t offsets = w.at();
        w.d.resize(offsets + 4 * (names.size() + 1));
        uint32_t i = 0;
        for (auto& [name, index] : names) {
            index = i;
            w.set32(offsets + 4 * i++, (uint32_t)w.at() - at);
            w.add(name);
            w.u8(0);
        }
        w.set32(offsets + 4 * i, (uint32_t)w.at() - at);
        w.align(4);
        return at;
    }

    uint32_t once(Writer& part) {
        const std::string key(part.d.begin(), part.d.end());
        const auto [it, fresh] = made.try_emplace(key, (uint32_t)w.at());
        if (fresh) w.add(part.d);
        return it->second;
    }

    uint32_t value(const Tree& t) {
        switch (t.type) {
        case Tree::Text: return texts.at(t.text);
        case Tree::List: case Tree::Map: return holder(t);
        case Tree::Long: case Tree::Ulong: case Tree::Double: {
            Writer part;
            part.u32((uint32_t)(t.bits >> 32));
            part.u32((uint32_t)t.bits);
            return once(part);
        }
        default: return (uint32_t)t.bits;
        }
    }

    uint32_t holder(const Tree& t) {
        Writer part;
        if (t.type == Tree::List) {
            part.u32(0xC0000000 | (uint32_t)t.list.size());
            for (auto& c : t.list) part.u8(c.type);
            part.align(4);
            for (auto& c : t.list) part.u32(value(c));
        } else {
            part.u32(0xC1000000 | (uint32_t)t.map.size());
            for (auto& [k, c] : t.map) {
                part.u32(keys.at(k) << 8 | c.type);
                part.u32(value(c));
            }
        }
        return once(part);
    }
};
}

TreeFile read_tree(const Bytes& d) {
    if (!starts_with(d, "BY")) throw Unreadable{"it is not a Wii U data file"};
    TreeReader r{{d}, {}, {}};
    TreeFile f;
    f.version = r.r.u16(2);
    if (f.version < 2 || f.version > 4) throw Unreadable{"its version is not known"};
    r.keys = r.table(r.r.u32(4));
    r.texts = r.table(r.r.u32(8));
    if (const uint32_t root = r.r.u32(12)) f.root = r.holder(root, 0);
    return f;
}

Bytes write_tree(const TreeFile& f) {
    TreeWriter t;
    t.collect(f.root);
    t.w.add(std::string_view("BY"));
    t.w.u16(f.version);
    for (int i = 0; i < 3; i++) t.w.u32(0);
    t.w.set32(4, t.table(t.keys));
    t.w.set32(8, t.table(t.texts));
    if (f.root.type != Tree::None) t.w.set32(12, t.holder(f.root));
    return std::move(t.w.d);
}

namespace {
enum : uint8_t { kText32 = 7, kText64 = 8, kInts = 13, kFloats = 14, kText256 = 15, kUints = 18, kBinary = 19, kText = 20, kTypes = 21 };
bool is_text(uint8_t t) { return t == kText32 || t == kText64 || t == kText256 || t == kText; }
bool is_array(uint8_t t) { return t == kInts || t == kFloats || t == kUints || t == kBinary; }
constexpr uint16_t kValueSize[kTypes] = {4, 4, 4, 8, 12, 16, 16, 0, 0, 128, 256, 384, 512, 0, 0, 0, 16, 4, 0, 0, 0};

struct ParamsReader {
    Reader r;

    Params::Value value(size_t at) const {
        const uint32_t where = r.u32(at + 4);
        Params::Value v;
        v.type = (uint8_t)(where >> 24);
        if (v.type >= kTypes) throw Unreadable{"it holds a kind of value that is not known"};
        const size_t data = at + (where & 0xFFFFFF) * 4;
        if (is_text(v.type)) {
            const std::string s = r.text(data);
            v.data.assign(s.begin(), s.end());
            v.data.push_back(0);
        } else if (is_array(v.type)) v.data = r.part(data, (size_t)r.u32(data - 4) * (v.type == kBinary ? 1 : 4));
        else v.data = r.part(data, kValueSize[v.type]);
        return v;
    }

    Params::Group group(size_t at, int depth) const {
        if (depth > 32) throw Unreadable{"it is damaged"};
        Params::Group g;
        const size_t groups = at + r.u16(at + 4) * 4, objects = at + r.u16(at + 8) * 4;
        for (uint32_t i = 0, n = r.u16(at + 6); i < n; i++) g.groups.emplace_back(r.u32(groups + 12 * i), group(groups + 12 * i, depth + 1));
        for (uint32_t i = 0, n = r.u16(at + 10); i < n; i++) {
            const size_t o = objects + 8 * i, params = o + r.u16(o + 4) * 4;
            Params::Object object;
            for (uint32_t p = 0, m = r.u16(o + 6); p < m; p++) object.emplace_back(r.u32(params + 8 * p), value(params + 8 * p));
            g.objects.emplace_back(r.u32(o), std::move(object));
        }
        return g;
    }
};
}

bool Params::Group::operator==(const Group& o) const { return objects == o.objects && groups == o.groups; }

Params read_params(const Bytes& d) {
    if (!starts_with(d, "AAMP")) throw Unreadable{"it is not a parameter file"};
    const ParamsReader r{{d, true}};
    if (r.r.u32(4) != 2 || !(r.r.u32(8) & 1)) throw Unreadable{"its version is not known"};
    Params p;
    const size_t root = 0x30 + r.r.u32(0x14);
    p.version = r.r.u32(0x10);
    p.kind = r.r.text(0x30);
    p.root_name = r.r.u32(root);
    p.root = r.group(root, 0);
    return p;
}

Bytes write_params(const Params& p) {
    Writer w;
    w.little = true;
    w.add(std::string_view("AAMP"));
    for (uint32_t v : {2u, 3u, 0u, p.version, 0u, 0u, 0u, 0u, 0u, 0u, 0u}) w.u32(v);
    w.add(p.kind);
    w.u8(0);
    w.align(4);
    const size_t root = w.at();
    w.set32(0x14, (uint32_t)root - 0x30);
    const auto link = [&](size_t at, size_t from, size_t to) {
        const size_t far = (to - from) / 4;
        if (far > 0xFFFF) throw Unreadable{"it is too big to write"};
        w.set16(at, (uint32_t)far);
    };
    struct Placed { const Params::Group* g; size_t at; };
    std::vector<Placed> groups;
    const auto place_group = [&](uint32_t name, const Params::Group& g) {
        groups.push_back({&g, w.at()});
        w.u32(name);
        w.u32(0);
        w.u32(0);
    };
    place_group(p.root_name, p.root);
    for (size_t i = 0; i < groups.size(); i++) {
        const Placed here = groups[i];
        link(here.at + 4, here.at, w.at());
        w.set16(here.at + 6, (uint32_t)here.g->groups.size());
        for (auto& [name, child] : here.g->groups) place_group(name, child);
    }
    std::vector<std::pair<const Params::Object*, size_t>> objects;
    for (auto& here : groups) {
        link(here.at + 8, here.at, w.at());
        w.set16(here.at + 10, (uint32_t)here.g->objects.size());
        for (auto& [name, o] : here.g->objects) {
            objects.emplace_back(&o, w.at());
            w.u32(name);
            w.u32(0);
        }
    }
    std::vector<std::pair<const Params::Value*, size_t>> values;
    for (auto& [o, at] : objects) {
        link(at + 4, at, w.at());
        w.set16(at + 6, (uint32_t)o->size());
        for (auto& [name, v] : *o) {
            values.emplace_back(&v, w.at());
            w.u32(name);
            w.u32(0);
        }
    }
    size_t part = w.at();
    std::map<std::pair<bool, Bytes>, size_t> made;
    for (const bool texts : {false, true}) {
        for (auto& [v, at] : values) {
            if (is_text(v->type) != texts) continue;
            const bool array = is_array(v->type);
            auto [it, fresh] = made.try_emplace({array, v->data}, 0);
            if (fresh) {
                if (array) w.u32((uint32_t)(v->data.size() / (v->type == kBinary ? 1 : 4)));
                it->second = w.at();
                w.add(v->data);
                w.align(4);
            }
            w.set32(at + 4, (uint32_t)(it->second - at) / 4 | (uint32_t)v->type << 24);
        }
        w.set32(texts ? 0x28 : 0x24, (uint32_t)(w.at() - part));
        part = w.at();
    }
    w.set32(0x0C, (uint32_t)w.at());
    w.set32(0x18, (uint32_t)groups.size());
    w.set32(0x1C, (uint32_t)objects.size());
    w.set32(0x20, (uint32_t)values.size());
    return std::move(w.d);
}

Messages read_messages(const Bytes& d) {
    const Reader r{d};
    if (!starts_with(d, "MsgStdBn") || r.u16(8) != 0xFEFF) throw Unreadable{"it is not a Wii U text file"};
    Messages m;
    m.head = r.part(0, 32);
    std::map<uint32_t, std::string> labels;
    std::vector<Bytes> texts, extras;
    for (size_t at = 32; at + 16 <= d.size();) {
        const uint32_t size = r.u32(at + 4);
        const size_t body = at + 16;
        const std::string_view kind((const char*)d.data() + at, 4);
        r.need(body, size);
        if (kind == "LBL1") {
            m.buckets = r.u32(body);
            for (uint32_t b = 0; b < m.buckets; b++) {
                size_t p = body + r.u32(body + 8 + 8 * b);
                for (uint32_t n = r.u32(body + 4 + 8 * b); n; n--) {
                    const uint8_t len = r.u8(p);
                    const Bytes name = r.part(p + 1, len);
                    labels[r.u32(p + 1 + len)] = std::string(name.begin(), name.end());
                    p += 5 + len;
                }
            }
        } else if (kind == "ATR1") {
            const uint32_t n = r.u32(body);
            m.extra = true;
            m.extra_size = r.u32(body + 4);
            m.extra_text = m.extra_size == 4 && size > 8 + 4ull * n;
            for (uint32_t i = 0; i < n; i++) {
                size_t p = body + 8 + (size_t)m.extra_size * i, e = p + m.extra_size;
                if (m.extra_text) {
                    p = e = body + r.u32(p);
                    while (r.u16(e)) e += 2;
                    e += 2;
                }
                extras.push_back(r.part(p, e - p));
            }
        } else if (kind == "TXT2") {
            const uint32_t n = r.u32(body);
            for (uint32_t i = 0; i < n; i++) {
                const uint32_t from = r.u32(body + 4 + 4 * i), to = i + 1 < n ? r.u32(body + 8 + 4 * i) : size;
                if (to < from) throw Unreadable{"it is damaged"};
                texts.push_back(r.part(body + from, to - from));
            }
        } else {
            const Bytes whole = r.part(at, std::min<size_t>((16 + size + 15) & ~15u, d.size() - at));
            m.other.insert(m.other.end(), whole.begin(), whole.end());
        }
        at = (body + size + 15) & ~(size_t)15;
    }
    if (labels.size() != texts.size() || (m.extra && extras.size() != texts.size())) throw Unreadable{"its lines have no names"};
    for (auto& [i, name] : labels) {
        if (i >= texts.size()) throw Unreadable{"it is damaged"};
        m.order.push_back(name);
        m.lines[name] = {std::move(texts[i]), m.extra ? std::move(extras[i]) : Bytes()};
    }
    return m;
}

Bytes write_messages(const Messages& m) {
    Writer w;
    w.add(m.head);
    uint32_t sections = 0;
    const auto section = [&](const char* kind, Writer& body) {
        w.add(std::string_view(kind, 4));
        w.u32((uint32_t)body.at());
        w.u32(0);
        w.u32(0);
        w.add(body.d);
        w.align(16, 0xAB);
        sections++;
    };
    const uint32_t count = (uint32_t)m.order.size();
    std::vector<std::vector<uint32_t>> buckets(std::max(m.buckets, 1u));
    for (uint32_t i = 0; i < count; i++) {
        uint32_t h = 0;
        for (unsigned char c : m.order[i]) h = h * 0x492 + c;
        buckets[h % buckets.size()].push_back(i);
    }
    Writer names, extras, texts, tail;
    names.u32((uint32_t)buckets.size());
    uint32_t at = 4 + 8 * (uint32_t)buckets.size();
    for (auto& b : buckets) {
        names.u32((uint32_t)b.size());
        names.u32(at);
        for (uint32_t i : b) {
            tail.u8((uint32_t)m.order[i].size());
            tail.add(m.order[i]);
            tail.u32(i);
            at += 5 + (uint32_t)m.order[i].size();
        }
    }
    names.add(tail.d);
    section("LBL1", names);
    if (m.extra) {
        extras.u32(count);
        extras.u32(m.extra_size);
        if (m.extra_text) extras.d.resize(8 + 4 * count);
        for (uint32_t i = 0; i < count; i++) {
            Bytes extra = m.lines.at(m.order[i]).extra;
            if (m.extra_text) {
                extras.set32(8 + 4 * i, (uint32_t)extras.at());
                if (extra.size() < 2) extra = {0, 0};
            } else extra.resize(m.extra_size);
            extras.add(extra);
        }
        section("ATR1", extras);
    }
    if (!m.other.empty()) {
        w.add(m.other);
        const Reader r{m.other};
        for (size_t p = 0; p < m.other.size(); p = (p + 16 + r.u32(p + 4) + 15) & ~(size_t)15) sections++;
    }
    texts.u32(count);
    texts.d.resize(4 + 4 * count);
    for (uint32_t i = 0; i < count; i++) {
        texts.set32(4 + 4 * i, (uint32_t)texts.at());
        texts.add(m.lines.at(m.order[i]).text);
    }
    section("TXT2", texts);
    w.set16(14, sections);
    w.set32(18, (uint32_t)w.at());
    return std::move(w.d);
}

Sizes read_sizes(const Bytes& d) {
    if (!starts_with(d, "RSTB") || made_for_switch(d)) throw Unreadable{"it is not a Wii U size table"};
    const Reader r{d};
    Sizes s;
    const uint32_t hashed = r.u32(4), named = r.u32(8);
    for (uint32_t i = 0; i < hashed; i++) s.hashed.emplace_hint(s.hashed.end(), r.u32(12 + 8 * i), r.u32(16 + 8 * i));
    for (uint32_t i = 0; i < named; i++) {
        const size_t at = 12 + 8ull * hashed + 132ull * i;
        s.named[r.text(at)] = r.u32(at + 128);
    }
    return s;
}

Bytes write_sizes(const Sizes& s) {
    Writer w;
    w.add(std::string_view("RSTB"));
    w.u32((uint32_t)s.hashed.size());
    w.u32((uint32_t)s.named.size());
    for (auto& [hash, size] : s.hashed) w.u32(hash), w.u32(size);
    for (auto& [name, size] : s.named) {
        w.add(name);
        w.d.resize(w.at() + 128 - std::min<size_t>(name.size(), 128));
        w.u32(size);
    }
    return std::move(w.d);
}

void Sizes::raise(const std::string& path, uint32_t size) {
    if (const auto it = named.find(path); it != named.end()) it->second = std::max(it->second, size);
    else if (uint32_t& now = hashed[crc(path)]; now < size) now = size;
}

namespace {
uint32_t model_memory(const Bytes& d) {
    uint32_t models = 0, meshes = 0, bones = 0, looks = 0, others = 0;
    for (size_t at = 0; at + 4 <= d.size(); at += 4) {
        if (d[at] != 'F') continue;
        const auto is = [&](const char* magic) { return !memcmp(&d[at], magic, 4); };
        if (is("FMDL")) models++;
        else if (is("FSHP")) meshes++;
        else if (is("FSKA")) bones++;
        else if (is("FTXP")) looks++;
        else if (is("FSHU") || is("FVIS") || is("FSHA") || is("FSCN")) others++;
    }
    return 8448 + models * 256 + meshes * 10300 + bones * 16 + looks * 2200 + others * 160;
}

uint32_t params_memory(const std::string& kind, const Bytes& d) {
    struct Rule { const char* kind; float size, groups, objects, values; uint32_t more; };
    static const Rule rules[] = {
        {"baiprog", 1.6f, 12, 2, 14.5f, 4700}, {"bas", 0.5f, 80, 15, 24.5f, 8900}, {"baslist", 1.03f, 56, 45, 15, 1200}, {"batcl", 2.1f, 0, 45, 9, 1100},
        {"batcllist", 1.4f, 440, 0, 36, 600}, {"bawareness", 0.62f, 0, 420, 4.2f, 260}, {"bbonectrl", 1.4f, 6, 53, 13, 1200}, {"bchemical", 0.92f, 246, 445, 0, 320},
        {"bdemo", 1.2f, 0, 1.2f, 26.5f, 200}, {"bdmgparam", 0.92f, 1, 1, 25.8f, 200}, {"bdrop", 1, 0, 47, 19, 1080}, {"bgparamlist", 1, 0, 35, 20.5f, 1600},
        {"blifecondition", 0.6f, 0, 25, 24.2f, 1300}, {"blod", 0, 0, 24, 164, 240}, {"bmodellist", 0.78f, 87, 18.5f, 17, 1400}, {"bmscinfo", 0.6f, 15, 1, 5.6f, 560},
        {"bphyssb", 0.72f, 24, 74, 18.5f, 1800}, {"brecipe", 0, 0, 13, 41.5f, 1150}, {"brgbw", 1.2f, 64, 12, 24, 1000}, {"brgconfig", 1.02f, 2, 10.6f, 46, 200},
        {"brgconfiglist", 0.92f, 560, 0, 28, 540}, {"bshop", 1.08f, 0, 67, 16.6f, 1030}, {"bumii", 0.86f, 0, 0, 0, 1220}, {"bxml", 1.12f, 0, 0, 1.3f, 1640},
    };
    if (!starts_with(d, "AAMP") || d.size() < 0x30) return 0;
    const Reader r{d, true};
    for (const Rule& rule : rules)
        if (kind == rule.kind) return (uint32_t)(d.size() * rule.size + r.u32(0x18) * rule.groups + r.u32(0x1C) * rule.objects + r.u32(0x20) * rule.values) + rule.more;
    return 0;
}
}

uint32_t memory_needed(const std::string& path, uint32_t size, const Bytes* plain) {
    struct Rule { const char* kind; float times; uint32_t more; };
    static const Rule rules[] = {
        {"bactorpack", 1, 512}, {"baiprog", 2.5f, 1024}, {"baischedule", 1, 1024}, {"bars", 1, 640}, {"bas", 5, 1024},
        {"baslist", 4, 1024}, {"bassetting", 6, 4096}, {"bmscdef", 4, 4096}, {"batcl", 3, 1024}, {"batcllist", 3, 1024}, {"bawareness", 1.1f, 2200}, {"bbonectrl", 2.5f, 1536}, {"bcamanim", 1, 9000},
        {"bchemical", 1.5f, 2048}, {"bdemo", 1.1f, 2200}, {"bdmgparam", 1.1f, 4096}, {"bdrop", 2.5f, 1200}, {"beventpack", 1, 640}, {"bfevfl", 1, 512},
        {"bfevtm", 1, 512}, {"bgparamlist", 4, 1200}, {"bitemico", 1, 8448}, {"blifecondition", 3, 1024}, {"blwp", 1, 512}, {"bmodellist", 3, 1024},
        {"bphysics", 6, 1024}, {"bphyssb", 4, 256}, {"brecipe", 1.5f, 1200}, {"breviewtex", 1, 8448}, {"bshop", 3, 2048}, {"bumii", 1.1f, 1024},
        {"bxml", 1.2f, 1600}, {"esetlist", 1, 16640}, {"fmc", 1, 512}, {"hkcl", 2, 2048}, {"hknm2", 1, 640}, {"hkrb", 1, 512}, {"hksc", 1, 30000},
        {"hktmrb", 1, 1200}, {"jpg", 1, 8448}, {"mubin", 1, 512}, {"byml", 1, 512}, {"rsizetable", 1, 512}, {"sarc", 1, 640}, {"stats", 1, 640},
        {"pack", 1, 640}, {"blarc", 1, 8448}, {"txt", 1, 640},
    };
    const std::string kind = path.substr(path.rfind('.') + 1);
    size = (size + 31) & ~31u;
    if (kind == "bfres") {
        if (plain) return size + model_memory(*plain);
        return path.find(".Tex") != std::string::npos ? size + 8448 : std::min((uint32_t)(size * 1.5f) + 6400, size + 200000);
    }
    if (kind == "baniminfo") return size < 65536 ? size * 7 / 2 + 1024 : size * 2 + 2048;
    const uint32_t counted = plain ? params_memory(kind, *plain) + 31 & ~31u : 0;
    for (const Rule& r : rules)
        if (kind == r.kind) return std::max(counted, ((uint32_t)(size * r.times) + r.more + 31) & ~31u);
    return counted ? counted : size + size / 2 + 8192;
}
}
