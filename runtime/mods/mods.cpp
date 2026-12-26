#include "core/runtime.h"
#include "menu/ui.h"
#include "os/os.h"
#include "core/bridge.h"
#include "mod_merge.h"
#include "mod_patches.h"
#include "mods.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>

fs::path sheikah_asset_dir(const char* name);

namespace {
constexpr int kModPriorityBase = 1000000;

struct Redirect {
    fs::path host;
    int priority = 0;
    int owner = -1;
};

struct DirChild {
    fs::path host;
    int priority = 0;
};

std::vector<ModInfo> g_mods;
std::vector<std::string> g_owner_names;
std::unordered_map<std::string, Redirect> g_files;
std::unordered_map<std::string, std::map<std::string, DirChild>> g_dirs;
std::map<std::string, MergeItem> g_items;
std::vector<NotesFrom> g_notes;
std::map<std::pair<int, int>, int> g_overrides;
std::mutex g_mtx;
fs::path g_root;
std::string g_launch_signature;
bool g_ready = false;
int g_heavier_mb = 0;

std::string lower(std::string v) {
    for (auto& c : v) c = (char)tolower((unsigned char)c);
    return v;
}

std::string normalize(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (c == '\\') c = '/';
        if (c == '/' && (out.empty() || out.back() == '/')) continue;
        out += (char)tolower((unsigned char)c);
    }
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

std::string trim(const std::string& v) {
    constexpr const char* blank = " \t\r";
    const size_t from = v.find_first_not_of(blank);
    if (from == std::string::npos) return {};
    std::string kept = v.substr(from, v.find_last_not_of(blank) - from + 1);
    const bool quotes = kept.size() > 1 && kept[0] == '"' && kept.ends_with('"');
    return quotes ? kept.substr(1, kept.size() - 2) : kept;
}

void read_keys(const fs::path& file, ModInfo& m, bool definition_only) {
    std::ifstream f(file);
    std::string line;
    bool in_definition = !definition_only;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            if (definition_only) in_definition = lower(line) == "[definition]";
            continue;
        }
        if (!in_definition) continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = lower(trim(line.substr(0, eq))), v = trim(line.substr(eq + 1));
        if (k == "name" && !v.empty()) m.name = v;
        else if (k == "version" && !definition_only) m.version = v;
        else if (k == "warning" && !definition_only) m.warning = v;
        else if (k == "author" || k == "authors") m.author = v;
        else if (k == "description") {
            for (size_t bar; (bar = v.find("||")) != std::string::npos;) v.replace(bar, 2, " ");
            m.description = v.substr(0, 400);
        }
    }
}

int owner_index(const std::string& name) {
    for (size_t i = 0; i < g_owner_names.size(); i++)
        if (g_owner_names[i] == name) return (int)i;
    g_owner_names.push_back(name);
    return (int)g_owner_names.size() - 1;
}

void add_file(const std::string& key, const fs::path& host, int priority, int owner) {
    auto [it, fresh] = g_files.try_emplace(key, Redirect{host, priority, owner});
    if (!fresh) {
        Redirect& r = it->second;
        bool wins = priority >= r.priority;
        int winner = wins ? owner : r.owner, loser = wins ? r.owner : owner;
        if (winner != loser) g_overrides[{winner, loser}]++;
        if (!wins) return;
        r = Redirect{host, priority, owner};
    }
    std::string child = key;
    fs::path child_host = host;
    for (;;) {
        size_t slash = child.rfind('/');
        if (slash == std::string::npos) break;
        std::string dir = child.substr(0, slash), name = child.substr(slash + 1);
        auto& entries = g_dirs[dir];
        auto e = entries.find(name);
        if (e != entries.end() && e->second.priority > priority) break;
        entries[name] = DirChild{child_host, priority};
        child = dir;
        child_host = child_host.parent_path();
    }
}

fs::path game_file(const std::string& path) {
    std::error_code ec;
    const size_t slash = path.find('/');
    const fs::path rest = u8p(path.substr(slash + 1));
    if (path[0] == 'a') {
        const fs::path dlc = g_cfg.dlc_dir.empty() ? fs::path() : os::any_case(g_cfg.dlc_dir / "content" / rest);
        return !dlc.empty() && fs::is_regular_file(dlc, ec) ? dlc : fs::path();
    }
    for (const fs::path& root : {g_cfg.update_dir, g_cfg.base_dir})
        if (!root.empty())
            if (const fs::path p = os::any_case(root / "content" / rest); fs::is_regular_file(p, ec)) return p;
    return {};
}

