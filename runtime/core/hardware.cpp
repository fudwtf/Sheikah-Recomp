#include "menu/ui.h"
#include "os/os.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <thread>
#include <tuple>
#include <vector>

void menu_preset(Settings& s, int level);

namespace {
enum { Low, Medium, High, Ultra, Extreme, Handheld };
constexpr const char* kNames[] = {"Low", "Medium", "High", "Ultra", "Extreme", "Handheld"};
constexpr unsigned kNvidia = 0x10DE, kAmd = 0x1002, kIntel = 0x8086;

struct Pc {
    std::string card;
    unsigned maker = 0;
    double card_gb = 0, power = 0;
    int threads = 0, ram_gb = 0, width = 1920, height = 1080, hz = 60;
    bool rtx = false;
};

int number_after(const std::string& name, const char* word) {
    const size_t at = name.find(word);
    if (at == std::string::npos) return 0;
    size_t i = at + std::char_traits<char>::length(word);
    while (i < name.size() && !isdigit((unsigned char)name[i])) {
        if (!strchr(" ()", name[i]) && !isalpha((unsigned char)name[i])) return 0;
        i++;
    }
    int n = 0;
    while (i < name.size() && isdigit((unsigned char)name[i])) n = n * 10 + (name[i++] - '0');
    return n;
}

struct Named { const char* in; double power; };
double named(const std::string& name, std::initializer_list<Named> list) {
    for (const Named& one : list)
        if (name.find(one.in) != std::string::npos) return one.power;
    return 0;
}

double nvidia_power(int n) {
    if (n < 1000 || n > 9999) return 0;
    const int year = n / 100, kind = n % 100 / 10;
    const double by_year = year >= 50 ? 1.15 : year >= 40 ? 1.0 : year >= 30 ? 0.8 : year >= 20 ? 0.65 : year >= 16 ? 0.5 : 0.4;
    static const double by_kind[] = {0.1, 0.1, 0.2, 0.3, 0.4, 0.65, 1.0, 1.6, 2.4, 3.3};
    return by_year * by_kind[kind];
}

double old_nvidia_power(const std::string& name) {
    if (const int n = number_after(name, "GTX"); n >= 400 && n < 1000) {
        static const double by_kind[] = {0.05, 0.05, 0.05, 0.05, 0.08, 0.19, 0.25, 0.38, 0.45, 0.54};
        const double by_year = n >= 900 ? 1.0 : n >= 800 ? 0.9 : n >= 700 ? 0.75 : 0.6;
        return by_year * by_kind[n % 100 / 10] * (name.find(std::to_string(n) + "M") != std::string::npos ? 0.6 : 1);
    }
    if (const int n = number_after(name, "Quadro M")) return 0.06 + n * 0.00005;
    if (const int n = number_after(name, "Quadro P")) return 0.05 + n * 0.0001;
    if (const double power = named(name, {{"MX570", 0.26}, {"MX550", 0.18}, {"MX450", 0.17}, {"MX", 0.1}, {"GT ", 0.08}, {"Quadro K", 0.12}, {"T400", 0.14}, {"T500", 0.17}})) return power;
    const int n = number_after(name, "GeForce");
    return n >= 100 && n < 1000 && name.find("GTX") == std::string::npos ? 0.07 : 0;
}

double amd_power(int n) {
    if (n >= 9000 && n < 10000) return n % 100 >= 70 ? 2.1 : 1.2;
    if (n >= 5000 && n < 8000) {
        static const double by_kind[] = {0.2, 0.2, 0.3, 0.35, 0.4, 0.6, 1.0, 1.4, 1.8, 2.5};
        return by_kind[n / 100 % 10] * (n >= 7000 ? 1.0 : n >= 6000 ? 0.85 : 0.7);
    }
    static const double by_kind[] = {0.08, 0.08, 0.08, 0.08, 0.08, 0.11, 0.23, 0.32, 0.4, 0.42};
    return n >= 400 && n < 700 ? by_kind[n % 100 / 10] * (n < 500 ? 0.9 : 1) : 0;
}

double old_amd_power(const std::string& name) {
    if (const double power = named(name, {{"Vega M", 0.25}, {"R5 ", 0.05}, {"R7 2", 0.08}, {"R7 3", 0.15}, {"R7 M", 0.07}, {"R9 M", 0.15}, {"R9 27", 0.17}, {"R9 28", 0.24},
            {"R9 36", 0.15}, {"R9 37", 0.19}, {"R9 38", 0.24}, {"R9 2", 0.36}, {"R9 3", 0.36}, {"HD 79", 0.24}, {"HD ", 0.1}, {"WX 2", 0.09}, {"WX 3", 0.12},
            {"WX 4", 0.18}, {"WX 5", 0.24}, {"WX 7", 0.35}, {"FirePro", 0.15}})) return power;
    const int n = number_after(name, "Radeon");
    return n >= 400 && n < 700 && name.find("Pro") == std::string::npos ? 0.08 : amd_power(n);
}

bool built_in(const Pc& p) {
    if (p.maker == kNvidia) return false;
    if (p.card_gb <= 2.2) return true;
    if (p.maker == kIntel) return !number_after(p.card, "Arc") && p.card.find("Xe MAX") == std::string::npos;
    if (p.maker != kAmd || p.card.find("(RADV") != std::string::npos) return false;
    const int vega = number_after(p.card, "Vega");
    return (vega > 1 && vega < 12) || named(p.card, {{"Radeon(TM) Graphics", 1}, {"Radeon (TM) Graphics", 1}, {"Radeon Graphics", 1}, {"R2 Graphics", 1}, {"R3 Graphics", 1}, {"R4 Graphics", 1},
        {"R5 Graphics", 1}, {"R6 Graphics", 1}, {"R7 Graphics", 1}, {" 610M", 1}, {" 660M", 1}, {" 680M", 1}, {" 740M", 1}, {" 760M", 1}, {" 780M", 1}, {" 840M", 1}, {" 860M", 1},
        {" 880M", 1}, {" 890M", 1}, {"8040S", 1}, {"8050S", 1}, {"8060S", 1}});
}

double power_of(const Pc& p) {
    const std::string& n = p.card;
    if (built_in(p)) {
        const double power = named(n, {{"8060S", 0.8}, {"8050S", 0.8}, {"8040S", 0.4}, {" 890M", 0.33}, {" 880M", 0.3}, {" 860M", 0.27}, {" 840M", 0.17}, {" 780M", 0.3}, {" 760M", 0.2},
            {" 740M", 0.16}, {" 680M", 0.27}, {" 660M", 0.16}, {"Arc", 0.3}});
        return power > 0 ? power : 0.12;
    }
    const bool laptop = n.find("Laptop") != std::string::npos || n.find("Mobile") != std::string::npos;
    double power = 0;
    if (p.maker == kNvidia) {
        power = n.find("GTX") != std::string::npos ? nvidia_power(number_after(n, "GTX")) : n.find("GeForce RTX") != std::string::npos ? nvidia_power(number_after(n, "RTX")) : 0;
        if (power <= 0) power = std::min(old_nvidia_power(n), p.card_gb / 10);
    } else if (p.maker == kAmd) {
        power = amd_power(number_after(n, "RX"));
        if (power <= 0) power = old_amd_power(n);
    } else if (p.maker == kIntel) {
        const int arc = number_after(n, "Arc");
        power = arc % 1000 >= 700 ? 0.85 : arc % 1000 >= 500 ? 1.0 : arc ? 0.35 : 0.13;
    }
    if (power > 0) return laptop ? power * 0.8 : power;
    return std::clamp(p.card_gb / 10, 0.1, 1.2);
}

std::vector<Pc> look() {
    Pc p;
    p.threads = (int)std::thread::hardware_concurrency();
    p.ram_gb = (int)std::lround(os::memory_total() / 1073741824.0);
    os::screen(p.width, p.height, p.hz);
    std::vector<Pc> all;
    if (const char* e = getenv("SHEIKAH_PC")) {
        std::istringstream parts(e);
        for (std::string part; std::getline(parts, part, ';');) {
            Pc one = p;
            char name[128] = {};
            if (sscanf(part.c_str(), "%127[^,],%x,%lf,%d,%d,%dx%d,%d", name, &one.maker, &one.card_gb, &one.threads, &one.ram_gb, &one.width, &one.height, &one.hz) < 3) continue;
            one.card = name;
            all.push_back(one);
        }
    }
    if (all.empty())
        for (const os::Card& card : os::cards()) {
            Pc one = p;
            one.card = card.name;
            one.maker = card.maker;
            one.card_gb = card.memory / 1073741824.0;
            all.push_back(one);
        }
    for (Pc& one : all) {
        one.rtx = one.card.find("RTX") != std::string::npos;
        one.power = power_of(one);
    }
    if (all.empty()) all.push_back(p);
    return all;
}

const Pc& pc() {
    static const Pc p = [] {
        const auto rank = [](const Pc& one) { return std::tuple(one.card == settings().graphics_card, !built_in(one), one.card_gb, one.power); };
        const std::vector<Pc> all = look();
        return *std::max_element(all.begin(), all.end(), [&](const Pc& a, const Pc& b) { return rank(a) < rank(b); });
    }();
    return p;
}

bool dlss_here() {
    std::error_code ec;
    return std::filesystem::exists(os::beside("nvngx_dlss.dll"), ec);
}

double spare_power(const Pc& p) { return p.power / (0.35 + 0.65 * p.width * p.height / (1920.0 * 1080.0)); }

int level_for(const Pc& p) {
    if (platform_handheld()) return Handheld;
    const double spare = spare_power(p), gb = p.card_gb;
    if (spare >= 2.2 && gb > 11 && p.threads >= 16) return Extreme;
    if (spare >= 1.05 && gb > 7.5 && p.threads >= 12) return Ultra;
    if (spare >= 0.6 && gb > 5.5 && p.threads >= 8) return High;
    return spare >= 0.22 && p.threads >= 4 ? Medium : Low;
}

int frames_for(const Pc& p, int level) {
    if (level == Handheld) return 60;
    const int most = level >= High && level <= Extreme && p.threads >= 12 ? 165 : level >= Medium && p.threads >= 8 ? 90 : 60;
    for (int part : {1, 2, 3, 4}) {
        const double hz = (double)p.hz / part;
        if (hz > most + 1 || hz < 59) continue;
        if (part == 1) return p.hz <= 61 ? 60 : -1;
        for (int offered : {60, 72, 80, 90, 120, 144, 165})
            if (std::abs(offered - hz) < 1.5) return offered;
    }
    return 60;
}
}

void hardware_recommend(Settings& s) {
    const Pc& p = pc();
    const int level = level_for(p);
    menu_preset(s, level);
    s.fps_limit = frames_for(p, level);
    if (p.maker == kNvidia) s.reflex = 1;
    if (p.rtx && dlss_here() && level != Handheld && level != Low) {
        const double spare = spare_power(p);
        s.upscaler = 3;
        s.upscale_quality = spare >= 0.75 ? 4 : spare >= 0.4 ? 1 : 2;
        s.anti_aliasing = 3;
        s.render_scale = 100;
    }
}

std::string hardware_summary() {
    const Pc& p = pc();
    Settings s = settings();
    hardware_recommend(s);
    const int fps = s.fps_limit < 0 ? p.hz : s.fps_limit;
    std::string t = std::string(kNames[level_for(p)]);
    if (s.upscaler == 3) t += s.upscale_quality == 4 ? " with DLAA" : " with DLSS";
    return t + " at up to " + std::to_string(fps) + " FPS, for " + (p.card.empty() ? "this PC" : p.card) + " and a " + std::to_string(p.width) + "x" + std::to_string(p.height) + " screen.";
}
