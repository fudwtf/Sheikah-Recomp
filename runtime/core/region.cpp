#include "runtime.h"
#include "menu/ui.h"
#include <algorithm>
#include <fstream>
#include <mutex>
#include <regex>

namespace {
std::once_flag g_once;
int g_region = kRegionUSA;
std::vector<std::string> g_langs;

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

int region_from_meta(const fs::path& dir) {
    if (dir.empty()) return 0;
    std::smatch m;
    std::string meta = read_text(dir / "meta" / "meta.xml");
    if (!std::regex_search(meta, m, std::regex("<title_id[^>]*>([0-9A-Fa-f]{16})<"))) return 0;
    std::string tid = m[1];
    for (auto& c : tid) c = (char)toupper(c);
    if (tid.substr(8) == "101C9300") return kRegionJPN;
    if (tid.substr(8) == "101C9400") return kRegionUSA;
    if (tid.substr(8) == "101C9500") return kRegionEUR;
    return 0;
}

void detect() {
    g_region = region_from_meta(g_cfg.base_dir);
    if (!g_region) g_region = region_from_meta(g_cfg.update_dir);
    if (!g_region) g_region = region_from_meta(g_cfg.dlc_dir);
    if (!g_region) {
        std::error_code missing;
        const auto has = [&](const char* pack) {
            return fs::exists(g_cfg.base_dir / "content" / "Pack" / pack, missing) || fs::exists(g_cfg.update_dir / "content" / "Pack" / pack, missing);
        };
        g_region = has("Bootup_EUen.pack") ? kRegionEUR : has("Bootup_JPja.pack") ? kRegionJPN : kRegionUSA;
    }
    const char* prefix = g_region == kRegionJPN ? "JP" : g_region == kRegionEUR ? "EU" : "US";
    std::error_code ec;
    for (const fs::path& root : {g_cfg.base_dir, g_cfg.update_dir}) {
        if (root.empty()) continue;
        for (auto& e : fs::directory_iterator(root / "content" / "Pack", ec)) {
            std::string n = u8s(e.path().filename());
            if (n.size() == 16 && n.rfind("Bootup_", 0) == 0 && n.compare(7, 2, prefix) == 0 &&
                n.compare(11, 5, ".pack") == 0) {
                std::string code = n.substr(7, 4);
                if (std::find(g_langs.begin(), g_langs.end(), code) == g_langs.end()) g_langs.push_back(code);
            }
        }
    }
    std::sort(g_langs.begin(), g_langs.end());
    std::string list;
    for (auto& l : g_langs) list += " " + l;
    logf("region: %s, languages:%s", prefix, list.empty() ? " (none found)" : list.c_str());
}
}

int game_region() {
    std::call_once(g_once, detect);
    return g_region;
}

uint64_t game_title_id() {
    switch (game_region()) {
        case kRegionJPN: return 0x00050000101C9300ull;
        case kRegionEUR: return 0x00050000101C9500ull;
        default: return 0x00050000101C9400ull;
    }
}
uint64_t sheikah_title_id() { return game_title_id(); }

std::vector<std::string> game_languages() {
    game_region();
    return g_langs;
}

std::string game_language_name(const std::string& code) {
    std::string l = code.size() == 4 ? code.substr(2) : code;
    if (l == "en") return code.rfind("EU", 0) == 0 ? "English (UK)" : "English";
    if (l == "fr") return code.rfind("US", 0) == 0 ? "French (Canada)" : "French";
    if (l == "es") return code.rfind("US", 0) == 0 ? "Spanish (Latin America)" : "Spanish";
    if (l == "de") return "German";
    if (l == "it") return "Italian";
    if (l == "nl") return "Dutch";
    if (l == "ru") return "Russian";
    if (l == "ja") return "Japanese";
    return code;
}

std::string game_language() {
    const auto& langs = game_languages();
    const std::string& want = settings().language;
    for (auto& l : langs)
        if (l.substr(2) == want) return l;
    for (auto& l : langs)
        if (l.substr(2) == "en") return l;
    if (!langs.empty()) return langs.front();
    return game_region() == kRegionJPN ? "JPja" : game_region() == kRegionEUR ? "EUen" : "USen";
}

uint32_t game_cafe_language() {
    std::string l = game_language().substr(2);
    if (l == "ja") return 0;
    if (l == "fr") return 2;
    if (l == "de") return 3;
    if (l == "it") return 4;
    if (l == "es") return 5;
    if (l == "nl") return 8;
    if (l == "ru") return 10;
    return 1;
}

uint32_t game_cafe_country() {
    switch (game_region()) {
        case kRegionJPN: return 1;
        case kRegionEUR: return 110;
        default: return 49;
    }
}