bool own_language(std::string& path, MergeFrom& from) {
    if (path.find("Pack/") == std::string::npos || !path.ends_with(".pack") || path.size() < 10 || path[path.size() - 10] != '_') return false;
    const size_t at = path.size() - 9;
    const std::string theirs = path.substr(at, 4);
    if (!game_file(path).empty()) return false;
    for (const char* region : {"US", "EU", "JP"}) {
        std::string mine = path;
        mine.replace(at, 4, region + theirs.substr(2));
        if (game_file(mine).empty()) continue;
        from.from_language = theirs;
        from.to_language = region + theirs.substr(2);
        path = mine;
        return true;
    }
    return false;
}

const char* const kContentDirs[] = {"Actor", "Pack", "Map", "Model", "UI", "Terrain", "Event", "Physics", "Sound",
                                    "Effect", "Layout", "Movie", "Font", "System", "Shader", "Message", "Quest", "Voice"};

bool looks_like_content(const fs::path& dir) {
    std::error_code ec;
    for (const char* d : kContentDirs)
        if (fs::is_directory(dir / d, ec)) return true;
    return false;
}

bool numbered(const fs::path& dir) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = u8s(e.path().filename());
        if (n.size() == 4 && n.starts_with("00") && e.is_directory(ec)) return true;
    }
    return false;
}

int add_tree(const fs::path& dir, std::string prefix, int priority, int owner, bool partial) {
    int n = 0;
    std::error_code ec;
    if (prefix == "aoc/" && !numbered(dir) && looks_like_content(dir)) prefix += "0010/";
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        std::string path = prefix + u8s(it->path().lexically_relative(dir));
        std::replace(path.begin(), path.end(), '\\', '/');
        MergeFrom from{owner, it->path(), "", "", partial};
        if (own_language(path, from) && fs::exists(it->path().parent_path() / u8p(path.substr(path.rfind('/') + 1)), ec)) continue;
        const std::string key = normalize(path);
        MergeItem& item = g_items[key];
        if (item.from.empty()) {
            item.path = key == normalize(kSizeTable) ? kSizeTable : path;
            item.original = game_file(path);
        }
        item.from.push_back(std::move(from));
        add_file(key, it->path(), priority, owner);
        n++;
    }
    return n;
}

void add_notes(const fs::path& dir, int owner) {
    std::error_code ec;
    if (fs::is_directory(dir / "logs", ec)) g_notes.push_back({owner, dir / "logs"});
}

void add_packs(const fs::path& mod, const std::string& id, ModInfo& m) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(mod, ec)) {
        const std::string n = lower(u8s(e.path().filename()));
        if (e.is_directory(ec) && n != "patches" && n != "content" && n != "romfs" && n != "aoc" && n != "options" && fs::exists(e.path() / "rules.txt", ec)) m.packs.push_back(u8s(e.path() / "rules.txt"));
    }
    for (auto& p : mod_packs_in(mod / "patches", id, m.name)) m.packs.push_back(u8s(p));
}

fs::path find_root() {
    if (const char* e = getenv("SHEIKAH_MODS")) return u8p(e);
    if (!os::launcher_data().empty()) return g_cfg.user_root / "mods";
#ifndef _WIN32
    return g_cfg.user_root / "mods";
#endif
    fs::path p = sheikah_asset_dir("mods");
    if (!p.empty()) return p;
    if (const char* base = SDL_GetBasePath()) return u8p(base) / "mods";
    return g_cfg.user_root / "mods";
}

std::string signature() {
    std::string s;
    for (auto& [id, on] : settings().mods)
        if (on) {
            s += id + "|";
            for (auto& [key, name] : settings().mod_choices)
                if (key.starts_with(id + "|")) s += key + "=" + name + "|";
        }
    return s;
}

bool for_switch(const fs::path& dir) {
    std::error_code ec;
    int looked = 0;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && looked < 24 && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) {
            if (mod_file_for_switch(it->path())) return true;
            looked++;
        }
    return false;
}

