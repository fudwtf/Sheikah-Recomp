#include "core/runtime.h"
#include "menu/ui.h"
#include "os/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

namespace fs = std::filesystem;

namespace {
constexpr size_t kKeepBackups = 5;
std::mutex g_mtx;
std::recursive_mutex g_place_lock;
std::optional<std::string> g_profile;
std::optional<fs::path> g_profile_root, g_save_root;

fs::path g_custom;
fs::path wanted_dir() { return saves_profile().empty() ? u8p(settings().save_dir) : fs::path(); }

fs::path save_root() {
    std::lock_guard lock(g_place_lock);
    if (!g_save_root) g_save_root = [] {
        const fs::path own = saves_profile_root() / "save", want = wanted_dir();
        if (want.empty()) return own;
        std::error_code ec;
        fs::create_directories(want, ec);
        if (fs::is_directory(want, ec)) {
            g_custom = want;
            return want;
        }
        logf("saves: the save folder %s cannot be used, using %s", u8s(want).c_str(), u8s(own).c_str());
        overlay_notify("The save folder " + u8s(want) + " is missing. Your saves in the default folder are used.", 9000);
        g_custom = want;
        return own;
    }();
    return *g_save_root;
}
fs::path staging_root() { return saves_profile_root() / "save_import"; }

std::string clean_name(std::string n) {
    for (auto& c : n)
        if ((unsigned char)c < 32 || strchr("<>:\"/\\|?*", c)) c = ' ';
    while (!n.empty() && (n.back() == ' ' || n.back() == '.')) n.pop_back();
    while (!n.empty() && (n.front() == ' ' || n.front() == '.')) n.erase(0, 1);
    return n.substr(0, 40);
}

bool has_files(const fs::path& dir) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) return true;
    return false;
}

bool valid_user_dir(const fs::path& user) {
    std::error_code ec;
    const fs::path acct = user / "80000001";
    if (!fs::is_directory(acct, ec)) return false;
    if (fs::exists(acct / "option.sav", ec)) return true;
    for (int slot = 0; slot < 8; slot++)
        if (fs::exists(acct / std::to_string(slot) / "game_data.sav", ec)) return true;
    return false;
}

std::string cemu_title() {
    char id[16];
    snprintf(id, sizeof id, "%08x", (uint32_t)game_title_id());
    return id;
}

fs::path find_user_dir(const fs::path& picked) {
    std::error_code ec;
    std::vector<fs::path> candidates = {picked, picked / "user"};
    if (picked.filename() == "80000001") candidates.push_back(picked.parent_path());
    if (picked.parent_path().filename() == "80000001") candidates.push_back(picked.parent_path().parent_path());
    for (const std::string& tid : {cemu_title(), std::string("101c9400"), std::string("101c9500"), std::string("101c9300")})
        for (const char* base : {"usr/save/00050000", "mlc01/usr/save/00050000", "00050000", "."})
            candidates.push_back(picked / base / tid / "user");
    for (auto& c : candidates)
        if (valid_user_dir(c)) return c;
    return {};
}

void prune_backups(const fs::path& root, size_t keep) {
    std::error_code ec;
    std::vector<fs::path> dirs;
    for (auto& e : fs::directory_iterator(root, ec))
        if (e.is_directory(ec)) dirs.push_back(e.path());
    std::sort(dirs.begin(), dirs.end());
    while (dirs.size() > keep) {
        fs::remove_all(dirs.front(), ec);
        dirs.erase(dirs.begin());
    }
}

std::string stamp() {
    char b[32];
    time_t t = time(nullptr);
    strftime(b, sizeof b, "%Y-%m-%d_%H-%M-%S", localtime(&t));
    return b;
}

std::string backup_locked(const char* reason) {
    std::error_code ec;
    if (!has_files(save_root())) return {};
    std::string name = stamp() + (reason && *reason ? std::string("_") + reason : std::string());
    fs::path dst = saves_backup_root() / u8p(name);
    fs::create_directories(dst, ec);
    fs::copy(save_root(), dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        logf("saves: backup to %s failed: %s", u8s(dst).c_str(), ec.message().c_str());
        fs::remove_all(dst, ec);
        return {};
    }
    prune_backups(saves_backup_root(), kKeepBackups);
    logf("saves: backed up to %s", u8s(dst).c_str());
    return name;
}
}

