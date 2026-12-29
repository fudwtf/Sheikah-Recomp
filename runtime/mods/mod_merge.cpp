#include "mod_merge.h"
#include "formats.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

using namespace formats;

namespace {
constexpr int kVersion = 7;

struct Part {
    int mod = 0;
    const Bytes* data = nullptr;
    const Bytes* whole = nullptr;
    bool partial = false;
};

Bytes read_all(const fs::path& p) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    std::ifstream f(p, std::ios::binary);
    if (ec || !f) return {};
    Bytes d((size_t)size);
    f.read((char*)d.data(), (std::streamsize)d.size());
    d.resize((size_t)f.gcount());
    return d;
}

bool write_all(const fs::path& p, const Bytes& d) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)d.data(), (std::streamsize)d.size());
    return f.good();
}

std::string kind_of(const std::string& path) { return path.substr(path.rfind('.') + 1); }

std::string resource_name(const std::string& path, bool packed) {
    const size_t dot = path.rfind('.');
    return packed && dot != std::string::npos && path[dot + 1] == 's' ? path.substr(0, dot + 1) + path.substr(dot + 2) : path;
}

const char* const kNames[] = {"HashId", "HashValue", "DataName", "name", "Name", "Label", "ActorName"};

using Named = std::map<std::string, const Tree*>;

std::string tag_of(const Tree& t, const char* name) {
    const auto it = t.map.find(name);
    if (it == t.map.end()) return {};
    return it->second.type == Tree::Text ? "t" + it->second.text : "n" + std::to_string(it->second.bits);
}

bool name_all(const Tree& list, const char* name, Named& out) {
    out.clear();
    for (const Tree& t : list.list) {
        if (t.type != Tree::Map) return false;
        const std::string tag = tag_of(t, name);
        if (tag.empty() || !out.emplace(tag, &t).second) return false;
    }
    return true;
}

struct Joiner {
    int clashes = 0;
    bool keeps = false;

    void tree(Tree& now, const Tree* base, const Tree& mod) {
        if (now == mod || (base && *base == mod)) return;
        const bool whole = !keeps || (now.type != Tree::Map && now.type != Tree::List);
        if (base && whole && now == *base) { now = mod; return; }
        if (now.type == Tree::Map && mod.type == Tree::Map && (!base || base->type == Tree::Map)) return map(now, base, mod);
        if (now.type == Tree::List && mod.type == Tree::List && (!base || base->type == Tree::List)) return list(now, base, mod);
        clashes++;
        now = mod;
    }

    void map(Tree& now, const Tree* base, const Tree& mod) {
        for (auto& [k, v] : mod.map) {
            const auto was = base ? base->map.find(k) : mod.map.end();
            const Tree* before = base && was != base->map.end() ? &was->second : nullptr;
            const auto here = now.map.find(k);
            if (here != now.map.end()) tree(here->second, before, v);
            else if (!before || !(*before == v)) now.map.emplace(k, v);
        }
        if (base)
            for (auto& [k, v] : base->map)
                if (!mod.map.count(k)) now.map.erase(k);
    }

    void list(Tree& now, const Tree* base, const Tree& mod) {
        static const Tree none;
        const Tree& old = base ? *base : none;
        for (const char* name : kNames) {
            Named mine, before, theirs;
            if (!name_all(mod, name, theirs) || !name_all(old, name, before) || !name_all(now, name, mine) || theirs.empty()) continue;
            std::vector<Tree> out;
            std::set<std::string> kept;
            for (Tree& t : now.list) {
                const std::string tag = tag_of(t, name);
                const auto b = before.find(tag), m = theirs.find(tag);
                if (m == theirs.end() && b != before.end() && !keeps) continue;
                kept.insert(tag);
                if (m == theirs.end()) { out.push_back(std::move(t)); continue; }
                Tree one = t;
                tree(one, b == before.end() ? nullptr : b->second, *m->second);
                out.push_back(std::move(one));
            }
            for (const Tree& t : mod.list) {
                const std::string tag = tag_of(t, name);
                if (!kept.count(tag) && !before.count(tag)) out.push_back(t);
            }
            now.list = std::move(out);
            return;
        }
        if (now.list.size() == mod.list.size() && old.list.size() == mod.list.size()) {
            for (size_t i = 0; i < mod.list.size(); i++) tree(now.list[i], &old.list[i], mod.list[i]);
            return;
        }
        std::vector<Tree> gone = old.list;
        for (const Tree& t : mod.list) {
            const auto it = std::find(gone.begin(), gone.end(), t);
            if (it != gone.end()) gone.erase(it);
            else now.list.push_back(t);
        }
        for (const Tree& t : gone)
            if (const auto it = std::find(now.list.begin(), now.list.end(), t); it != now.list.end()) now.list.erase(it);
    }

