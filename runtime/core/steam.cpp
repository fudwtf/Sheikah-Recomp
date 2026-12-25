#include "runtime.h"
#include "menu/ui.h"
#include "os/os.h"

#include <cstring>
#include <fstream>
#include <functional>

uint32_t crc32_of(const std::string& s);

namespace {
fs::path steam_root() {
    if (const char* e = getenv("SHEIKAH_STEAM_ROOT")) return u8p(e);
    return os::steam_folder();
}

bool steam_running() {
    if (getenv("SHEIKAH_STEAM_ROOT")) return false;
    return os::steam_running();
}

bool skip_text(const std::string& d, size_t& at) {
    const size_t end = d.find('\0', at);
    if (end == std::string::npos) return false;
    at = end + 1;
    return true;
}

bool skip_map(const std::string& d, size_t& at, int depth, int& children) {
    children = 0;
    while (at < d.size()) {
        const char kind = d[at++];
        if (kind == 8) return true;
        if (!skip_text(d, at)) return false;
        children++;
        int inner = 0;
        if (kind == 0) {
            if (depth > 8 || !skip_map(d, at, depth + 1, inner)) return false;
        } else if (kind == 1) {
            if (!skip_text(d, at)) return false;
        } else if (kind == 2) at += 4;
        else return false;
    }
    return false;
}

std::string entry(int index, const std::string& name, const std::string& exe, const std::string& dir, const std::string& icon) {
    std::string o;
    auto key = [&](char kind, const char* k) { o += kind; o += k; o += '\0'; };
    auto text = [&](const char* k, const std::string& v) { key(1, k); o += v; o += '\0'; };
    auto number = [&](const char* k, uint32_t v) { key(2, k); o.append((const char*)&v, 4); };
    key(0, std::to_string(index).c_str());
    number("appid", crc32_of(exe + name) | 0x80000000u);
    text("AppName", name);
    text("Exe", exe);
    text("StartDir", dir);
    text("icon", icon);
    text("ShortcutPath", "");
    text("LaunchOptions", "--play");
    number("IsHidden", 0);
    number("AllowDesktopConfig", 1);
    number("AllowOverlay", 1);
    number("OpenVR", 0);
    number("Devkit", 0);
    text("DevkitGameID", "");
    number("DevkitOverrideAppID", 0);
    number("LastPlayTime", 0);
    key(0, "tags");
    o += '\x08';
    o += '\x08';
    return o;
}
}

bool steam_add(std::string& said) {
    std::error_code ec;
    const fs::path root = steam_root();
    if (root.empty() || !fs::is_directory(root / "userdata", ec)) { said = "Steam was not found on this PC."; return false; }
    fs::path user;
    fs::file_time_type newest{};
    for (auto& e : fs::directory_iterator(root / "userdata", ec)) {
        const fs::path local = e.path() / "config" / "localconfig.vdf";
        if (e.path().filename() == "0" || !fs::exists(local, ec)) continue;
        const auto t = fs::last_write_time(local, ec);
        if (user.empty() || t > newest) { user = e.path(); newest = t; }
    }
    if (user.empty()) { said = "Sign in to Steam once, then try again."; return false; }
    if (steam_running()) { said = "Close Steam first (Steam menu, Exit). It would overwrite the change while it runs."; return false; }

    const fs::path exe = os::outer_program();
    const std::string quoted = "\"" + u8s(exe) + "\"", dir = "\"" + u8s(exe.parent_path()) + "\"";
    const fs::path file = user / "config" / "shortcuts.vdf";
    std::string d;
    if (fs::exists(file, ec)) {
        std::ifstream f(file, std::ios::binary);
        d.assign(std::istreambuf_iterator<char>(f), {});
    }
    if (d.empty()) d = std::string("\0shortcuts\0\x08\x08", 13);
    if (d.find(quoted) != std::string::npos) { said = "It is already in your Steam library."; return true; }
    const std::string head("\0shortcuts\0", 11);
    size_t at = head.size();
    int children = 0;
    if (d.size() < 13 || !os::starts_with(std::string_view(d).substr(1), "shortcuts") || d[0] || !skip_map(d, at, 0, children) || at + 1 != d.size() || d[at] != 8) {
        said = "Steam's shortcut list has a form this version does not know, so nothing was changed.";
        return false;
    }
    if (fs::exists(file, ec)) {
        fs::copy_file(file, user / "config" / "shortcuts.vdf.sheikah-backup", fs::copy_options::overwrite_existing, ec);
        if (ec) { said = "Steam's shortcut list could not be backed up, so nothing was changed."; return false; }
    }
    d.insert(at - 1, entry(children, "Breath of the Wild (Sheikah Recomp)", quoted, dir, u8s(exe)));
    const fs::path tmp = user / "config" / "shortcuts.vdf.sheikah-new";
    {
        std::ofstream f(tmp, std::ios::binary);
        f << d;
        if (!f) { said = "Steam's shortcut list could not be written."; return false; }
    }
    fs::rename(tmp, file, ec);
    if (ec) { said = "Steam's shortcut list could not be replaced."; return false; }
    said = "Added. Start Steam to see it in your library.";
    return true;
}