std::string saves_profile() {
    std::lock_guard lock(g_place_lock);
    if (!g_profile) g_profile = [] {
        const std::string want = clean_name(settings().save_profile);
        std::error_code ec;
        return !want.empty() && fs::is_directory(g_cfg.user_root / "profiles" / u8p(want), ec) ? want : std::string();
    }();
    return *g_profile;
}

fs::path saves_profile_root() {
    std::lock_guard lock(g_place_lock);
    if (!g_profile_root) g_profile_root = saves_profile().empty() ? g_cfg.user_root : g_cfg.user_root / "profiles" / u8p(saves_profile());
    return *g_profile_root;
}

bool saves_reopen() {
    std::lock_guard lock(g_place_lock);
    const fs::path before = save_root();
    g_profile.reset();
    g_profile_root.reset();
    g_save_root.reset();
    g_custom.clear();
    if (before == save_root()) return false;
    logf("saves: using %s", u8s(save_root()).c_str());
    return true;
}

fs::path saves_profile_folder(const std::string& name) {
    if (name == saves_profile()) return save_root();
    if (!name.empty()) return g_cfg.user_root / "profiles" / u8p(clean_name(name)) / "save";
    return settings().save_dir.empty() ? g_cfg.user_root / "save" : u8p(settings().save_dir);
}

std::string saves_change_folder(const fs::path& picked) {
    std::error_code ec;
    if (!picked.empty()) {
        const fs::path probe = picked / ".sheikah-write-test";
        const bool ok = fs::create_directory(probe, ec) && !ec;
        fs::remove(probe, ec);
        if (!ok) return "Nothing can be written in that folder. Pick another one.";
        const fs::path user = find_user_dir(picked);
        settings().save_dir = u8s(user.empty() ? picked : user);
        logf("saves: save folder set to %s", settings().save_dir.c_str());
        settings_changed();
        return user.empty() ? "The folder has no save yet. The game starts a new one there when it loads." : "The save in that folder is used when the game loads.";
    }
    settings().save_dir.clear();
    logf("saves: save folder set back to the default");
    settings_changed();
    return "The default folder is used when the game loads.";
}

bool saves_folder_changed() {
    save_root();
    return saves_profile().empty() && u8p(settings().save_dir) != g_custom;
}

std::vector<std::string> saves_profiles() {
    std::vector<std::string> r;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(g_cfg.user_root / "profiles", ec))
        if (e.is_directory(ec)) r.push_back(u8s(e.path().filename()));
    std::sort(r.begin(), r.end());
    return r;
}

std::string saves_profile_create(const std::string& wanted, bool copy) {
    std::lock_guard lk(g_mtx);
    const std::string name = clean_name(wanted);
    if (name.empty()) return {};
    std::error_code ec;
    const fs::path dir = g_cfg.user_root / "profiles" / u8p(name);
    if (fs::exists(dir, ec)) return {};
    fs::create_directories(dir / "save", ec);
    if (!ec && copy && has_files(save_root())) fs::copy(save_root(), dir / "save", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        logf("saves: profile %s could not be made: %s", name.c_str(), ec.message().c_str());
        return {};
    }
    logf("saves: new profile %s%s", name.c_str(), copy ? " from the current save" : "");
    return name;
}

std::string saves_profile_rename(const std::string& from, const std::string& to) {
    std::lock_guard lk(g_mtx);
    const std::string old = clean_name(from), name = clean_name(to);
    std::error_code ec;
    const fs::path root = g_cfg.user_root / "profiles";
    if (old.empty() || name.empty() || old == saves_profile() || !fs::is_directory(root / u8p(old), ec) || fs::exists(root / u8p(name), ec)) return {};
    fs::rename(root / u8p(old), root / u8p(name), ec);
    logf("saves: profile %s renamed to %s: %s", old.c_str(), name.c_str(), ec ? ec.message().c_str() : "ok");
    return ec ? std::string() : name;
}

bool saves_profile_delete(const std::string& wanted) {
    std::lock_guard lk(g_mtx);
    const std::string name = clean_name(wanted);
    std::error_code ec;
    const fs::path dir = g_cfg.user_root / "profiles" / u8p(name);
    if (name.empty() || name == saves_profile() || !fs::is_directory(dir, ec)) return false;
    const bool ok = os::to_bin(dir);
    logf("saves: profile %s %s", name.c_str(), ok ? (std::string("moved to the ") + os::kBin).c_str() : "could not be deleted");
    return ok;
}