    template <class T, class F>
    void named(std::vector<Keyed<T>>& now, const std::vector<Keyed<T>>* base, const std::vector<Keyed<T>>& mod, F each) {
        const auto look = [](auto& in, uint32_t k) { return std::find_if(in.begin(), in.end(), [&](auto& p) { return p.first == k; }); };
        for (auto& [k, v] : mod) {
            const T* before = nullptr;
            if (base)
                if (const auto it = look(*base, k); it != base->end()) before = &it->second;
            const auto here = look(now, k);
            if (here != now.end()) each(here->second, before, v);
            else if (!before || !(*before == v)) now.emplace_back(k, v);
        }
        if (base)
            for (auto& [k, v] : *base)
                if (look(mod, k) == mod.end())
                    if (const auto it = look(now, k); it != now.end()) now.erase(it);
    }

    void object(Params::Object& now, const Params::Object* base, const Params::Object& mod) {
        named(now, base, mod, [&](Params::Value& n, const Params::Value* b, const Params::Value& m) {
            if (n == m || (b && *b == m)) return;
            clashes += !b || !(n == *b);
            n = m;
        });
    }

    void group(Params::Group& now, const Params::Group* base, const Params::Group& mod, bool numbered) {
        if (now == mod || (base && *base == mod)) return;
        if (base && now == *base) { now = mod; return; }
        if (numbered && !base) throw Unreadable{"both mods add their own AI to it"};
        named(now.objects, base ? &base->objects : nullptr, mod.objects,
            [&](Params::Object& n, const Params::Object* b, const Params::Object& m) { object(n, b, m); });
        named(now.groups, base ? &base->groups : nullptr, mod.groups,
            [&](Params::Group& n, const Params::Group* b, const Params::Group& m) { group(n, b, m, numbered); });
    }
};

void sort_actors(Tree& root) {
    const auto actors = root.map.find("Actors"), hashes = root.map.find("Hashes");
    if (actors == root.map.end() || hashes == root.map.end()) return;
    std::vector<std::pair<uint32_t, Tree*>> order;
    for (Tree& a : actors->second.list) order.emplace_back(name_hash(a.map["name"].text), &a);
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first < b.first; });
    Tree sorted, list;
    sorted.type = list.type = Tree::List;
    for (auto& [hash, a] : order) {
        sorted.list.push_back(std::move(*a));
        Tree h;
        h.type = hash >> 31 ? Tree::Uint : Tree::Int;
        h.bits = hash;
        list.list.push_back(h);
    }
    actors->second = std::move(sorted);
    hashes->second = std::move(list);
}

struct Job {
    MergeNote note;
    std::vector<std::pair<std::string, uint32_t>> sizes;

    static bool same_files(const Bytes& a, const Bytes& b) {
        Archive x = read_archive(a);
        const Archive y = read_archive(b);
        return x.files.size() == y.files.size() && std::all_of(y.files.begin(), y.files.end(), [&](const Archive::File& f) {
            const Archive::File* same = x.find(f.name);
            return same && same->data == f.data;
        });
    }

    static Bytes like(Bytes plain, const Bytes& model) { return starts_with(model, "Yaz0") ? pack(plain) : std::move(plain); }