std::vector<ModInfo> scan_folder() {
    std::vector<ModInfo> found;
    std::error_code ec;
    fs::create_directories(g_root, ec);
    std::vector<fs::path> dirs;
    for (auto& e : fs::directory_iterator(g_root, ec))
        if (e.is_directory(ec) && e.path().filename().u8string()[0] != u8'.') dirs.push_back(e.path());
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
        return lower(u8s(a.filename())) < lower(u8s(b.filename()));
    });
    for (auto& d : dirs) {
        ModInfo m;
        m.id = u8s(d.filename());
        m.name = m.id;
        m.folder = u8s(d);
        if (fs::exists(d / "rules.txt", ec)) {
            m.code_patches = true;
            read_keys(d / "rules.txt", m, true);
        }
        if (fs::exists(d / "mod.ini", ec)) read_keys(d / "mod.ini", m, false);
        for (const char* c : {"content", "romfs"})
            if (const fs::path in = os::any_case(d / c); fs::is_directory(in, ec)) m.content_dir = u8s(in);
        for (const char* c : {"aoc", "aoc/content"})
            if (const fs::path in = os::any_case(d / c); fs::is_directory(in, ec)) m.aoc_dir = u8s(in);
        if (m.aoc_dir.empty() && !m.content_dir.empty() && numbered(u8p(m.content_dir)) && !looks_like_content(u8p(m.content_dir))) m.aoc_dir.swap(m.content_dir);
        if (m.aoc_dir.empty() && m.content_dir.empty() && numbered(d)) m.aoc_dir = m.folder;
        add_packs(d, m.id, m);
        m.patch_files = mod_patch_present(d);
        if (m.content_dir.empty() && m.aoc_dir.empty() && !m.code_patches && !m.patch_files && m.packs.empty()) {
            if (looks_like_content(d)) m.content_dir = m.folder;
            else if (!fs::is_directory(d / "options", ec) && !fs::is_directory(d / "logs", ec)) m.problem = "There is nothing to load in it: no content, romfs or aoc folder, no rules.txt and no patch files.";
        }
        if (mod_for_ukmm(d)) m.problem = kUkmmPacked;
        read_mod_options(d, m);
        if (std::any_of(found.begin(), found.end(), [&](const ModInfo& o) { return o.name == m.name; })) m.name += " (" + m.id + ")";
        for (const std::string& dir : {m.content_dir, m.aoc_dir})
            if (m.problem.empty() && !dir.empty() && for_switch(u8p(dir))) m.problem = "This is the mod's Switch version. Get its Wii U version.";
        found.push_back(std::move(m));
    }
    return found;
}

void merge_order() {
    Settings& s = settings();
    std::vector<std::pair<std::string, bool>> order;
    for (auto& [id, on] : s.mods)
        if (std::any_of(g_mods.begin(), g_mods.end(), [&](const ModInfo& m) { return m.id == id; }) &&
            std::none_of(order.begin(), order.end(), [&](auto& o) { return o.first == id; }))
            order.emplace_back(id, on);
    bool added = false;
    for (auto& m : g_mods)
        if (std::none_of(order.begin(), order.end(), [&](auto& o) { return o.first == m.id; })) {
            order.emplace_back(m.id, m.problem.empty());
            added = true;
            logf("mods: new mod %s found, %s", m.id.c_str(), m.problem.empty() ? "enabled" : "disabled");
        }
    bool changed = added || order.size() != s.mods.size();
    s.mods = std::move(order);
    if (changed) settings_changed();
}
}

fs::path mod_game_file(const std::string& path) { return game_file(path); }

bool mod_for_ukmm(const fs::path& dir) {
    std::error_code ec;
    return fs::exists(dir / "meta.yml", ec) && fs::exists(dir / "manifest.yml", ec);
}

bool mod_folder_usable(const fs::path& dir) {
    std::error_code ec;
    if (mod_for_ukmm(dir)) return false;
    for (const char* sure : {"content", "romfs", "aoc", "options", "logs", "patches"})
        if (fs::is_directory(dir / sure, ec)) return true;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        const std::string name = lower(u8s(e.path().filename()));
        if (e.is_regular_file(ec) && (name == "rules.txt" || name == "mod.ini" || name.ends_with(".ips") || name.ends_with(".pchtxt"))) return true;
    }
    return looks_like_content(dir) || numbered(dir);
}