std::string saves_export(const fs::path& to) {
    std::lock_guard lk(g_mtx);
    if (!has_files(save_root())) return "There is no save to export yet.";
    std::error_code ec;
    const fs::path dir = to / u8p("Breath of the Wild save " + stamp()) / "user";
    fs::create_directories(dir, ec);
    std::error_code failed = ec;
    for (const char* sub : {"80000001", "common"})
        if (!failed && fs::is_directory(save_root() / sub, ec)) fs::copy(save_root() / sub, dir / sub, fs::copy_options::recursive, failed);
    if (failed) return "Could not export the save: " + failed.message();
    logf("saves: exported to %s", u8s(dir).c_str());
    return "Exported to " + u8s(dir.parent_path()) + ". For Cemu, copy its user folder over mlc01/usr/save/00050000/" + cemu_title() + "/user.";
}

void saves_note_written() {
    if (!settings().retain_saves) return;
    static std::atomic<int> pending{0};
    const int mine = ++pending;
    std::thread([mine] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        if (pending == mine) saves_keep_manual();
    }).detach();
}

fs::path saves_folder() { return save_root(); }
fs::path saves_backup_root() { return saves_profile_root() / "save_backups"; }

std::string saves_backup(const char* reason) {
    std::lock_guard lk(g_mtx);
    return backup_locked(reason);
}

bool saves_import_pending() {
    std::error_code ec;
    return fs::is_directory(staging_root() / "80000001", ec);
}

std::string saves_stage_import(const fs::path& picked) {
    std::lock_guard lk(g_mtx);
    const fs::path user = find_user_dir(picked);
    if (user.empty())
        return "No Breath of the Wild save found there. Pick the folder that holds 80000001 (Cemu: mlc01/usr/save/00050000/" + cemu_title() + "/user).";
    std::error_code ec;
    fs::remove_all(staging_root(), ec);
    fs::create_directories(staging_root(), ec);
    std::error_code failed = ec;
    for (const char* sub : {"80000001", "common"})
        if (!failed && fs::is_directory(user / sub, ec)) fs::copy(user / sub, staging_root() / sub, fs::copy_options::recursive, failed);
    if (failed || !valid_user_dir(staging_root())) {
        fs::remove_all(staging_root(), ec);
        return failed ? "Could not copy the save: " + failed.message() : "Could not copy the save.";
    }
    logf("saves: staged an import from %s", u8s(user).c_str());
    return "Save imported. It replaces the current one the next time Sheikah Recomp starts (the current save is backed up first).";
}

fs::path saves_other_copy() {
    if (os::launcher_data().empty()) return {};
    const fs::path other = os::data_home() / "SheikahRecomp";
    std::error_code ec;
    if (fs::equivalent(other, g_cfg.user_root, ec) || !valid_user_dir(other / "save")) return {};
    return other;
}

bool saves_none_yet() { return !has_files(save_root()); }

std::string saves_take_other_copy() {
    const fs::path other = saves_other_copy();
    if (other.empty()) return "No other copy of Sheikah Recomp with a save was found.";
    const std::string said = saves_stage_import(other / "save");
    if (!saves_import_pending()) return said;
    std::ifstream f(other / "settings.ini");
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#' || line[0] == ';') continue;
        const std::string key = line.substr(0, eq);
        std::string value = line.substr(eq + 1);
        value.erase(value.find_last_not_of(" \r") + 1);
        if (key == "base" || key == "update" || key == "dlc" || key == "mod" || key == "mod_choice" || key == "save_dir" || key == "save_profile") continue;
        settings_apply(settings(), key, value);
    }
    settings_changed();
    logf("settings: taken from %s", u8s(other).c_str());
    return "The other copy's settings are in use. Its save takes its place when the game loads.";
}

std::string saves_startup() {
    std::lock_guard lk(g_mtx);
    std::error_code ec;
    std::string note;
    if (saves_import_pending()) {
        backup_locked("before_import");
        for (const char* sub : {"80000001", "common"}) {
            if (!fs::is_directory(staging_root() / sub, ec)) continue;
            fs::remove_all(save_root() / sub, ec);
            fs::create_directories(save_root(), ec);
            fs::rename(staging_root() / sub, save_root() / sub, ec);
            if (ec) {
                ec.clear();
                fs::copy(staging_root() / sub, save_root() / sub, fs::copy_options::recursive, ec);
            }
        }
        fs::remove_all(staging_root(), ec);
        logf("saves: imported save applied");
        note = "Imported save is in place. The previous save was backed up.";
    } else if (settings().save_backups) {
        backup_locked("");
    }
    return note;
}