    Bytes trees(const std::string& path, const Bytes* base, const std::vector<Part>& parts) {
        TreeFile now, old;
        if (base) old = now = read_tree(*base);
        else now = read_tree(*parts[0].data);
        Joiner j;
        j.keeps = path.ends_with("ActorInfo.product.sbyml");
        for (size_t i = base ? 0 : 1; i < parts.size(); i++) j.tree(now.root, base ? &old.root : nullptr, read_tree(*parts[i].data).root);
        sort_actors(now.root);
        note.clashes += j.clashes;
        return write_tree(now);
    }

    Bytes params(const std::string& path, const Bytes* base, const std::vector<Part>& parts) {
        Params now, old;
        if (base) old = now = read_params(*base);
        else now = read_params(*parts[0].data);
        Joiner j;
        const bool animations = kind_of(path) == "baslist";
        for (size_t i = base ? 0 : 1; i < parts.size(); i++) {
            Params mod = read_params(*parts[i].data);
            Params::Group before = old.root;
            if (animations) {
                join_animations(now.root, base ? &old.root : nullptr, mod.root);
                for (auto* g : {&mod.root, &before})
                    std::erase_if(g->groups, [&](auto& p) { return p.first == name_hash("ASDefines") || p.first == name_hash("AddReses") || p.first == name_hash("CFDefines"); });
            }
            j.group(now.root, base ? &before : nullptr, mod.root, kind_of(path) == "baiprog");
        }
        note.clashes += j.clashes;
        return write_params(now);
    }

    Bytes messages(const Bytes* base, const std::vector<Part>& parts) {
        Messages now, old;
        if (base) old = now = read_messages(*base);
        else now = read_messages(*parts[0].data);
        for (size_t i = base ? 0 : 1; i < parts.size(); i++) {
            const Messages mod = read_messages(*parts[i].data);
            if (mod.extra_size != now.extra_size || (!now.other.empty() && mod.order.size() != old.order.size())) throw Unreadable{"its lines are laid out in another way"};
            for (const std::string& name : mod.order) {
                const Messages::Line& line = mod.lines.at(name);
                const auto was = old.lines.find(name), here = now.lines.find(name);
                if (was != old.lines.end() && was->second == line) continue;
                if (here == now.lines.end()) {
                    now.order.push_back(name);
                    now.lines[name] = line;
                    continue;
                }
                note.clashes += !(here->second == line) && (was == old.lines.end() || !(here->second == was->second));
                here->second = line;
            }
        }
        return write_messages(now);
    }

    Bytes sizes_table(const Bytes* base, const std::vector<Part>& parts) {
        Sizes now = read_sizes(base ? *base : *parts[0].data);
        for (const Part& p : parts) {
            const Sizes mod = read_sizes(*p.data);
            for (auto& [k, v] : mod.hashed) now.hashed[k] = std::max(now.hashed[k], v);
            for (auto& [k, v] : mod.named) now.named[k] = std::max(now.named[k], v);
        }
        return write_sizes(now);
    }

    Bytes archives(const Bytes* base, const std::vector<Part>& parts, const std::string& home) {
        Archive now;
        if (base) now = read_archive(*base);
        struct Mod { int mod; bool partial; Archive a; };
        std::vector<Mod> mods;
        for (const Part& p : parts) mods.push_back({p.mod, p.partial, read_archive(*p.data)});
        std::map<std::string, std::string> found;
        for (auto& m : mods)
            for (auto& f : m.a.files) found.emplace(f.name.substr(f.name.starts_with('/')), f.name);
        std::set<std::string> names;
        for (auto& [bare, name] : found) names.insert(name);
        for (const std::string& name : names) {
            Archive::File* here = now.find(name);
            std::vector<Part> theirs;
            uint32_t align = here ? here->align : 4;
            for (auto& [mod, partial, a] : mods)
                if (const Archive::File* f = a.find(name)) theirs.push_back({mod, &f->data, nullptr, partial}), align = std::max(align, f->align);
            const Bytes before = here ? here->data : Bytes();
            Bytes made = join(name, here ? &before : nullptr, theirs, home);
            if (here) here->data = std::move(made), here->align = align;
            else now.files.push_back({name, std::move(made), align});
        }
        return write_archive(now);
    }

