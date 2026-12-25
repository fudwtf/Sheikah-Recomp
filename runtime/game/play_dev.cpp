#include "play.h"
#include "play_guest.h"
#include "play_dev.h"
#include "core/runtime.h"
#include "menu/ui.h"
#include "menu/bench.h"
#include "world_data.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

using namespace guest;

namespace {
constexpr float kDegrees = 57.29578f;
const char* const kButtons[] = {"a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "up", "down", "left", "right", "lstick", "rstick"};

std::mutex g_mtx;
#ifdef SHEIKAH_LATTE
}
void latte_grab(const std::string& path);
namespace {
#endif

struct Look {
    enum { Idle, Running, Done, Stopped, TimedOut } state = Idle;
    bool use[2] = {}, had = false;
    float to[2] = {}, last[2] = {};
    double since = 0, good = 0;
} g_look;

struct Fly {
    bool on = false, level = false, fresh = false, up = false, down = false, boost = false;
    float speed = 14, x = 0, y = 0, at[3] = {};
} g_fly;

int g_frames[16];
struct Stick { float x = 0, y = 0; int frames = 0; } g_sticks[2];

std::string num(double v) {
    char b[40];
    snprintf(b, sizeof b, "%.4g", v);
    return b;
}

int button_of(std::string name) {
    for (char& c : name) c = (char)tolower((unsigned char)c);
    for (int i = 0; i < (int)std::size(kButtons); i++)
        if (name == kButtons[i]) return i;
    return -1;
}

float turn(float from, float to) { return std::remainder(to - from, 360.0f); }
}

void dev_look(bool use_yaw, float yaw, bool use_pitch, float pitch) {
    std::lock_guard lk(g_mtx);
    g_look = {};
    g_look.use[0] = use_yaw;
    g_look.to[0] = yaw;
    g_look.use[1] = use_pitch;
    g_look.to[1] = std::clamp(pitch, -89.0f, 89.0f);
    g_look.state = Look::Running;
    g_look.since = play_clock();
}

void dev_look_stop() {
    std::lock_guard lk(g_mtx);
    if (g_look.state == Look::Running) g_look.state = Look::Stopped;
}

DevFields dev_look_state() {
    static const char* const names[] = {"idle", "turning", "done", "stopped", "timed out"};
    const FreeCamera c = play_camera();
    std::lock_guard lk(g_mtx);
    DevFields f = {{"state", names[g_look.state]}, {"yaw", num(c.yaw)}, {"pitch", num(c.pitch)}};
    if (g_look.use[0]) f.emplace_back("yaw_error", num(turn(c.yaw, g_look.to[0])));
    if (g_look.use[1]) f.emplace_back("pitch_error", num(g_look.to[1] - c.pitch));
    return f;
}

void dev_look_tick(PadState& pad, bool world, float dt) {
    std::lock_guard lk(g_mtx);
    Look& l = g_look;
    if (l.state != Look::Running) return;
    if (!world || g_game_menu || dt <= 0) { l.since += dt; l.had = false; return; }
    if (play_clock() - l.since > 10) { l.state = Look::TimedOut; return; }
    const FreeCamera c = play_camera();
    const float at[2] = {c.yaw, c.pitch}, gain[2] = {0.05f, 0.12f}, least[2] = {0.2f, 0.3f};
    float out[2] = {};
    bool inside = true;
    for (int i = 0; i < 2; i++) {
        const float gap = !l.use[i] ? 0 : i ? l.to[1] - at[1] : turn(at[0], l.to[0]);
        const float rate = l.had ? (i ? at[1] - l.last[1] : turn(l.last[0], at[0])) / dt : 0;
        l.last[i] = at[i];
        if (std::fabs(gap) <= 1) continue;
        inside = false;
        float v = gain[i] * gap - rate * 0.008f;
        if (std::fabs(v) < least[i]) v = std::copysign(least[i], gap);
        out[i] = std::clamp(v, -1.0f, 1.0f);
    }
    l.had = true;
    l.good = inside ? l.good + dt : 0;
    if (l.good > 0.25) l.state = Look::Done;
    pad.rx = -out[0];
    pad.ry = out[1];
}

bool dev_fly() {
    std::lock_guard lk(g_mtx);
    return g_fly.on;
}

void dev_fly_set(bool on) {
    std::lock_guard lk(g_mtx);
    if (on == g_fly.on) return;
    const bool level = g_fly.level;
    g_fly = {};
    g_fly.level = level;
    g_fly.on = g_fly.fresh = on;
    logf("play: free flight %s", on ? "on" : "off");
}

void dev_fly_level(bool level) {
    std::lock_guard lk(g_mtx);
    g_fly.level = level;
}

void dev_fly_speed(float speed) {
    std::lock_guard lk(g_mtx);
    g_fly.speed = std::clamp(speed, 1.0f, 2000.0f);
}

void dev_fly_wheel(float notches) {
    std::lock_guard lk(g_mtx);
    if (g_fly.on) g_fly.speed = std::clamp(g_fly.speed * std::pow(1.2f, notches), 1.0f, 2000.0f);
}

DevFields dev_fly_state() {
    std::lock_guard lk(g_mtx);
    return {{"fly", g_fly.on ? "true" : "false"}, {"mode", g_fly.level ? "level" : "look"}, {"speed", num(g_fly.speed)}};
}

bool dev_fly_tick(PPCContext& ctx, uint32_t link, float dt) {
    std::lock_guard lk(g_mtx);
    Fly& f = g_fly;
    if (!f.on) return false;
    const PlayStatus s = play_status();
    const float gap = std::hypot(s.x - f.at[0], s.z - f.at[2]);
    if (s.traveling) { f.fresh = true; return true; }
    if (f.fresh || gap > 25 + f.speed * 6 * 0.1f || std::fabs(s.y - f.at[1]) > 200) {
        f.at[0] = s.x;
        f.at[1] = s.y;
        f.at[2] = s.z;
        f.fresh = false;
    }
    const FreeCamera c = play_camera();
    const float yaw = c.yaw / kDegrees, pitch = f.level ? 0 : c.pitch / kDegrees;
    const float ahead[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const float side[3] = {-std::cos(yaw), 0, std::sin(yaw)};
    const float m = std::max(1.0f, std::hypot(f.x, f.y)), step = f.speed * (f.boost ? 6 : 1) * dt;
    for (int i = 0; i < 3; i++) f.at[i] += step * (f.y / m * ahead[i] + f.x / m * side[i]);
    f.at[1] += step * ((float)f.up - (float)f.down);
    dev_actor_move(ctx, link, f.at[0], f.at[1], f.at[2]);
    return true;
}

bool dev_press(const std::string& button, int frames) {
    const int b = button_of(button);
    std::lock_guard lk(g_mtx);
    if (b >= 0) g_frames[b] = frames;
    return b >= 0;
}

void dev_release(const std::string& button) {
    const int b = button_of(button);
    std::lock_guard lk(g_mtx);
    if (b >= 0) g_frames[b] = 0;
    else {
        for (int& f : g_frames) f = 0;
        for (Stick& s : g_sticks) s = {};
    }
}

void dev_stick(bool right, float x, float y, int frames) {
    std::lock_guard lk(g_mtx);
    g_sticks[right] = {std::clamp(x, -1.0f, 1.0f), std::clamp(y, -1.0f, 1.0f), frames};
}

DevFields dev_input_state() {
    std::lock_guard lk(g_mtx);
    DevFields f;
    for (int i = 0; i < 16; i++) f.emplace_back(kButtons[i], g_frames[i] ? "true" : "false");
    for (int i = 0; i < 2; i++) {
        const bool on = g_sticks[i].frames != 0;
        f.emplace_back(i ? "r.x" : "l.x", num(on ? g_sticks[i].x : 0));
        f.emplace_back(i ? "r.y" : "l.y", num(on ? g_sticks[i].y : 0));
    }
    return f;
}

void dev_input_tick(PadState& pad, bool world) {
    std::lock_guard lk(g_mtx);
    for (int i = 0; i < 16; i++) {
        if (!g_frames[i]) continue;
        pad.hold |= pad_button_bit(i);
        if (g_frames[i] > 0) g_frames[i]--;
        for (int id = 0; id < kActions; id++)
            if (action_button(id) == i) pad.acts |= 1ull << id;
    }
    for (int i = 0; i < 2; i++) {
        Stick& s = g_sticks[i];
        if (!s.frames) continue;
        (i ? pad.rx : pad.lx) = s.x;
        (i ? pad.ry : pad.ly) = s.y;
        if (s.frames > 0) s.frames--;
    }
    Fly& f = g_fly;
    if (!f.on || !world || g_game_menu) return;
    const uint32_t taken = pad_button_bit(PB_X) | pad_button_bit(PB_B) | pad_button_bit(PB_L3);
    f.up = pad.hold & pad_button_bit(PB_X);
    f.down = pad.hold & pad_button_bit(PB_B);
    f.boost = pad.hold & pad_button_bit(PB_L3);
    f.x = play_mirrored() ? -pad.lx : pad.lx;
    f.y = pad.ly;
    pad.hold &= ~taken;
    for (int id = 0; id < kActions; id++)
        if (pad_button_bit(action_button(id)) & taken) pad.acts &= ~(1ull << id);
    pad.lx = pad.ly = 0;
}

void dev_tour_tick(PadState& pad, bool world) {
    static const char* spec = getenv("SHEIKAH_TOUR");
    if (!spec) return;
    static std::vector<PlaySpot> stops;
    static size_t next = 0;
    static double since = 0, stay = 9;
    static bool quick = false;
    auto indoors = [&] { return next < stops.size() && stops[next].name.find("Dungeon/") != std::string::npos; };
    static enum { Load, Go, Travel, Look, Finished } step = Load;
    const double now = play_clock();
    const WorldData* w = world_data();
    const PlayStatus s = play_status();
    if (!world || !w || step == Finished) return;
    if (step == Load) {
        int part = 0, parts = 1, every = 3, first = 0;
        quick = !strncmp(spec, "quick,", 6);
        const bool rooms = quick || !strncmp(spec, "inside,", 7);
        sscanf(rooms ? strchr(spec, ',') + 1 : spec, "%d,%d,%d,%d", &part, &parts, &every, &first);
        std::vector<PlaySpot> all;
        if (rooms) {
            char name[24];
            for (int i = 0; i <= 136; i++) {
                snprintf(name, sizeof name, "CDungeon/Dungeon%03d", i);
                all.push_back({name});
                if (const auto& p = w->places[i * 7 % w->places.size()]; quick && i % 3 == 0) all.push_back({p.name, p.x, p.y, p.z, p.from_air});
            }
            for (const char* n : {"RemainsWater", "RemainsFire", "RemainsWind", "RemainsElectric", "FinalTrial"}) all.push_back({std::string("MainFieldDungeon/") + n});
        } else for (auto& p : w->places) all.push_back({p.name, p.x, p.y, p.z, p.from_air});
        for (size_t i = 0; !rooms && i < w->koroks.size(); i += every) all.push_back({"Korok " + std::to_string(i + 1), w->koroks[i].x, w->koroks[i].y, w->koroks[i].z});
        for (size_t i = 0; i < all.size(); i++) if ((int)(i % parts) == part) stops.push_back(all[i]);
        next = first;
        step = Go;
        late_take();
    }
    if (step == Go) {
        if (next >= stops.size()) { step = Finished; logf("tour: finished"); return; }
        const float hours[] = {10, 18.6f, 1, 5, 14};
        play_hour(hours[next % 5]);
        play_heal();
        if (indoors()) play_inside(stops[next].name, "Entrance_1");
        else play_travel(stops[next]);
        since = now;
        step = Travel;
    } else if (step == Travel) {
        if (now - since < 2 || s.traveling || s.entering) { if (now - since > 60) { logf("tour: %s was not reached", stops[next].name.c_str()); next++; step = Go; } return; }
        since = now;
        step = Look;
    } else {
        const double at = now - since;
        if (quick) {
#ifdef SHEIKAH_LATTE
            static size_t seen = SIZE_MAX;
            if (at > 0.8 && seen != next) {
                seen = next;
                latte_grab(std::to_string(next) + "_" + stops[next].name.substr(stops[next].name.find('/') + 1) + ".png");
            }
#endif
            if (at < 1.2) return;
        } else if (indoors()) {
            if (at > 0.5 && at < 1.2) {
                pad.hold |= pad_button_bit(PB_UP);
                if (at > 0.8) (next % 2 ? pad.rx : pad.lx) = next % 3 ? 1 : -1;
            }
            if (at > 1.6 && at < 1.75) pad.hold |= pad_button_bit(PB_L);
            if (at > 2 && at < 4) pad.rx = 0.8f;
            if (at > 3 && at < 3.15) pad.hold |= pad_button_bit(PB_A);
#ifdef SHEIKAH_LATTE
            static size_t seen = SIZE_MAX;
            if (at > 7.5 && seen != next) {
                seen = next;
                latte_grab(stops[next].name.substr(stops[next].name.find('/') + 1) + ".png");
            }
#endif
            if (at > 4.2 && at < 4.35) pad.hold |= pad_button_bit(PB_B);
        } else if (at < 6.5) { pad.rx = 1; pad.ry = at < 1.5 ? 0.25f : at > 3 && at < 4.5 ? -0.35f : 0; }
        if (indoors() ? at > 4.6 && at < 7 : at > 1.5 && at < 4) pad.ly = 1;
        const int beat = (int)(at * 4);
        if (at > 4 && at < 5.5 && beat % 2) pad.hold |= pad_button_bit(PB_Y);
        if (at > 5.7 && at < 6 ) pad.hold |= pad_button_bit(PB_X);
        if (at > 6.5 && at < 8) pad.hold |= pad_button_bit(PB_ZR);
        if (!quick && at < stay) return;
        const LateStats l = late_take();
        logf("tour: %zu/%zu %s: missed %llu (%llu waited, %llu without shaders), hidden draws %llu, built %llu in %.1f ms, ready after %.1f ms, longest %.0f ms", next + 1, stops.size(), stops[next].name.c_str(),
             (unsigned long long)l.missed, (unsigned long long)l.waited, (unsigned long long)l.no_shader, (unsigned long long)l.hidden, (unsigned long long)l.built,
             l.built ? l.build_ms / l.built : 0, l.built ? l.wait_ms / l.built : 0, l.longest_ms);
        next++;
        step = Go;
    }
}

bool dev_chest(PPCContext& ctx, uint32_t link, const std::string& actor) {
    constexpr uint32_t kCreator = 0x1047C2B8, kHeapHolder = 0x10463F6C, kCreate = 0x037B5E8C, kPackInit = 0x031F9818, kPackAdd = 0x031F9870;
    constexpr uint32_t kPackEnd = 0x10072D20, kPlace = 0x10072ED4, kTurn = 0x10072EE0, kDrop = 0x10072FB4, kIron = 0x10072EE4;
    const uint32_t creator = rd32(kCreator), holder = rd32(kHeapHolder);
    if (!creator || !holder || !link || actor.size() > 60) return false;
    static const uint32_t mem = sys_alloc(0x200);
    static int made = 0;
    static double last = -100;
    if (play_clock() - last > 10) made = 0;
    last = play_clock();
    const FreeCamera c = play_camera();
    const PlayStatus s = play_status();
    const float ex = c.x - s.x, ez = c.z - s.z, d = std::hypot(ex, ez);
    const float fx = d > 0.5f ? ex / d : std::sin(c.yaw / kDegrees), fz = d > 0.5f ? ez / d : std::cos(c.yaw / kDegrees);
    const int k = made++;
    const float near_by = d > 0.5f ? std::clamp(d * 0.6f, 1.6f, 2.6f) : 3, reach = near_by + 2.2f * (k / 3), side = k % 3 == 1 ? 1.8f : k % 3 == 2 ? -1.8f : 0;
    const float place[3] = {s.x + fx * reach + fz * side, s.y + 0.5f, s.z + fz * reach - fx * side}, angle[3] = {0, std::atan2(-fx, -fz), 0};
    const uint32_t pack = mem, where = mem + 0xD0, spin = mem + 0xE0, ref = mem + 0xF0, text = mem + 0x100;
    memset(g_mem + mem, 0, 0x200);
    wr32(pack + 0xC8, kPackEnd);
    guest_call(ctx, kPackInit, {pack + 4});
    for (int i = 0; i < 3; i++) {
        wrf32(where + i * 4, place[i]);
        wrf32(spin + i * 4, angle[i]);
    }
    strcpy((char*)g_mem + text, actor.c_str());
    auto add = [&](uint32_t name, uint32_t data, uint32_t size, uint32_t kind) {
        wr32(ref, name);
        wr32(ref + 4, kTextTable);
        guest_call(ctx, kPackAdd, {pack + 4, data, ref, size, kind});
    };
    add(kPlace, where, 12, 4);
    add(kTurn, spin, 12, 4);
    add(kDrop, text, (uint32_t)actor.size() + 1, 5);
    const bool ok = guest_call(ctx, kCreate, {creator, kIron, rd32(holder + 0x10), 0, pack, 0, 1}) & 0xFF;
    logf("play: chest with %s at %.1f %.1f %.1f %s", actor.c_str(), place[0], place[1], place[2], ok ? "made" : "refused");
    return ok;
}
