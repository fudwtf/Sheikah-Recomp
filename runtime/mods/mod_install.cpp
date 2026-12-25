#include "mods.h"
#include "formats.h"
#include "mod_ukmm.h"

#include "os/os.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>

namespace {
std::mutex g_mtx;
std::string g_said;
fs::path g_waiting;
std::atomic<bool> g_busy{false}, g_arrived{false};

void say(const std::string& text) {
    logf("mods: %s", text.c_str());
    std::lock_guard l(g_mtx);
    g_said = text;
}

struct Failed { std::string why; };
struct NeedsFile {};

fs::path dictionary_file() { return g_cfg.user_root / "ukmm" / "zsdic"; }

std::string clean(std::string name) {
    for (char& c : name)
        if ((unsigned char)c < 32 || strchr("<>:\"/\\|?*", c)) c = ' ';
    name.erase(std::unique(name.begin(), name.end(), [](char a, char b) { return a == ' ' && b == ' '; }), name.end());
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    while (!name.empty() && (name.front() == ' ' || name.front() == '.')) name.erase(0, 1);
    return name.substr(0, 80);
}

void unpack(const fs::path& archive, const fs::path& to) {
    if (std::string why; !os::unpack(archive, to, why)) throw Failed{why};
}

std::string small(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

bool title_part(const std::string& name, size_t size) {
    return name.size() == size && std::all_of(name.begin(), name.end(), [](unsigned char c) { return isxdigit(c); });
}

void gather_titles(const fs::path& dir) {
    std::error_code ec;
    std::vector<std::pair<fs::path, bool>> titles;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        const std::string name = small(u8s(e.path().filename()));
        if (!e.is_directory(ec) || name.rfind("0005000", 0) != 0) continue;
        if (title_part(name, 16)) titles.emplace_back(e.path(), name[7] == 'c');
        if (title_part(name, 8))
            for (auto& in : fs::directory_iterator(e.path(), ec))
                if (in.is_directory(ec) && title_part(u8s(in.path().filename()), 8)) titles.emplace_back(in.path(), name[7] == 'c');
    }
    for (auto& [t, dlc] : titles) {
        const fs::path from = os::any_case(t / "content"), to = dir / (dlc ? "aoc" : "content");
        if (!fs::is_directory(from, ec)) continue;
        if (fs::exists(to, ec)) fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        else fs::rename(from, to, ec);
        fs::remove_all(t, ec);
    }
}

struct Found {
    std::vector<fs::path> mods, archives, packages;
};

bool is_archive(const fs::path& p) {
    const std::string kind = small(u8s(p.extension()));
    return kind == ".bnp" || kind == ".zip" || kind == ".7z" || kind == ".rar";
}

void find_mods(const fs::path& dir, int depth, Found& out) {
    gather_titles(dir);
    if (mod_for_ukmm(dir)) { out.packages.push_back(dir); return; }
    if (mod_folder_usable(dir)) { out.mods.push_back(dir); return; }
    std::error_code ec;
    if (depth > 5) return;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        if (e.is_directory(ec)) find_mods(e.path(), depth + 1, out);
        else if (is_archive(e.path())) out.archives.push_back(e.path());
    }
}

bool has_files(const fs::path& mod) {
    std::error_code ec;
    for (const char* d : {"content", "romfs", "aoc", "logs", "options"})
        if (fs::is_directory(os::any_case(mod / d), ec)) return true;
    return !fs::exists(mod / "rules.txt", ec);
}

void look_inside(const fs::path& dir, int depth, Found& out) {
    Found here;
    find_mods(dir, 0, here);
    out.packages.insert(out.packages.end(), here.packages.begin(), here.packages.end());
    out.mods.insert(out.mods.end(), here.mods.begin(), here.mods.end());
    if (depth >= 2 || !here.packages.empty() || std::any_of(here.mods.begin(), here.mods.end(), has_files)) return;
    std::error_code ec;
    for (const fs::path& a : here.archives) {
        fs::path to = a.parent_path() / a.stem();
        while (fs::exists(to, ec)) to += "_";
        fs::create_directories(to, ec);
        try { unpack(a, to); } catch (Failed& e) { logf("mods: %s inside it: %s", u8s(a.filename()).c_str(), e.why.c_str()); continue; }
        look_inside(to, depth + 1, out);
    }
}