    void measure(const std::string& path, const Bytes& d, const Bytes* base, const std::string& home, bool top) {
        const Bytes plain = unpack(d);
        const std::string name = resource_name(path, starts_with(d, "Yaz0"));
        sizes.emplace_back(home + (top ? "" : "|") + name, memory_needed(name, (uint32_t)plain.size(), &plain));
        if (!starts_with(plain, "SARC")) return;
        const Archive now = read_archive(plain);
        Archive old;
        if (base)
            try { old = read_archive(unpack(*base)); } catch (Unreadable&) {}
        for (auto& f : now.files) {
            const Archive::File* was = old.find(f.name);
            if (!was || was->data != f.data) measure(f.name, f.data, was ? &was->data : nullptr, home, false);
        }
    }

    Bytes join(const std::string& path, const Bytes* base, std::vector<Part> parts, const std::string& home) {
        const Bytes old = base ? unpack(*base) : Bytes();
        std::vector<Bytes> plain;
        std::vector<Part> changed;
        plain.reserve(parts.size());
        for (const Part& p : parts) {
            plain.push_back(unpack(*p.data));
            if (base && plain.back() == old) continue;
            std::erase_if(changed, [&](const Part& c) { return *c.data == plain.back(); });
            changed.push_back({p.mod, &plain.back(), p.data, p.partial});
        }
        if (changed.empty()) return base ? *base : *parts.back().data;
        const Bytes &last = *changed.back().data, &whole = *changed.back().whole;
        const bool archive = starts_with(last, "SARC");
        const bool flags = path.ends_with("GameData/gamedata.ssarc"), saved = path.ends_with("GameData/savedataformat.ssarc");
        if (changed.size() == 1 && (!archive || flags || saved || !changed[0].partial)) return whole;
        const Bytes* before = base ? &old : nullptr;
        const int clashes = note.clashes;
        try {
            Bytes made;
            if (before && changed.size() > 1 && (flags || saved)) {
                made = old;
                for (const Part& p : changed) (flags ? join_flags : join_saved)(made, old, *p.data);
            } else if (archive) made = archives(before, changed, home);
            else if (starts_with(last, "BY")) made = trees(path, before, changed);
            else if (starts_with(last, "AAMP")) made = params(path, before, changed);
            else if (starts_with(last, "MsgStdBn")) made = messages(before, changed);
            else if (starts_with(last, "RSTB")) made = sizes_table(before, changed);
            else throw Unreadable{"this kind of file cannot be combined"};
            if (changed.size() > 1) note.joined = true;
            else if (same_files(made, last)) return whole;
            return like(std::move(made), whole);
        } catch (Unreadable& e) {
            note.clashes = clashes + (changed.size() > 1);
            if (changed.size() > 1 && note.why.empty()) note.why = path + ": " + e.why;
            return whole;
        }
    }
};

bool holds_archive(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    char d[24] = {};
    f.read(d, sizeof d);
    return !memcmp(d, "SARC", 4) || (!memcmp(d, "Yaz0", 4) && !memcmp(d + 17, "SARC", 4));
}

bool same_file(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return !a.empty() && fs::file_size(a, ec) == fs::file_size(b, ec) && read_all(a) == read_all(b);
}

uint32_t plain_size(const fs::path& p, bool& packed) {
    std::ifstream f(p, std::ios::binary);
    Bytes d(8);
    f.read((char*)d.data(), 8);
    std::error_code ec;
    packed = f && starts_with(d, "Yaz0");
    return packed ? unpacked_size(d) : (uint32_t)fs::file_size(p, ec);
}

void rename_language(Bytes& d, const MergeFrom& from) {
    if (from.from_language.empty()) return;
    const bool packed = starts_with(d, "Yaz0");
    Archive a = read_archive(unpack(d));
    for (auto& f : a.files)
        if (const size_t at = f.name.find(from.from_language); at != std::string::npos) f.name.replace(at, from.from_language.size(), from.to_language);
    d = write_archive(a);
    if (packed) d = pack(d);
}

