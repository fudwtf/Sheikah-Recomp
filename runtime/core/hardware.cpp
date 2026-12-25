#include "menu/ui.h"
#include "os/os.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <thread>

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

double nvidia_power(int n) {
    if (n < 1000 || n > 9999) return 0;
    const int year = n / 100, kind = n % 100 / 10;
    const double by_year = year >= 50 ? 1.15 : year >= 40 ? 1.0 : year >= 30 ? 0.8 : year >= 20 ? 0.65 : year >= 16 ? 0.5 : 0.4;
    static const double by_kind[] = {0.1, 0.1, 0.2, 0.3, 0.4, 0.65, 1.0, 1.6, 2.4, 3.3};
    return by_year * by_kind[kind];
}

double amd_power(int n) {
    if (n >= 9000 && n < 10000) return n % 100 >= 70 ? 2.1 : 1.2;
    if (n >= 5000 && n < 8000) {
        static const double by_kind[] = {0.2, 0.2, 0.3, 0.35, 0.4, 0.6, 1.0, 1.4, 1.8, 2.5};
        return by_kind[n / 100 % 10] * (n >= 7000 ? 1.0 : n >= 6000 ? 0.85 : 0.7);
    }
    return n >= 400 && n < 600 ? 0.4 : 0;
}

double power_of(const Pc& p, bool own_memory) {
    const std::string& n = p.card;
    const bool laptop = n.find("Laptop") != std::string::npos || n.find("Mobile") != std::string::npos;
    double power = 0;
    if (own_memory && p.maker == kNvidia) power = nvidia_power(n.find("RTX") != std::string::npos ? number_after(n, "RTX") : number_after(n, "GTX"));
    else if (own_memory && p.maker == kAmd) power = amd_power(number_after(n, "RX"));
    else if (own_memory && p.maker == kIntel) {
        const int arc = number_after(n, "Arc");
        power = arc % 1000 >= 700 ? 0.85 : arc % 1000 >= 500 ? 1.0 : arc ? 0.35 : 0;
    }
    if (power > 0) return laptop ? power * 0.8 : power;
    if (own_memory) return std::clamp(p.card_gb / 10, 0.1, 1.2);
    for (const char* quick : {"8060S", "8050S"})
        if (n.find(quick) != std::string::npos) return 0.8;
    for (const char* recent : {"890M", "880M", "780M", "760M", "680M", "660M", "Arc"})
        if (n.find(recent) != std::string::npos) return 0.3;
    return 0.12;
}

Pc look() {
    Pc p;
    p.threads = (int)std::thread::hardware_concurrency();
    p.ram_gb = (int)std::lround(os::memory_total() / 1073741824.0);
    os::screen(p.width, p.height, p.hz);
    for (const os::Card& card : os::cards()) {
        Pc one = p;
        one.card = card.name;
        one.maker = card.maker;
        one.card_gb = card.memory / 1073741824.0;
        one.rtx = one.card.find("RTX") != std::string::npos;
        one.power = power_of(one, one.card_gb > 2.2 || one.maker == kNvidia);
        const std::string& wanted = settings().graphics_card;
        if (one.card == wanted || (one.power > p.power && (wanted.empty() || p.card != wanted))) p = one;
    }
    return p;
}

const Pc& pc() {
    static const Pc p = [] {
        Pc found = look();
        if (const char* e = getenv("SHEIKAH_PC")) {
            char name[128] = {};
            if (sscanf(e, "%127[^,],%x,%lf,%d,%d,%dx%d,%d", name, &found.maker, &found.card_gb, &found.threads, &found.ram_gb, &found.width, &found.height, &found.hz) >= 3) {
                found.card = name;
                found.rtx = found.card.find("RTX") != std::string::npos;
                found.power = power_of(found, found.card_gb > 2.2 || found.maker == kNvidia);
            }
        }
        return found;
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
