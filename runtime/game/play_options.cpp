#include "play.h"
#include "play_guest.h"
#include "core/runtime.h"
#include "menu/ui.h"
#include "world_data.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>

namespace {
struct Def { const char* flag; bool number; int def, lo, hi; };
constexpr Def kDefs[kGameOptions] = {
    {"CameraUpDownReverse", false, 0, 0, 1}, {"CameraRLReverse", false, 0, 0, 1}, {"StickSensitivity", true, 2, 0, 4},
    {"JumpButtonChange", false, 0, 0, 1}, {"GyroOnOff", false, 1, 0, 1}, {"MiniMapDirection", false, 0, 0, 1},
    {"MainScreenOnOff", false, 0, 0, 1}, {"TextWindowChange", true, 1, 1, 2}, {"AmiiboItemOnOff", false, 0, 0, 1},
    {"TextRubyOnOff", false, 1, 0, 1},
};
std::atomic<int> g_want[kGameOptions], g_live[kGameOptions];
std::atomic<bool> g_live_ok{false};
std::mutex g_file_mtx;
int g_file[kGameOptions];
std::chrono::steady_clock::time_point g_file_read{};

uint32_t crc(int id) {
    static const auto all = [] {
        std::array<uint32_t, kGameOptions> h{};
        for (int i = 0; i < kGameOptions; i++) h[i] = crc32_of(kDefs[i].flag);
        return h;
    }();
    return all[id];
}
fs::path option_file() { return saves_folder() / "80000001" / "option.sav"; }

template <class F> void each_record(std::iostream& f, F&& fn) {
    uint8_t r[8];
    f.seekg(12);
    for (long at = 12; f.read((char*)r, 8); at += 8) {
        const uint32_t k = r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3], v = r[4] << 24 | r[5] << 16 | r[6] << 8 | r[7];
        if (fn(k, v, at)) return;
    }
}

int from_file(int id) {
    std::lock_guard lk(g_file_mtx);
    if (const auto now = std::chrono::steady_clock::now(); now - g_file_read > std::chrono::seconds(1)) {
        g_file_read = now;
        for (int i = 0; i < kGameOptions; i++) g_file[i] = kDefs[i].def;
        std::fstream f(option_file(), std::ios::in | std::ios::binary);
        if (f) each_record(f, [](uint32_t k, uint32_t v, long) {
            for (int i = 0; i < kGameOptions; i++)
                if (k == crc(i)) g_file[i] = std::clamp((int)v, kDefs[i].lo, kDefs[i].hi);
            return false;
        });
    }
    return g_file[id];
}

void to_file(int id, int value) {
    std::lock_guard lk(g_file_mtx);
    g_file[id] = value;
    std::fstream f(option_file(), std::ios::in | std::ios::out | std::ios::binary);
    if (!f) return;
    each_record(f, [&](uint32_t k, uint32_t, long at) {
        if (k != crc(id)) return false;
        const uint8_t b[4] = {0, 0, 0, (uint8_t)value};
        f.seekp(at + 4);
        f.write((const char*)b, 4);
        return true;
    });
}
}

int game_option_default(int id) { return kDefs[id].def; }

int game_option(int id) {
    if (const int w = g_want[id]) return w - 1;
    return g_live_ok ? std::clamp(g_live[id].load(), kDefs[id].lo, kDefs[id].hi) : from_file(id);
}

void game_option_set(int id, int value) {
    value = std::clamp(value, kDefs[id].lo, kDefs[id].hi);
    g_want[id] = value + 1;
    to_file(id, value);
}

void options_tick(PPCContext& ctx, bool world) {
    if (!world) {
        g_live_ok = false;
        return;
    }
    static int at = 0;
    for (int id = 0; id < kGameOptions; id++) {
        int w = g_want[id];
        if (!w && id != at && g_live_ok) continue;
        const Def& d = kDefs[id];
        if (w) {
            if (d.number) guest::flag_set_s32(ctx, crc(id), w - 1);
            else guest::flag_set_bool(ctx, crc(id), w - 1);
        }
        const int now = d.number ? guest::flag_s32(ctx, crc(id)) : guest::flag_bool(ctx, crc(id));
        g_live[id] = now;
        if (w && now == w - 1) {
            g_want[id].compare_exchange_strong(w, 0);
            logf("play: option %s = %d", d.flag, now);
        }
    }
    if (++at >= kGameOptions) {
        at = 0;
    }
    g_live_ok = true;
}