std::string signature(const std::vector<MergeItem>& items, const MergeNotes& extra, const fs::path& table) {
    std::ostringstream s;
    std::error_code ec;
    const auto file = [&](const fs::path& p) {
        s << u8s(p) << "|" << fs::file_size(p, ec) << "|" << (long long)fs::last_write_time(p, ec).time_since_epoch().count() << "\n";
    };
    s << "version " << kVersion << "\n";
    file(table);
    for (auto& i : items) {
        s << i.path << "\n";
        if (!i.original.empty()) file(i.original);
        for (auto& f : i.from) {
            s << f.mod << f.from_language << f.to_language << " ";
            file(f.file);
        }
    }
    s << extra.game.dlc;
    for (auto& l : extra.game.languages) s << " " << l;
    s << "\n";
    for (auto& n : extra.from) {
        s << n.mod << "\n";
        std::vector<fs::path> files;
        for (auto& e : fs::directory_iterator(n.folder, ec)) files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (auto& f : files) file(f);
    }
    const std::string all = s.str();
    char b[48];
    snprintf(b, sizeof b, "%08x %zu %zu", name_hash(all), all.size(), std::hash<std::string>{}(all));
    return b;
}

std::string drop_lost_actors(const std::vector<MergeItem>& items, MergeResult& result, const fs::path& cache, const std::function<fs::path(const std::string&)>& original) {
    const std::string boot = "content/Pack/Bootup.pack", info = "content/Actor/ActorInfo.product.sbyml", inside = "Actor/ResidentActors.byml";
    const auto now = [&](const std::string& path) {
        if (const auto it = result.files.find(path); it != result.files.end()) return it->second;
        for (auto& i : items)
            if (i.path == path && !i.from.empty()) return i.from.back().file;
        return original(path);
    };
    const fs::path from = now(boot);
    if (from == original(boot) && now(info) == original(info)) return {};
    std::string lost;
    Archive a = read_archive(unpack(read_all(from)));
    Archive::File* f = a.find(inside);
    if (!f) return {};
    TreeFile list = read_tree(unpack(f->data));
    std::set<std::string> known;
    const TreeFile actors = read_tree(unpack(read_all(now(info))));
    const auto all = actors.root.map.find("Actors");
    if (all == actors.root.map.end()) return {};
    for (const Tree& t : all->second.list)
        if (const auto n = t.map.find("name"); n != t.map.end()) known.insert(n->second.text);
    if (known.empty()) return {};
    std::erase_if(list.root.list, [&](const Tree& t) {
        const auto n = t.map.find("name");
        if (n == t.map.end() || known.count(n->second.text)) return false;
        lost += (lost.empty() ? "" : ", ") + n->second.text;
        return true;
    });
    if (lost.empty()) return {};
    f->data = Job::like(write_tree(list), f->data);
    const fs::path to = cache / boot;
    if (write_all(to, write_archive(a))) result.files[boot] = to;
    return lost;
}

bool load(const fs::path& cache, const std::string& want, MergeResult& out) {
    std::ifstream f(cache / "merged.txt", std::ios::binary);
    std::string line;
    if (!std::getline(f, line) || line != want) return false;
    std::error_code ec;
    if (!std::getline(f, line)) return false;
    out.heavier_mb = atoi(line.c_str());
    while (std::getline(f, line)) {
        std::vector<std::string> cells(1);
        for (char c : line)
            if (c == '\t') cells.emplace_back();
            else cells.back() += c;
        if (cells.size() < 6) return false;
        if (cells[1] == "1") {
            const fs::path p = cache / u8p(cells[0]);
            if (!fs::is_regular_file(p, ec)) return false;
            out.files[cells[0]] = p;
        }
        MergeNote n;
        n.joined = cells[2] == "1";
        n.clashes = atoi(cells[3].c_str());
        n.why = cells[4];
        std::istringstream mods(cells[5]);
        for (int m; mods >> m;) n.mods.push_back(m);
        if (n.mods.size() > 1) out.notes[cells[0]] = n;
    }
    return true;
}
}