void mods_prepare(const std::function<void(int, int)>& progress) {
    if (g_items.empty() && g_notes.empty()) return;
    std::vector<MergeItem> items;
    for (auto& [key, item] : g_items) items.push_back(std::move(item));
    g_items.clear();
    const auto t0 = std::chrono::steady_clock::now();
    const MergeResult made = mods_merge(items, {g_notes, {!g_cfg.dlc_dir.empty(), game_languages()}, game_file}, game_file(kSizeTable), g_cfg.user_root / "cache" / "mods", progress);
    std::lock_guard lk(g_mtx);
    g_overrides.clear();
    for (auto& [path, file] : made.files) add_file(normalize(path), file, kModPriorityBase * 2, -1);
    g_overrides.clear();
    int joined = 0;
    std::map<std::pair<int, int>, int> together;
    for (auto& [path, note] : made.notes) {
        const int last = note.mods.back();
        for (size_t i = 0; i + 1 < note.mods.size(); i++) {
            if (path == kSizeTable) continue;
            if (!note.joined) g_overrides[{last, note.mods[i]}]++;
            else for (size_t k = i + 1; k < note.mods.size(); k++) together[{note.mods[i], note.mods[k]}]++, together[{note.mods[k], note.mods[i]}]++;
        }
        joined += note.joined;
        if (note.joined && note.clashes)
            for (auto& m : g_mods) m.clashes += m.name == g_owner_names[last] ? note.clashes : 0;
    }
    for (auto& [pair, count] : together)
        for (auto& m : g_mods)
            if (m.enabled && m.name == g_owner_names[pair.first]) m.joined.emplace_back(g_owner_names[pair.second], count);
    g_heavier_mb = made.heavier_mb;
    logf("mods: the game's files need %d MB more in all%s", g_heavier_mb, mods_need_memory() ? ", extended memory is on" : "");
    logf("mods: %zu files checked, %d combined, %zu made, in %.1f s", items.size(), joined, made.files.size(),
         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}

void mods_init() {
    std::lock_guard lk(g_mtx);
    g_files.clear();
    g_dirs.clear();
    g_items.clear();
    g_notes.clear();
    g_overrides.clear();
    g_owner_names.clear();
    g_heavier_mb = 0;
    g_root = find_root();
    g_mods = scan_folder();
    merge_order();
    const auto& order = settings().mods;
    g_launch_signature = signature();
    for (auto& m : g_mods) owner_index(m.name);
    int position = 0, enabled = 0;
    for (auto& [id, on] : order) {
        position++;
        auto it = std::find_if(g_mods.begin(), g_mods.end(), [&](const ModInfo& m) { return m.id == id; });
        if (it == g_mods.end()) continue;
        ModInfo& m = *it;
        m.enabled = on && m.problem.empty();
        m.load_position = position;
        if (!m.enabled) continue;
        if (m.patch_files) {
            const ModPatchResult r = mod_patch_build(u8p(m.folder), m.id, m.name);
            m.patch_pack = u8s(r.pack);
            if (!r.problem.empty()) {
                m.problem = r.problem;
                logf("mods: %s: %s", m.name.c_str(), r.problem.c_str());
            } else logf("mods: %s: %d bytes of code and data patched", m.name.c_str(), r.bytes);
        }
        enabled++;
        int owner = owner_index(m.name), priority = kModPriorityBase + position;
        std::error_code no;
        const bool partial = fs::exists(u8p(m.folder) / "info.json", no) || fs::is_directory(u8p(m.folder) / "logs", no);
        if (!m.content_dir.empty()) m.content_files = add_tree(u8p(m.content_dir), "content/", priority, owner, partial);
        if (!m.aoc_dir.empty()) m.aoc_files = add_tree(u8p(m.aoc_dir), "aoc/", priority, owner, partial);
        add_notes(u8p(m.folder), owner);
        for (const ModOption& o : m.options) {
            const std::string folder = o.folders ? o.values[mod_option_chosen(m, o)] : "";
            if (folder.empty()) continue;
            const fs::path dir = os::any_case(u8p(m.folder) / "options" / u8p(folder));
            std::error_code ec;
            if (const fs::path in = os::any_case(dir / "content"); fs::is_directory(in, ec)) m.content_files += add_tree(in, "content/", priority, owner, partial);
            if (const fs::path in = os::any_case(dir / "aoc"); fs::is_directory(in, ec)) m.aoc_files += add_tree(in, "aoc/", priority, owner, partial);
            add_notes(dir, owner);
            add_packs(dir, m.id + "_" + folder, m);
        }
        logf("mods: %d. %s%s%s: %d content files, %d DLC files%s", position, m.name.c_str(),
             m.version.empty() ? "" : " ", m.version.c_str(), m.content_files, m.aoc_files,
             m.code_patches || !m.patch_pack.empty() || !m.packs.empty() ? ", code patches" : "");
    }
    logf("mods: %zu in %s, %d enabled", g_mods.size(), u8s(g_root).c_str(), enabled);
    g_ready = true;
}

void mods_finish_conflicts() {
    std::lock_guard lk(g_mtx);
    for (auto& m : g_mods) {
        m.wins_over.clear();
        m.loses_to.clear();
    }
    for (auto& [pair, count] : g_overrides) {
        auto [winner, loser] = pair;
        const std::string& wn = g_owner_names[winner];
        const std::string& ln = g_owner_names[loser];
        for (auto& m : g_mods) {
            if (!m.enabled) continue;
            if (m.name == wn) m.wins_over.emplace_back(ln, count);
            if (m.name == ln) m.loses_to.emplace_back(wn, count);
        }
        logf("mods: %s replaces %d files that %s also changes", wn.c_str(), count, ln.c_str());
    }
}

void mods_add_pack_file(const std::string& virtual_path, const std::string& host, int priority, const std::string& pack) {
    fs::path h = u8p(host);
    std::string hn = normalize(u8s(h)), rn = normalize(u8s(g_root));
    if (!rn.empty() && hn.compare(0, rn.size() + 1, rn + "/") == 0) return;
    std::string v = normalize(virtual_path);
    if (!v.empty() && v[0] == '/') v.erase(0, 1);
    std::string key;
    if (v.compare(0, 12, "vol/content/") == 0) key = "content/" + v.substr(12);
    else if (v.compare(0, 7, "vol/aoc") == 0) {
        size_t slash = v.find('/', 7);
        if (slash == std::string::npos) return;
        key = "aoc/" + v.substr(slash + 1);
    } else return;
    std::lock_guard lk(g_mtx);
    add_file(key, h, std::min(priority, kModPriorityBase - 1), owner_index(pack));
}

bool mods_resolve(std::string_view volume, std::string_view rest, fs::path& out) {
    if (g_files.empty()) return false;
    std::string key = std::string(volume) + "/" + normalize(rest);
    std::lock_guard lk(g_mtx);
    auto it = g_files.find(key);
    if (it == g_files.end()) return false;
    out = it->second.host;
    return true;
}

bool mods_list_dir(std::string_view volume, std::string_view rest, std::vector<std::pair<std::string, fs::path>>& out) {
    if (g_dirs.empty()) return false;
    std::string key = std::string(volume);
    std::string r = normalize(rest);
    if (!r.empty()) key += "/" + r;
    std::lock_guard lk(g_mtx);
    auto it = g_dirs.find(key);
    if (it == g_dirs.end()) return false;
    for (auto& [name, child] : it->second) out.emplace_back(name, child.host);
    return true;
}

bool mods_need_memory() {
    constexpr int kHeavy = 400, kPlentyOfRam = 12 * 1024;
    return g_heavier_mb >= kHeavy && SDL_GetSystemRAM() >= kPlentyOfRam;
}

const std::vector<ModInfo>& mods_info() { return g_mods; }
std::string mods_folder() { return u8s(g_root.empty() ? find_root() : g_root); }
bool mods_changed() { return g_ready && signature() != g_launch_signature; }

void mods_refresh() {
    std::lock_guard lk(g_mtx);
    if (g_root.empty()) g_root = find_root();
    std::vector<ModInfo> found = scan_folder();
    for (auto& m : found)
        for (auto& old : g_mods)
            if (old.id == m.id) {
                m.enabled = old.enabled;
                m.load_position = old.load_position;
                m.content_files = old.content_files;
                m.aoc_files = old.aoc_files;
                m.patch_pack = old.patch_pack;
                m.packs = old.packs;
                m.wins_over = old.wins_over;
                m.loses_to = old.loses_to;
                m.joined = old.joined;
                m.clashes = old.clashes;
                if (m.problem.empty() && old.enabled) m.problem = old.problem;
            }
    g_mods = std::move(found);
    merge_order();
    logf("mods: list read again, %zu found", g_mods.size());
}

void mods_open_folder() {
    std::error_code ec;
    fs::create_directories(g_root, ec);
    const std::string url = os::file_url(g_root);
    if (!SDL_OpenURL(url.c_str())) logf("mods: cannot open %s: %s", url.c_str(), SDL_GetError());
}

std::vector<ModPack> mods_code_packs() {
    std::vector<ModPack> out;
    std::vector<const ModInfo*> on;
    for (auto& m : g_mods)
        if (m.enabled && (m.code_patches || !m.patch_pack.empty() || !m.packs.empty())) on.push_back(&m);
    std::sort(on.begin(), on.end(), [](const ModInfo* a, const ModInfo* b) { return a->load_position < b->load_position; });
    for (auto* m : on) {
        if (m->code_patches) {
            out.push_back({u8s(u8p(m->folder) / "rules.txt"), m->name, {}});
            for (const ModOption& o : m->options)
                if (!o.folders) out.back().choices.emplace_back(o.group, o.values[mod_option_chosen(*m, o)]);
        }
        for (auto& p : m->packs) out.push_back({p, m->name, {}});
        if (!m->patch_pack.empty()) out.push_back({u8s(u8p(m->patch_pack) / "rules.txt"), m->name, {}});
    }
    return out;
}