fs::path convert(const fs::path& package, const fs::path& to, const std::string& title, bool may_download) {
    if (g_cfg.update_dir.empty()) throw Failed{"it is a UKMM package, and converting it takes your game files, which were not found."};
    if (ukmm_needs_dictionary(package) && !ukmm_dictionary_ready(dictionary_file())) {
        if (!may_download) throw NeedsFile{};
        if (const std::string why = ukmm_dictionary_get(dictionary_file()); !why.empty()) throw Failed{why};
        logf("mods: UKMM's dictionary was downloaded");
    }
    UkmmGame game{mod_game_file, {}, game_languages()};
    if (!g_cfg.dlc_dir.empty()) game.folders.push_back(g_cfg.dlc_dir / "content" / "0010");
    for (const fs::path& root : {g_cfg.update_dir, g_cfg.base_dir})
        if (!root.empty()) game.folders.push_back(root / "content");
    std::atomic<int> shown{-1};
    try {
        const UkmmResult r = ukmm_convert(package, to, dictionary_file(), game, [&](int done, int all) {
            const int percent = done * 100 / all;
            if (shown.exchange(percent) == percent) return;
            std::lock_guard l(g_mtx);
            g_said = "Converting " + title + ": " + std::to_string(percent) + "%";
        });
        logf("mods: %d files of the UKMM package %s were converted, %d were not", r.made, title.c_str(), r.failed);
        if (r.failed) {
            logf("mods: not converted:\n%s", r.first_problem.c_str());
            if (r.failed > r.made) throw Failed{"most of its files are of a kind that cannot be read here."};
            std::ofstream(to / "mod.ini", std::ios::app) << "warning = " << r.failed << " of its files could not be converted. The log names them.\n";
        }
    } catch (formats::Unreadable& e) {
        throw Failed{e.why};
    }
    return to;
}

std::string install(const fs::path& picked, bool may_download) {
    std::error_code ec;
    const fs::path root = u8p(mods_folder()), work = root / ".unpacking";
    const std::string title = u8s(fs::is_directory(picked, ec) ? picked.filename() : picked.stem());
    struct Sweep { fs::path dir; ~Sweep() { std::error_code ec; fs::remove_all(dir, ec); } } sweep{work};
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);
    if (ec) throw Failed{"the mods folder cannot be written to."};
    if (fs::is_directory(picked, ec)) {
        const std::string inside = u8s(fs::weakly_canonical(picked, ec)), home = u8s(fs::weakly_canonical(root, ec));
        if (home.rfind(inside, 0) == 0 || (inside.rfind(home, 0) == 0 && !mod_for_ukmm(picked))) throw Failed{"this folder is already in the mods folder."};
        fs::copy(picked, work / u8p(clean(title)), fs::copy_options::recursive, ec);
        if (ec) throw Failed{"it could not be copied, the drive may be full."};
    } else unpack(picked, work);
    Found all;
    look_inside(work, 0, all);
    std::vector<fs::path>& found = all.mods;
    for (const fs::path& package : all.packages) {
        const fs::path to = work / ("converted " + std::to_string(found.size())) / (package == work ? u8p(clean(title)) : package.filename());
        found.push_back(convert(package, to, title, may_download));
    }
    if (found.empty()) throw Failed{"there is nothing in it that this game can load."};
    std::string names;
    for (auto& mod : found) {
        std::string name = found.size() == 1 ? clean(title) : clean(u8s(mod.filename()));
        if (name.empty()) name = "Mod";
        fs::path to = root / u8p(name);
        for (int n = 2; fs::exists(to, ec); n++) to = root / u8p(name + " " + std::to_string(n));
        fs::rename(mod, to, ec);
        if (ec) throw Failed{"it could not be moved into the mods folder."};
        names += (names.empty() ? "" : ", ") + u8s(to.filename());
    }
    return "Added " + names + ". It is used when the game loads.";
}
}

bool mods_add_now(const fs::path& picked, std::string& said, bool may_download) {
    const std::string name = u8s(picked.filename());
    try {
        said = install(picked, may_download);
        return true;
    } catch (NeedsFile&) {
        said = name + " is a UKMM package. Opening one takes a 110 KB file that is part of UKMM. It is downloaded once, from UKMM's page on GitHub, if you allow it.";
        std::lock_guard l(g_mtx);
        g_waiting = picked;
    } catch (Failed& e) {
        said = name + " was not added: " + e.why;
    } catch (std::exception& e) {
        said = name + " was not added: " + e.what();
    }
    return false;
}

void mods_add(const fs::path& picked, bool may_download) {
    if (g_busy.exchange(true)) return;
    {
        std::lock_guard l(g_mtx);
        g_waiting.clear();
    }
    say("Adding " + u8s(picked.filename()) + "...");
    std::thread([picked, may_download] {
        std::string said;
        if (mods_add_now(picked, said, may_download)) g_arrived = true;
        say(said);
        g_busy = false;
    }).detach();
}

bool mods_add_waits() {
    std::lock_guard l(g_mtx);
    return !g_waiting.empty();
}

void mods_add_allow() {
    fs::path picked;
    {
        std::lock_guard l(g_mtx);
        picked = g_waiting;
    }
    if (!picked.empty()) mods_add(picked, true);
}

std::string mods_said() {
    if (g_arrived.exchange(false)) mods_refresh();
    std::lock_guard l(g_mtx);
    return g_said;
}

void mods_remove(const std::string& id) {
    std::error_code ec;
    const fs::path dir = u8p(mods_folder()) / u8p(id);
    if (id.empty() || dir.filename() != u8p(id) || !fs::is_directory(dir, ec)) return;
    const bool ok = os::to_bin(dir);
    say(ok ? id + " is in the " + os::kBin + "." : id + " could not be removed. The game may be using it: turn the mod off, load the game again, then try once more.");
    mods_refresh();
}
