#include "mods/mods.h"
#include "runtime.h"
#include "menu/ui.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

#include "os/os.h"

std::string settings_text();
bool steam_add(std::string& said);

namespace {
bool g_json = false;

std::string quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

typedef std::vector<std::pair<std::string, std::string>> Pairs;

int show(const Pairs& p) {
    if (g_json) {
        printf("{");
        for (size_t i = 0; i < p.size(); i++) printf("%s%s: %s", i ? ", " : "", quote(p[i].first).c_str(), quote(p[i].second).c_str());
        printf("}\n");
    } else
        for (auto& [k, v] : p) printf("%s=%s\n", k.c_str(), v.c_str());
    return 0;
}

int say(bool ok, const std::string& text) {
    if (g_json) printf("{\"ok\": %s, \"message\": %s}\n", ok ? "true" : "false", quote(text).c_str());
    else fprintf(ok ? stdout : stderr, "%s\n", text.c_str());
    return ok ? 0 : 1;
}

Pairs all_settings() {
    Pairs out;
    std::istringstream in(settings_text());
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq != std::string::npos && line[0] != '#') out.emplace_back(line.substr(0, eq), line.substr(eq + 1));
    }
    return out;
}

int do_settings(const std::vector<std::string>& a) {
    const std::string what = a.size() > 1 ? a[1] : "list";
    const Pairs now = all_settings();
    if (what == "list") return show(now);
    if (a.size() < 3) return say(false, "Name the setting. See: settings list");
    const auto it = std::find_if(now.begin(), now.end(), [&](auto& p) { return p.first == a[2]; });
    if (it == now.end() && a[2].rfind("opt.", 0) != 0) return say(false, "There is no setting called " + a[2] + ". See: settings list");
    if (what == "get") {
        if (it == now.end()) return say(false, a[2] + " is at its default.");
        if (g_json) return show({*it});
        printf("%s\n", it->second.c_str());
        return 0;
    }
    if (what != "set" || a.size() < 4) return say(false, "Use: settings list, settings get <name>, settings set <name> <value>");
    settings_apply(settings(), a[2], a[3]);
    settings_save();
    for (auto& [k, v] : all_settings())
        if (k == a[2]) return say(true, k + "=" + v);
    return say(true, a[2] + " is at its default.");
}

int do_saves(const std::vector<std::string>& a) {
    const std::string what = a.size() > 1 ? a[1] : "list";
    if (what == "backup") {
        const std::string name = saves_backup("manual");
        return say(!name.empty(), name.empty() ? "Nothing to back up yet." : name);
    }
    if (what == "profiles") {
        Pairs p = {{"Main", saves_profile().empty() ? "in use" : ""}};
        for (auto& n : saves_profiles()) p.emplace_back(n, n == saves_profile() ? "in use" : "");
        return show(p);
    }
    if (a.size() > 2 && (what == "create" || what == "copy")) {
        const std::string made = saves_profile_create(a[2], what == "copy");
        return say(!made.empty(), made.empty() ? "That name is taken or cannot be used." : made);
    }
    if (a.size() > 2 && what == "use") {
        const auto all = saves_profiles();
        if (a[2] != "Main" && std::find(all.begin(), all.end(), a[2]) == all.end()) return say(false, "There is no profile called " + a[2] + ". See: saves profiles");
        settings().save_profile = a[2] == "Main" ? "" : a[2];
        settings_save();
        return say(true, a[2] + " is used when the game loads.");
    }
    if (a.size() > 3 && what == "rename") {
        const std::string made = saves_profile_rename(a[2], a[3]);
        return say(!made.empty(), made.empty() ? "It is in use, or the new name is taken or cannot be used." : made);
    }
    if (a.size() > 3 && what == "delete" && a[3] == "--yes") {
        const bool ok = saves_profile_delete(a[2]);
        return say(ok, ok ? a[2] + " is in the " + os::kBin + "." : a[2] + " is in use or does not exist.");
    }
    std::vector<std::string> names;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(saves_backup_root(), ec))
        if (e.is_directory(ec)) names.push_back(u8s(e.path().filename()));
    std::sort(names.rbegin(), names.rend());
    if (what == "list") {
        if (g_json) {
            printf("[");
            for (size_t i = 0; i < names.size(); i++) printf("%s%s", i ? ", " : "", quote(names[i]).c_str());
            printf("]\n");
        } else
            for (auto& n : names) printf("%s\n", n.c_str());
        return 0;
    }
    if (what == "restore" && a.size() > 2) {
        if (std::find(names.begin(), names.end(), a[2]) == names.end()) return say(false, "There is no backup called " + a[2] + ". See: saves list");
        const std::string result = saves_stage_import(saves_backup_root() / u8p(a[2]));
        const bool ok = saves_import_pending();
        return say(ok, ok ? "It is used when the game loads. The save you have now is backed up first." : result);
    }
    return say(false, "Use: saves list, backup, restore <backup>, profiles, use <profile>, create <profile>, copy <profile>, rename <profile> <name>, delete <profile> --yes");
}