bool mod_file_for_switch(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    Bytes d(40);
    f.read((char*)d.data(), (std::streamsize)d.size());
    d.resize((size_t)f.gcount());
    if (starts_with(d, "Yaz0")) d.erase(d.begin(), d.begin() + 17);
    return made_for_switch(d);
}

MergeResult mods_merge(std::vector<MergeItem> items, const MergeNotes& extra, const fs::path& size_table, const fs::path& cache, const std::function<void(int, int)>& progress) {
    MergeResult result;
    if (items.empty() && extra.from.empty()) return result;
    const std::string want = signature(items, extra, size_table);
    if (load(cache, want, result)) return result;
    result = {};
    std::error_code ec;
    fs::remove_all(cache, ec);
    fs::create_directories(cache, ec);

    ModNotes notes = read_mod_notes(extra.from, extra.game);
    const auto small = [](std::string s) {
        for (char& c : s) c = (char)tolower((unsigned char)c);
        return s;
    };
    std::vector<std::vector<NoteEdit>> edits(items.size());
    for (auto& [path, list] : notes.files) {
        const std::string key = small(path);
        size_t at = std::find_if(items.begin(), items.end(), [&](const MergeItem& i) { return small(i.path) == key; }) - items.begin();
        if (at == items.size()) {
            items.push_back({path, extra.original(path), {}});
            edits.emplace_back();
        }
        edits[at].insert(edits[at].end(), list.begin(), list.end());
    }

    std::vector<Job> jobs(items.size());
    std::vector<Bytes> tables(items.size());
    std::atomic<size_t> next{0};
    std::atomic<int> done{0};
    std::mutex mtx;
    const auto work = [&] {
        for (size_t i; (i = next++) < items.size(); progress(++done, (int)items.size())) {
            const MergeItem& item = items[i];
            Job& job = jobs[i];
            const bool dlc = item.path.rfind("aoc/", 0) == 0;
            const std::string name = item.path.substr(item.path.find('/') + 1), home = dlc ? "Aoc/" : "";
            for (auto& f : item.from)
                if (job.note.mods.empty() || job.note.mods.back() != f.mod) job.note.mods.push_back(f.mod);
            for (auto& e : edits[i])
                if (std::find(job.note.mods.begin(), job.note.mods.end(), e.mod) == job.note.mods.end()) job.note.mods.push_back(e.mod), job.note.joined = true;
            job.note.joined = job.note.joined && job.note.mods.size() > 1;
            const bool table = item.path == kSizeTable, several = item.from.size() != 1 || !edits[i].empty() || !item.from[0].from_language.empty();
            try {
                if (!several && !table && same_file(item.original, item.from[0].file)) continue;
                if (!several && !table && !holds_archive(item.from[0].file)) {
                    bool packed = false;
                    const uint32_t size = plain_size(item.from[0].file, packed);
                    const std::string resource = resource_name(name, packed);
                    const bool look = size < 1u << 20 || (resource.ends_with(".bfres") && resource.find(".Tex") == std::string::npos);
                    const Bytes plain = look ? unpack(read_all(item.from[0].file)) : Bytes();
                    job.sizes.emplace_back(home + resource, memory_needed(resource, size, look ? &plain : nullptr));
                    continue;
                }
                std::vector<Bytes> data;
                std::vector<Part> parts;
                data.reserve(item.from.size());
                for (auto& f : item.from) {
                    data.push_back(read_all(f.file));
                    rename_language(data.back(), f);
                    parts.push_back({f.mod, &data.back(), nullptr, f.partial});
                }
                const Bytes old = item.original.empty() ? Bytes() : read_all(item.original);
                const Bytes* base = old.empty() ? nullptr : &old;
                if (parts.empty() && !base) throw Unreadable{"the game does not have it"};
                Bytes made = table ? job.sizes_table(base ? &(tables[i] = unpack(*base)) : nullptr, [&] {
                    for (auto& d : data) d = unpack(d);
                    return parts;
                }()) : parts.empty() ? old : job.join(name, base, parts, home);
                if (table) { tables[i] = std::move(made); continue; }
                if (!edits[i].empty()) {
                    std::string why;
                    made = apply_notes(made, edits[i], why);
                    if (!why.empty()) job.note.why += (job.note.why.empty() ? "" : "; ") + name + ": " + why;
                }
                if (parts.empty() && made == old) continue;
                if (!base || made != old) job.measure(name, made, base, home, true);
                if (!data.empty() && made == data.back() && item.from.back().from_language.empty()) continue;
                const fs::path to = cache / u8p(item.path);
                if (!write_all(to, made)) throw Unreadable{"it could not be written, the drive may be full"};
                std::lock_guard l(mtx);
                result.files[item.path] = to;
            } catch (Unreadable& e) {
                job.note.why = name + ": " + e.why;
            } catch (std::exception& e) {
                job.note.why = name + ": " + e.what();
            }
        }
    };
    std::vector<std::thread> threads;
    for (unsigned i = 0, n = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); i < n; i++) threads.emplace_back(work);
    for (auto& t : threads) t.join();

    try {
        if (const std::string lost = !extra.original ? "" : drop_lost_actors(items, result, cache, extra.original); !lost.empty())
            logf("mods: always loaded, but no mod or game file describes them, so they are left out: %s", lost.c_str());
    } catch (Unreadable& e) {
        logf("mods: the always loaded actors were not checked: %s", e.why);
    }

    try {
        Bytes table;
        for (auto& t : tables)
            if (!t.empty()) table = t;
        const Bytes packed = table.empty() ? read_all(size_table) : Bytes();
        Sizes sizes = read_sizes(table.empty() ? unpack(packed) : table);
        const std::map<uint32_t, uint32_t> before = sizes.hashed;
        const auto known = [&](const std::string& p) { return sizes.hashed.count(name_hash(p)) || sizes.named.count(p); };
        for (Job& job : jobs)
            for (auto& [path, size] : job.sizes) {
                const size_t inside = path.find('|');
                if (inside == std::string::npos) { sizes.raise(path, size); continue; }
                const std::string home = path.substr(0, inside), name = path.substr(inside + 1), whole = home.empty() ? name : home + "0010/" + name;
                sizes.raise(!home.empty() && (known(whole) || !known(name)) ? whole : name, size);
            }
        for (auto& [path, size] : notes.sizes)
            if (size) sizes.raise(path, size);
        uint64_t heavier = 0;
        for (auto& [k, v] : sizes.hashed) {
            const auto was = before.find(k);
            heavier += v - (was == before.end() ? 0 : was->second);
        }
        result.heavier_mb = (int)(heavier >> 20);
        const fs::path to = cache / kSizeTable;
        if (write_all(to, pack(write_sizes(sizes)))) result.files[kSizeTable] = to;
    } catch (Unreadable& e) {
        logf("mods: the table of sizes was left alone: %s", e.why);
    }

    std::ofstream f(cache / "merged.txt", std::ios::binary);
    f << want << "\n" << result.heavier_mb << "\n";
    for (size_t i = 0; i < items.size(); i++) {
        const MergeNote& n = jobs[i].note;
        f << items[i].path << "\t" << result.files.count(items[i].path) << "\t" << n.joined << "\t" << n.clashes << "\t" << n.why << "\t";
        for (int m : n.mods) f << m << " ";
        f << "\n";
        if (n.mods.size() > 1) result.notes[items[i].path] = n;
        if (!n.why.empty()) logf("mods: %s", n.why.c_str());
    }
    for (auto& [path, file] : result.files)
        if (std::none_of(items.begin(), items.end(), [&](const MergeItem& i) { return i.path == path; })) f << path << "\t1\t0\t0\t\t\n";
    return result;
}
