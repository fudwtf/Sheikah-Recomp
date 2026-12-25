#include "core/json.h"
#include "mod_notes.h"
#include "mods.h"
#include "os/os.h"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace {
std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::string plain(std::string v) {
    const size_t a = v.find_first_not_of(" \t\r\""), b = v.find_last_not_of(" \t\r\"");
    return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}

bool same(std::string a, const char* b) {
    for (char& c : a) c = (char)tolower((unsigned char)c);
    return a == b;
}

void read_presets(const fs::path& rules, ModInfo& m) {
    struct Preset { std::string name, category, condition; bool standard = false; };
    std::vector<Preset> presets;
    std::ifstream f(rules);
    bool inside = false;
    for (std::string line; std::getline(f, line);) {
        line = plain(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            inside = same(line, "[preset]");
            if (inside) presets.emplace_back();
            continue;
        }
        const size_t eq = line.find('=');
        if (!inside || eq == std::string::npos) continue;
        const std::string k = plain(line.substr(0, eq)), v = plain(line.substr(eq + 1));
        Preset& p = presets.back();
        if (same(k, "name")) p.name = v;
        else if (same(k, "category")) p.category = v;
        else if (same(k, "condition")) p.condition = v;
        else if (same(k, "default")) p.standard = v == "1" || same(v, "true");
    }
    for (const Preset& p : presets) {
        if (p.name.empty()) continue;
        auto it = std::find_if(m.options.begin(), m.options.end(), [&](const ModOption& o) { return !o.folders && o.group == p.category; });
        if (it == m.options.end()) {
            m.options.push_back({p.category, p.category.empty() ? "Version" : p.category, "", {}, {}, 0, false});
            it = m.options.end() - 1;
        }
        if (std::find(it->values.begin(), it->values.end(), p.name) != it->values.end()) continue;
        if (p.standard) it->standard = (int)it->names.size();
        it->names.push_back(p.name);
        it->values.push_back(p.name);
    }
    std::erase_if(m.options, [](const ModOption& o) { return o.names.size() < 2; });
}

void read_bcml(const fs::path& dir, ModInfo& m) {
    const Json info = Json::read(read_text(dir / "info.json"));
    if (info.kind != Json::Map) return;
    if (!info["name"].text.empty()) m.name = info["name"].text;
    if (!info["version"].text.empty()) m.version = info["version"].text;
    if (!info["desc"].text.empty()) m.description = info["desc"].text.substr(0, 400);
    std::error_code ec;
    const auto usable = [&](const std::string& folder) { return !folder.empty() && folder.find("..") == std::string::npos && fs::is_directory(os::any_case(dir / "options" / u8p(folder)), ec); };
    for (const Json& o : info["options"]["multi"].list)
        if (const std::string folder = o["folder"].text; usable(folder))
            m.options.push_back({folder, o["name"].text.empty() ? folder : o["name"].text, o["desc"].text, {"Off", "On"}, {"", folder}, o["default"].yes() ? 1 : 0, true});
    for (const Json& group : info["options"]["single"].list) {
        ModOption made{group["name"].text, group["name"].text, group["desc"].text, {}, {}, 0, true};
        const bool needed = same(group["required"].text, "true");
        if (!needed) made.names.push_back("None"), made.values.push_back("");
        for (const Json& o : group["options"].list)
            if (const std::string folder = o["folder"].text; usable(folder)) {
                made.names.push_back(o["name"].text.empty() ? folder : o["name"].text);
                made.values.push_back(folder);
                if (o["default"].yes()) made.standard = (int)made.values.size() - 1;
            }
        if (made.names.size() > 1 || (needed && !made.names.empty())) m.options.push_back(std::move(made));
    }
    if (const std::string left = notes_left_out(dir / "logs"); !left.empty())
        m.warning = "Made with BCML. Its notes hold changes of a kind that cannot be read here (" + left + "). If something is missing, use the mod's normal download.";
}
}

void read_mod_options(const fs::path& dir, ModInfo& m) {
    std::error_code ec;
    if (fs::exists(dir / "rules.txt", ec)) read_presets(dir / "rules.txt", m);
    if (fs::exists(dir / "info.json", ec)) read_bcml(dir, m);
}

int mod_option_chosen(const ModInfo& m, const ModOption& o) {
    const auto& all = settings().mod_choices;
    if (const auto it = all.find(m.id + "|" + o.group); it != all.end())
        if (const auto at = std::find(o.names.begin(), o.names.end(), it->second); at != o.names.end()) return (int)(at - o.names.begin());
    return o.standard;
}

void mod_option_choose(const ModInfo& m, const ModOption& o, int i) {
    if (i < 0 || (size_t)i >= o.names.size()) return;
    auto& all = settings().mod_choices;
    const std::string key = m.id + "|" + o.group;
    if (i == o.standard) all.erase(key);
    else all[key] = o.names[i];
}