int do_mods(const std::vector<std::string>& a) {
    const std::string what = a.size() > 1 ? a[1] : "list";
    std::string said;
    if (what == "add") find_game_folders();
    const bool added = what == "add" && a.size() > 2 && mods_add_now(fs::absolute(u8p(a[2])), said, a.size() > 3 && a[3] == "--download");
    if (what == "add" && !added) return say(false, said.empty() ? "Name the file or folder." : said);
    mods_refresh();
    auto& mods = settings().mods;
    if (added) {
        settings_save();
        return say(true, said);
    }
    if (what == "list") {
        settings_save();
        Pairs p;
        for (auto& [id, on] : mods)
            for (auto& m : mods_info())
                if (m.id == id) p.emplace_back(id, m.problem.empty() ? on ? "on" : "off" : m.problem);
        return show(p);
    }
    if (a.size() > 2 && (what == "on" || what == "off")) {
        const auto it = std::find_if(mods.begin(), mods.end(), [&](auto& m) { return m.first == a[2]; });
        if (it == mods.end()) return say(false, "There is no mod called " + a[2] + ". See: mods list");
        it->second = what == "on";
        settings_save();
        return say(true, a[2] + " is " + what + ".");
    }
    return say(false, "Use: mods list, add <file or folder> [--download], on <mod>, off <mod>");
}
}

void cli_answer_here() { os::use_terminal(); }

int cli_run(int argc, char** argv) {
    std::vector<std::string> a;
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--json") g_json = true;
        else a.push_back(argv[i]);
    }
    static const char* const known[] = {"status", "settings", "saves", "mods", "paths", "log", "add-to-steam", "help", "version"};
    if (a.empty() || std::find_if(std::begin(known), std::end(known), [&](const char* k) { return a[0] == k; }) == std::end(known)) return -1;
    cli_answer_here();
    if (a[0] == "version") {
        printf("%s\n", SHEIKAH_VERSION);
        return 0;
    }
    if (a[0] == "help") {
        printf("status                       Whether the game files and a save were found\n"
               "settings list|get|set        The settings in settings.ini\n"
               "saves list|backup|restore    Backups of the save\n"
               "saves profiles|use|create|copy|rename|delete\n"
               "                             Save profiles\n"
               "mods list|add|on|off         Mods, in the order they load\n"
               "paths                        Where everything is kept\n"
               "log [--previous|--follow]    The game's log\n"
               "add-to-steam                 Adds the game to Steam\n"
               "version, help\n"
               "Add --json for output other programs can read. Without a command the game starts.\n");
        return 0;
    }
    settings_load();
    if (a[0] == "settings") return do_settings(a);
    if (a[0] == "saves") return do_saves(a);
    if (a[0] == "mods") return do_mods(a);
    if (a[0] == "add-to-steam") {
        std::string said;
        const bool ok = steam_add(said);
        return say(ok, said);
    }
    std::error_code ec;
    if (a[0] == "log") {
        const std::string which = a.size() > 1 ? a[1] : "";
        std::ifstream f(g_cfg.user_root / (which == "--previous" ? "runtime.previous.log" : "runtime.log"));
        if (!f) return say(false, "There is no log yet.");
        std::string line;
        for (;;) {
            while (std::getline(f, line)) printf("%s\n", line.c_str());
            if (which != "--follow") return 0;
            fflush(stdout);
            f.clear();
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
    }
    if (a[0] == "paths")
        return show({{"settings", u8s(g_cfg.user_root / "settings.ini")}, {"log", u8s(g_cfg.user_root / "runtime.log")}, {"saves", u8s(saves_folder())},
                     {"backups", u8s(saves_backup_root())}, {"mods", mods_folder()}, {"base", u8s(g_cfg.base_dir)}, {"update", u8s(g_cfg.update_dir)},
                     {"dlc", u8s(g_cfg.dlc_dir)}});
    const bool update = fs::exists(g_cfg.update_dir / "code" / "U-King.rpx", ec), base = fs::is_directory(g_cfg.base_dir / "content", ec),
               dlc = fs::is_directory(g_cfg.dlc_dir / "content", ec), save = fs::exists(saves_folder(), ec);
    return show({{"version", SHEIKAH_VERSION}, {"base", base ? "found" : "missing"}, {"update", update ? "found" : "missing"}, {"dlc", dlc ? "found" : "missing"}, {"recommended", hardware_summary()},
                 {"save", save ? "found" : "none"}, {"save_profile", saves_profile()}, {"import_waiting", saves_import_pending() ? "yes" : "no"}});
}
