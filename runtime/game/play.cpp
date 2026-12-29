#include "play.h"
#include "achievements.h"
#include "input/actions.h"
#include "input/keymouse.h"
#include "play_dev.h"
#include "play_guest.h"
#include "core/runtime.h"
#include "core/bridge.h"
#include "menu/ui.h"
#include "world_data.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include <SDL3/SDL_scancode.h>

using namespace guest;

bool play_log() {
    static const bool on = getenv("SHEIKAH_PLAY_LOG") != nullptr;
    return on;
}

namespace guest {
namespace {
constexpr uint32_t kFindBool = 0x0322DE10, kFindS32 = 0x0322DE18;
constexpr uint32_t kReadBool = 0x0320F994, kReadS32 = 0x0320F9B4;
constexpr uint32_t kGetBool = 0x02E141CC, kGetS32 = 0x02E146A4, kSetS32 = 0x02E14848, kSetBool = 0x02E142DC;

uint32_t handle(PPCContext& ctx, uint32_t find, uint32_t crc) {
    const uint32_t mgr = rd32(kFlagManager);
    if (!mgr) return ~0u;
    const uint32_t tables = rd32(mgr + 0x70C);
    if (!tables) return ~0u;
    const uint32_t i = guest_call(ctx, find, {rd32(tables), crc});
    return (int32_t)i < 0 ? ~0u : rd32(mgr + 0x740) << 24 | (i & 0xFFFFFF);
}
}

bool flag_bool(PPCContext& ctx, uint32_t crc) {
    const uint32_t h = handle(ctx, kFindBool, crc);
    return h != ~0u && (guest_call(ctx, kGetBool, {h, 0}) & 0xFF);
}
int flag_s32(PPCContext& ctx, uint32_t crc) {
    const uint32_t h = handle(ctx, kFindS32, crc);
    return h == ~0u ? 0 : (int)guest_call(ctx, kGetS32, {h, 0});
}
int flag_stored(PPCContext& ctx, uint32_t crc, bool number) {
    static const uint32_t out = sys_alloc(8);
    const uint32_t h = handle(ctx, number ? kFindS32 : kFindBool, crc);
    if (h == ~0u) return 0;
    wr32(out, 0);
    guest_call(ctx, number ? kReadS32 : kReadBool, {rd32(rd32(rd32(kFlagManager) + 0x700)), out, h & 0xFFFFFF, 0});
    return number ? (int)rd32(out) : g_mem[out];
}
void flag_set_s32(PPCContext& ctx, uint32_t crc, int value) {
    const uint32_t h = handle(ctx, kFindS32, crc);
    if (h != ~0u) guest_call(ctx, kSetS32, {(uint32_t)value, h, 0});
}
void flag_set_bool(PPCContext& ctx, uint32_t crc, bool value) {
    const uint32_t h = handle(ctx, kFindBool, crc);
    if (h != ~0u) guest_call(ctx, kSetBool, {value, h, 0});
}
}

namespace {
using Clock = std::chrono::steady_clock;

std::mutex g_mtx;
PlayStatus g_status;
std::vector<uint8_t> g_visited, g_koroks_found;

struct Request { enum { None, Travel, Photo, Item, Rupees, Heal, Hearts, Hour, BloodMoon, Life, Chest, Inside } what = None; PlaySpot to; int count = 0; };
std::vector<Request> g_requests;

float g_fps = 60;
double g_time = 0;
bool g_shield = false;
uint32_t g_buttons = 0;
std::atomic<bool> g_mirrored{false};

struct Vec { float x = 0, y = 0, z = 0; };
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(Vec a) { return std::sqrt(dot(a, a)); }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec unit(Vec a) { const float n = length(a); return n > 1e-6f ? a * (1 / n) : Vec{0, 0, 1}; }
Vec load_vec(uint32_t a, uint32_t step = 4) { return {rdf32(a), rdf32(a + step), rdf32(a + 2 * step)}; }
void store_vec(uint32_t a, Vec v) { wrf32(a, v.x); wrf32(a + 4, v.y); wrf32(a + 8, v.z); }

Vec actor_position(uint32_t a) { return load_vec(a + kActorMatrix + 12, 16); }

void actor_move(PPCContext& ctx, uint32_t a, Vec to) {
    static const uint32_t m = sys_alloc(0x40);
    for (int i = 0; i < 12; i++) wr32(m + i * 4, rd32(a + kActorMatrix + i * 4));
    wrf32(m + 12, to.x);
    wrf32(m + 28, to.y);
    wrf32(m + 44, to.z);
    guest_call(ctx, rd32(rd32(a + kActorVtable) + kVtSetMatrix), {a, m, 0, 1});
}

uint32_t life_address(PPCContext& ctx, uint32_t a) { return guest_call(ctx, rd32(rd32(a + kActorVtable) + kVtLife), {a}); }
int max_life(PPCContext& ctx, uint32_t a) { return (int)guest_call(ctx, rd32(rd32(a + kActorVtable) + kVtMaxLife), {a}); }

struct Keyframe { Vec eye; float yaw = 0, pitch = 0; };
struct {
    bool on = false, playing = false, loop = false;
    Vec pos;
    float yaw = 0, pitch = 0, at = 0, step = 3, hour = -1;
    uint32_t prev = 0;
    std::vector<Keyframe> path;
} g_photo;
const PhotoFilter kFilters[] = {
    {"none", 0, 0, 0, 0}, {"monochrome", -100, 20, 0, 0}, {"old photo", -60, -5, 70, 2}, {"punchy", 35, 20, 5, 0}, {"late sun", 8, 12, 50, -1}, {"frost", -20, 8, -50, 1},
};
std::atomic<int> g_filter{0};
BenchView g_bench;

Vec g_cam_pos, g_cam_at;
void write_camera(uint32_t c, Vec pos, float yaw, float pitch) {
    const Vec dir{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const Vec back = dir * -1;
    const Vec right = unit(cross({0, 1, 0}, back)), up = cross(back, right);
    const Vec rows[3] = {right, up, back};
    for (int i = 0; i < 3; i++) {
        store_vec(c + i * 16, rows[i]);
        wrf32(c + i * 16 + 12, -dot(rows[i], pos));
    }
    store_vec(c + 0x34, pos);
    store_vec(c + 0x40, pos + dir * 5);
    store_vec(c + 0x4C, up);
}


void on_camera(PPCContext& ctx) {
    const uint32_t c = ctx.r[31];
    if (g_photo.on) return write_camera(c, g_photo.pos, g_photo.yaw, g_photo.pitch);
    BenchView b;
    {
        std::lock_guard lk(g_mtx);
        b = g_bench;
    }
    if (b.on) {
        const float yaw = b.yaw / 57.29578f, pitch = b.pitch / 57.29578f;
        const Vec dir{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
        return write_camera(c, Vec{b.x, b.y + 1.8f, b.z} - dir * 4, yaw, pitch);
    }
    g_cam_pos = load_vec(c + 0x34);
    g_cam_at = load_vec(c + 0x40);
}

void log_callers(PPCContext& ctx, const char* what) {
    std::string t;
    char b[16];
    uint32_t sp = ctx.r[1];
    for (int i = 0; i < 9 && sp > 0x10000000; i++) {
        sp = rd32(sp);
        if (sp < 0x10000000) break;
        snprintf(b, sizeof b, " %08X", rd32(sp + 4));
        t += b;
    }
    logf("play: %s from%s", what, t.c_str());
}

void on_link_hurt(PPCContext& ctx) {
    const int before = (int)rd32(ctx.r[28]), after = (int)ctx.r[31];
    if (after >= before) return;
    if (play_log()) log_callers(ctx, "hurt");
    const bool safe = g_shield || settings().infinite_hearts;
    if (play_log()) logf("play: Link loses %d of %d%s", before - after, before, safe ? ", prevented" : "");
    if (!safe) return;
    ctx.r[31] = (uint32_t)before;
    wr32(ctx.r[1] + 8, (uint32_t)before);
}

bool is_player(uint32_t actor) { return actor && actor == player(); }

const char* actor_name(uint32_t actor) {
    const uint32_t p = rd32(actor + 4);
    return p > 0x10000000 && p < g_mem2_end ? (const char*)g_mem + p : "";
}

void on_hurt(PPCContext& ctx) {
    const uint32_t actor = rd32(ctx.r[29] + 8);
    const int hit = (int)rd32(ctx.r[1] + 8);
    if (hit <= 0 || !actor || is_player(actor)) return;
    const char* name = actor_name(actor);
    const bool enemy = !strncmp(name, "Enemy_", 6);
    if (!enemy && strncmp(name, "Animal_", 7)) return;
    Saved keep(ctx);
    const int life = (int)rd32(ctx.r[30]), most = max_life(ctx, actor);
    if (play_log()) logf("play: %.40s loses %d of %d (most %d)", name, hit, life, most);
    if (!enemy) return;
    std::lock_guard lk(g_mtx);
    g_status.target_hit = hit;
    g_status.target_life = std::max(0, life - hit);
    g_status.target_max = most;
    g_status.target_age = -g_time;
}

void on_speed(PPCContext& ctx) {
    wrf32(ctx.r[30] + 0xD0, g_photo.on ? 10000.0f : 0.0f);
}

void on_project(PPCContext& ctx) {
    const uint32_t lr = rd32(rd32(ctx.r[1]) + 4);
    if ((lr > 0x02ED0000 && lr < 0x03040000) || (lr > 0x0360A000 && lr < 0x0360C000)) ctx.f[8].ps0 = -ctx.f[8].ps0;
}

const WorldItem* item_of(uint32_t pouch_item) {
    const uint32_t text = rd32(pouch_item + 0x18);
    const WorldData* w = world_data();
    if (!w || !text) return nullptr;
    const char* name = (const char*)g_mem + text;
    for (auto& i : w->items)
        if (i.actor == name) return &i;
    return nullptr;
}

struct { uint32_t menu = 0; std::vector<uint32_t> items; } g_dressing;

void dressing_tick(PPCContext& ctx) {
    if (g_dressing.items.empty()) return;
    const uint32_t ui = rd32(kUi), doll = rd32(kDoll);
    if (!ui || !doll || rd32(ui + kUiMenu) != 1 || !(rd32(ui + kUiState) & 4)) { g_dressing.items.clear(); return; }
    if (rd8(doll + kDollBusy) & 4) return;
    guest_call(ctx, kMenuModel, {g_dressing.menu, g_dressing.items.back()});
    g_dressing.items.pop_back();
}

void on_equip(PPCContext& ctx) {
    g_dressing.items.clear();
    if (g_buttons & pad_button_bit(PB_ZL)) return;
    const uint32_t pouch = rd32(kPouch), menu = ctx.r[26], picked = rd32(menu + 0x1B80), screen = ctx.r[31], how = ctx.r[27];
    if (!pouch || !picked) return;
    const uint32_t type = rd32(picked + 8);
    const WorldItem* chosen = item_of(picked);
    if (type < 4 || type > 6 || !chosen || chosen->set.empty()) return;
    const PPCContext saved = ctx;
    uint32_t best[3] = {};
    int stars[3] = {-1, -1, -1};
    g_dressing.menu = menu;
    guest_call(ctx, kPouchLock, {pouch + 0x10});
    const uint32_t head = pouch + 0x4C, step = rd32(pouch + 0x58);
    int left = 500;
    for (uint32_t node = rd32(pouch + 0x50); node && node != head && left--; node = rd32(node + 4)) {
        const uint32_t item = node - step, t = rd32(item + 8);
        if (t < 4 || t > 6 || t == type || !rd8(item + 0x15)) continue;
        const WorldItem* i = item_of(item);
        if (!i || i->set != chosen->set || i->stars <= stars[t - 4]) continue;
        best[t - 4] = item;
        stars[t - 4] = i->stars;
    }
    for (uint32_t item : best)
        if (item && !rd8(item + 0x14)) guest_call(ctx, kPutOn, {pouch, item, head});
    guest_call(ctx, kPouchUnlock, {pouch + 0x10});
    for (uint32_t item : best) {
        if (!item) continue;
        g_dressing.items.push_back(item);
        if (screen) guest_call(ctx, kMenuCell, {screen, item, how});
    }
    memcpy(ctx.r, saved.r, sizeof ctx.r);
    memcpy(ctx.f, saved.f, sizeof ctx.f);
    memcpy(ctx.crb, saved.crb, sizeof ctx.crb);
    ctx.lr = saved.lr;
    ctx.ctr = saved.ctr;
    logf("play: put on the %s set", chosen->set.c_str());
}

struct Hook { uint32_t at, original; PPCSlotHook fn; bool on = false; };
Hook g_hooks[] = {
    {0x0386CFE8, 0xC03F0068, on_camera},
    {0x02D452A4, 0x93FC0000, on_link_hurt},
    {0x02AF95E4, 0x80C10008, on_hurt},
    {0x031FA97C, 0x901E0078, on_speed},
    {0x030C10E4, 0xD11E0000, on_project},
    {0x02FF2234, 0x2C150000, on_equip},
};

void set_hook(int i, bool on) {
    Hook& h = g_hooks[i];
    if (h.on == on) return;
    h.on = on;
    if (!ppc_slot_hook(h.at, h.original, on ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
}

bool in_control() {
    const uint32_t ui = rd32(kUi);
    return ui && !(rd32(ui + kUiState) & kUiBusy);
}

struct Travel {
    enum { Idle, Asked, Glide, Hover, Drop } phase = Idle;
    PlaySpot to;
    Vec at, target;
    WorldStart warp;
    Clock::time_point since, asked;
    int tries = 0;
    bool moving = false, accepted = false;
} g_travel;
Clock::time_point g_soft_landing{};

double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

const WorldStart* nearest_start(Vec to, float& distance) {
    const WorldData* w = world_data();
    const WorldStart* best = nullptr;
    distance = 1e9f;
    if (!w) return nullptr;
    for (auto& s : w->starts) {
        const float d = length(Vec{s.x, s.y, s.z} - to);
        if (d < distance) { distance = d; best = &s; }
    }
    return best;
}

bool warp_to(PPCContext& ctx, uint32_t a, const std::string& map, const std::string& start) {
    static const uint32_t text = sys_alloc(0x100);
    if (map.size() > 60 || start.size() > 90) return false;
    strcpy((char*)g_mem + text, map.c_str());
    strcpy((char*)g_mem + text + 0x40, start.c_str());
    const uint32_t refs = text + 0xE0;
    wr32(refs, text);
    wr32(refs + 4, kTextTable);
    wr32(refs + 8, text + 0x40);
    wr32(refs + 12, kTextTable);
    const bool ok = guest_call(ctx, kFastTravel, {a, refs, refs + 8}) != 0;
    if (ok && rd32(kFader)) guest_call(ctx, kFastTravelFade, {rd32(kFader)});
    logf("play: fast travel to %s %s %s", map.c_str(), start.c_str(), ok ? "asked" : "refused");
    return ok;
}

bool game_warp(PPCContext& ctx, uint32_t a, const WorldStart& s) {
    return warp_to(ctx, a, "MainField/" + s.square, s.name);
}

struct Inside {
    std::string map, start;
    Clock::time_point since, asked, away;
    bool accepted = false;
} g_inside;

void inside_tick(PPCContext& ctx, uint32_t a) {
    if (g_inside.map.empty()) return;
    const std::string want = g_inside.map.substr(g_inside.map.find('/') + 1);
    if (g_inside.accepted && !in_control()) g_inside.away = Clock::now();
    if (g_inside.accepted && seconds_since(g_inside.asked) > 6 && !stage_is_field() && seconds_since(g_inside.away) > 1) {
        const Vec p = actor_position(a);
        logf("play: inside %s, %s, after %.1f s (%.1f %.1f %.1f)", want.c_str(), stage_name(), seconds_since(g_inside.since), p.x, p.y, p.z);
        g_inside = {};
    } else if (seconds_since(g_inside.since) > 60) {
        logf("play: could not get inside %s", want.c_str());
        g_inside = {};
    } else if (!g_inside.accepted && seconds_since(g_inside.asked) > 1) {
        g_inside.asked = Clock::now();
        g_inside.accepted = warp_to(ctx, a, g_inside.map, g_inside.start);
    }
}

void travel_start(PPCContext& ctx, uint32_t a, const PlaySpot& to) {
    if (g_travel.phase != Travel::Idle) return;
    const Vec here = actor_position(a);
    const bool field = stage_is_field();
    g_travel = {};
    g_travel.to = to;
    g_travel.at = here;
    g_travel.target = {to.x, to.y, to.z};
    g_travel.since = Clock::now();
    float gap = 0;
    const WorldStart* start = nearest_start(g_travel.target, gap);
    if (field && length(g_travel.target - here) < std::min(300.0f, gap)) g_travel.phase = Travel::Glide;
    else if (start) {
        g_travel.phase = Travel::Asked;
        g_travel.warp = *start;
    } else {
        overlay_notify("The map is not ready yet", 2500);
        return;
    }
    logf("play: travel to %s (%.1f %.1f %.1f)", to.name.c_str(), to.x, to.y, to.z);
}

void travel_tick(PPCContext& ctx, uint32_t a, float dt) {
    if (g_travel.phase == Travel::Idle) return;
    Travel& t = g_travel;
    const Vec hover = t.target + Vec{0, 1.2f, 0}, p = actor_position(a);
    if (t.phase == Travel::Asked) {
        if (length(p - Vec{t.warp.x, t.warp.y, t.warp.z}) > 15) {
            if (t.accepted && !in_control()) t.asked = Clock::now();
            else if (t.asked == Clock::time_point{} || seconds_since(t.asked) > (t.accepted ? 15 : 1)) {
                t.asked = Clock::now();
                t.accepted = game_warp(ctx, a, t.warp);
            }
            if (seconds_since(t.since) > 55) {
                t.phase = Travel::Idle;
                logf("play: fast travel to %s did not happen", t.to.name.c_str());
                overlay_notify("Link cannot travel right now", 3000);
            }
            t.moving = false;
            return;
        }
        if (!t.moving) { t.moving = true; t.since = Clock::now(); return; }
        if (seconds_since(t.since) < 1.5) return;
        if (length(p - t.target) < 8) {
            logf("play: arrived at %s", t.to.name.c_str());
            t.phase = Travel::Idle;
            return;
        }
        t.phase = Travel::Glide;
        t.at = p;
    }
    if (t.phase == Travel::Glide) {
        const Vec d = hover - t.at;
        const float flat = std::sqrt(d.x * d.x + d.z * d.z), step = std::clamp(60.0f * dt, 0.3f, 3.0f);
        if (flat <= step) {
            t.at = hover;
            t.phase = Travel::Hover;
            t.since = Clock::now();
        } else {
            const float want = std::max(std::max(hover.y, p.y), 0.0f) + std::min(60.0f, flat * 0.5f);
            t.at = t.at + Vec{d.x / flat * step, std::clamp(want - t.at.y, -step, step), d.z / flat * step};
        }
        actor_move(ctx, a, t.at);
    } else if (t.phase == Travel::Hover) {
        actor_move(ctx, a, hover);
        if (seconds_since(t.since) > (t.to.from_air ? 4.0 : 1.5 + std::min(t.tries, 4))) {
            t.phase = Travel::Drop;
            t.since = Clock::now();
        }
    } else if (t.phase == Travel::Drop) {
        if (t.to.from_air) {
            if (std::fabs(p.y - t.at.y) > 0.02f) { t.at = p; t.since = Clock::now(); }
            if (seconds_since(t.since) < 0.6) return;
            logf("play: arrived at %s from the air (%.1f %.1f %.1f)", t.to.name.c_str(), p.x, p.y, p.z);
            t.phase = Travel::Idle;
        } else if (p.y < t.target.y - 80.0f && ++t.tries <= 8) {
            t.phase = Travel::Hover;
            t.since = Clock::now();
        } else if (std::fabs(p.y - t.at.y) > 0.02f) {
            t.at = p;
            t.since = Clock::now();
        } else if (seconds_since(t.since) > 1) {
            logf("play: arrived at %s after %d tries (%.1f %.1f %.1f)", t.to.name.c_str(), t.tries + 1, p.x, p.y, p.z);
            t.phase = Travel::Idle;
        }
    }
}

void photo_start() {
    const Vec d = unit(g_cam_at - g_cam_pos);
    g_photo.on = true;
    g_photo.playing = false;
    g_photo.pos = g_cam_pos;
    g_photo.yaw = std::atan2(d.x, d.z);
    g_photo.pitch = std::asin(std::clamp(d.y, -1.0f, 1.0f));
    g_photo.prev = 0xFFFF;
    g_photo.hour = -1;
    g_filter = 0;
    logf("play: free camera on");
}

void photo_stop() {
    if (!g_photo.on) return;
    g_photo.on = false;
    g_filter = 0;
    if (g_photo.hour >= 0) extra_set_hour(g_photo.hour);
    logf("play: free camera off");
}

void photo_do(int what) {
    auto& p = g_photo;
    switch (what) {
    case SDL_SCANCODE_F8: g_filter = (g_filter + 1) % (int)std::size(kFilters); break;
    case SDL_SCANCODE_F7: platform_take_photo(); break;
    case SDL_SCANCODE_LEFTBRACKET:
    case SDL_SCANCODE_RIGHTBRACKET: {
        const float now = extra_hour();
        if (p.hour < 0) p.hour = now;
        extra_set_hour(std::fmod(std::floor(now + 0.01f) + (what == SDL_SCANCODE_LEFTBRACKET ? 23 : 1), 24.0f));
        break;
    }
    case SDL_SCANCODE_K: if (p.path.size() < 32) p.path.push_back({p.pos, p.yaw, p.pitch}); break;
    case SDL_SCANCODE_BACKSPACE: if (!p.path.empty()) p.path.pop_back(); break;
    case SDL_SCANCODE_C: p.path.clear(); break;
    case SDL_SCANCODE_P: p.playing = !p.playing && p.path.size() > 1; p.at = 0; break;
    case SDL_SCANCODE_O: p.loop = !p.loop; break;
    case SDL_SCANCODE_MINUS: p.step = std::max(0.5f, p.step - 0.5f); break;
    case SDL_SCANCODE_EQUALS: p.step = std::min(30.0f, p.step + 0.5f); break;
    }
    if (p.path.size() < 2) p.playing = false;
}

float spline(float a, float b, float c, float d, float t) {
    return 0.5f * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t * t * t);
}

float near_angle(float a, float to) { return to + std::remainder(a - to, 6.2831853f); }

float path_seconds() {
    const int n = (int)g_photo.path.size();
    return n < 2 ? 0 : (g_photo.loop ? n : n - 1) * g_photo.step;
}

void path_tick(float dt) {
    auto& p = g_photo;
    const int n = (int)p.path.size();
    const float total = path_seconds();
    p.at += dt;
    if (p.at >= total) {
        if (p.loop) p.at = std::fmod(p.at, total);
        else { p.at = total; p.playing = false; }
    }
    const int legs = p.loop ? n : n - 1, leg = std::min(legs - 1, (int)(p.at / p.step));
    const float u = p.at / p.step - leg;
    auto key = [&](int i) { return p.path[p.loop ? (i + n) % n : std::clamp(i, 0, n - 1)]; };
    const Keyframe a = key(leg - 1), b = key(leg), c = key(leg + 1), d = key(leg + 2);
    p.pos = {spline(a.eye.x, b.eye.x, c.eye.x, d.eye.x, u), spline(a.eye.y, b.eye.y, c.eye.y, d.eye.y, u), spline(a.eye.z, b.eye.z, c.eye.z, d.eye.z, u)};
    const float yc = near_angle(c.yaw, b.yaw);
    p.yaw = spline(near_angle(a.yaw, b.yaw), b.yaw, yc, near_angle(d.yaw, yc), u);
    p.pitch = std::clamp(spline(a.pitch, b.pitch, c.pitch, d.pitch, u), -1.5f, 1.5f);
}

void photo_tick(PadState& pad, float dt) {
    if (!g_photo.on) return;
    auto& p = g_photo;
    const FreeInput in = input_free();
    for (int k : in.pressed) photo_do(k);
    const uint32_t hold = pad.hold & 0xFFFF, press = hold & ~p.prev;
    p.prev = hold;
    static const std::pair<int, int> buttons[] = {{PB_UP, SDL_SCANCODE_F8}, {PB_DOWN, SDL_SCANCODE_F7}, {PB_LEFT, SDL_SCANCODE_LEFTBRACKET},
        {PB_RIGHT, SDL_SCANCODE_RIGHTBRACKET}, {PB_Y, SDL_SCANCODE_K}, {PB_X, SDL_SCANCODE_P}, {PB_B, SDL_SCANCODE_BACKSPACE}};
    for (auto [b, k] : buttons)
        if (press & pad_button_bit(b)) photo_do(k);
    if (p.playing) path_tick(dt);
    else {
        const float side = g_mirrored ? -1.0f : 1.0f;
        p.yaw -= pad.rx * 2 * dt + in.mouse_x * 0.003f * side;
        p.pitch = std::clamp(p.pitch + pad.ry * 1.5f * dt - in.mouse_y * 0.003f, -1.5f, 1.5f);
        const float v = 8 * (in.fast || hold & pad_button_bit(PB_R) ? 5.0f : 1.0f) / (in.slow || hold & pad_button_bit(PB_L) ? 5.0f : 1.0f) * dt;
        const float lift = in.up + (hold & pad_button_bit(PB_ZR) ? 1.0f : 0.0f) - (hold & pad_button_bit(PB_ZL) ? 1.0f : 0.0f);
        const Vec dir{std::sin(p.yaw) * std::cos(p.pitch), std::sin(p.pitch), std::cos(p.yaw) * std::cos(p.pitch)}, right{-std::cos(p.yaw), 0, std::sin(p.yaw)};
        p.pos = p.pos + dir * ((pad.ly + in.forward) * v) + right * ((pad.lx + in.side * side) * v) + Vec{0, lift * v, 0};
    }
    pad = PadState{};
}

void korok_tick(PPCContext& ctx) {
    const WorldData* w = world_data();
    if (!w || w->koroks.empty()) return;
    static size_t next = 0;
    static bool ready = false;
    if (g_koroks_found.size() != w->koroks.size()) {
        std::lock_guard lk(g_mtx);
        g_koroks_found.assign(w->koroks.size(), 0);
    }
    std::vector<uint8_t>& found = g_koroks_found;
    if (found.size() != w->koroks.size()) { found.assign(w->koroks.size(), 0); next = 0; ready = false; }
    for (int i = 0; i < 30; i++) {
        found[next] = flag_bool(ctx, w->koroks[next].flag);
        if (++next == found.size()) { next = 0; ready = true; }
    }
    if (!ready) return;
    std::lock_guard lk(g_mtx);
    g_status.koroks_found = (int)std::count(found.begin(), found.end(), 1);
    g_status.koroks_total = (int)found.size();
}

void places_tick(PPCContext& ctx) {
    const WorldData* w = world_data();
    if (!w || w->places.empty()) return;
    static std::vector<uint32_t> crc;
    static size_t next = 0;
    if (crc.empty())
        for (auto& p : w->places) crc.push_back(crc32_of(p.flag));
    const bool on = flag_s32(ctx, crc[next]) > 0;
    std::lock_guard lk(g_mtx);
    g_visited.resize(crc.size());
    g_visited[next] = on;
    if (++next == crc.size()) next = 0;
}

void assists_tick(PPCContext& ctx, uint32_t a, const PadState& pad, float dt) {
    const Settings& s = settings();
    static double rupees = 0;
    const uint32_t lp = life_address(ctx, a);
    const int life = lp ? (int)rd32(lp) : 0, top = max_life(ctx, a);
    if (s.infinite_rupees && (rupees -= dt) <= 0) {
        rupees = 1;
        if (flag_s32(ctx, kFlagRupees) < 999999) flag_set_s32(ctx, kFlagRupees, 999999);
    }
    std::lock_guard lk(g_mtx);
    g_status.life = life;
    g_status.max_life = top;
}

uint32_t guest_text(const std::string& s) {
    static const uint32_t at = sys_alloc(0x60);
    strcpy((char*)g_mem + at + 8, s.substr(0, 80).c_str());
    wr32(at, at + 8);
    wr32(at + 4, kTextTable);
    return at;
}

void item_change(PPCContext& ctx, const std::string& actor, int count) {
    if (!rd32(kPouch)) return;
    for (int i = 0; i < std::abs(count); i++) {
        if (count > 0) guest_call(ctx, kGiveItem, {guest_text(actor), 0});
        else guest_call(ctx, kTakeItem, {rd32(kPouch), guest_text(actor)});
    }
    logf("play: %s %d x %s", count > 0 ? "gave" : "took", std::abs(count), actor.c_str());
}
}

double play_clock() { return g_time; }
void play_init() { world_data_start(); }

bool any_open(std::initializer_list<int> ids) {
    for (int id : ids)
        if (screen_open(id)) return true;
    return false;
}

void mirror_small_map(bool flip) {
    static uint32_t circle = 0;
    static bool flipped = false;
    const uint32_t map = screen(42);
    if (!map || (!flip && !flipped)) { circle = 0; flipped = false; return; }
    if (!pane_is(circle, "N_Cut_01")) {
        uint32_t root = rd32(map + kMapPane);
        if (!pane_is(root, "N_MiniMap_00")) return;
        for (int up = 0; up < 8 && !pane_is(root, "RootPane"); up++) root = rd32(root + kPaneParent);
        circle = pane_is(root, "RootPane") ? find_pane(root, "N_Cut_01", 2) : 0;
        if (!circle) return;
    }
    int left = 40;
    for (uint32_t c = rd32(circle + kPaneChildren); c > 0x20000000 && c != circle + kPaneChildren && left--; c = rd32(c)) {
        const float x = std::fabs(rdf32(c + kPaneScale));
        if (rdf32(c + kPaneScale) == (flip ? -x : x)) continue;
        wrf32(c + kPaneScale, flip ? -x : x);
        wr8(c + kPaneFlags, rd8(c + kPaneFlags) | 0x10);
    }
    flipped = flip;
}

void mirror_tick(PadState& pad, bool world) {
    const uint32_t ui = rd32(kUi), menu = ui && rd32(ui + kUiState) & 4 ? rd32(ui + kUiMenu) : 0;
    g_mirrored = world && settings().mirror && (g_photo.on || ((!menu || menu == 3) && !any_open({17, 44, 46, 68, 74, 75, 76})));
    set_hook(4, settings().mirror);
    mirror_small_map(g_mirrored);
    if (!g_mirrored) return;
    pad.lx = -pad.lx;
    if (g_photo.on || menu != 3) pad.rx = -pad.rx;
}

bool running_event(const char* prefix) {
    return !strncmp(event_name(), prefix, strlen(prefix));
}

void text_tick(PadState& pad) {
    static double typing = 0, next = 0;
    bool now = false;
    for (int id : {17, 74, 76})
        if (screen_open(id)) now |= rd32(screen(id) + kTextState) == 1;
    if (!now) { typing = 0; return; }
    if (typing == 0) { typing = g_time; next = g_time + (settings().text_speed == 2 ? 0.03 : 0.4); }
    if (g_time < next) return;
    if (g_time < next + 0.03) pad.hold |= pad_button_bit(PB_B);
    else next = g_time + 0.25;
}

void set_solver(PPCContext& ctx) {
    constexpr uint32_t kStiffness = 0x1047C3E8, kDamping = 0x1047C3F0;
    const uint32_t steps = (uint32_t)ctx.r[1] + 8;
    const float want = (float)ctx.f[8].ps0 * 6;
    float stiffness = 0.6f, damping = 0.9f;
    if (want > 0 && want < 5.94f) {
        const uint32_t whole = std::max(1u, (uint32_t)std::ceil(want - 0.03f));
        const float length = std::min(want / whole, 1.0f);
        wr32(steps, whole);
        stiffness *= std::pow(length, 1.6f);
        damping = 1 - std::pow(1 - damping, length);
    } else if (!rd32(steps)) {
        wr32(steps, 1);
    }
    wrf32(kStiffness, stiffness);
    wrf32(kDamping, damping);
}

void play_tick(PPCContext& ctx, PadState& pad) {
    static const bool steady = [] {
        constexpr uint32_t kSteps = 0x03800574;
        const bool ok = ppc_slot_hook(kSteps, rd32(kSteps), set_solver);
        if (!ok) logf("play: %08X cannot be hooked", kSteps);
        return ok;
    }();
    (void)steady;
    static Clock::time_point last = Clock::now();
    const auto now = Clock::now();
    const float real = std::chrono::duration<float>(now - last).count();
    last = now;
    const float dt = std::clamp(real, 0.0f, 0.1f);
    g_time += real;
    if (real > 1e-4f && real < 0.5f) g_fps += (1 / real - g_fps) * std::min(1.0f, real * 4);

    const Settings& s = settings();
    const uint32_t a = player();
    const Vec here = a ? actor_position(a) : Vec{};
    const bool title = std::fabs(here.x + 1060) < 1 && std::fabs(here.z - 1830) < 1;
    const bool world = a && !title && boot_loading_done();
    const bool field = world && stage_is_field();

    std::vector<Request> todo;
    {
        std::lock_guard lk(g_mtx);
        todo.swap(g_requests);
    }
    for (auto& r : todo) {
        if (r.what == Request::Photo && g_photo.on) { photo_stop(); continue; }
        if (!world) { overlay_notify("Load a save first", 2000); continue; }
        if (r.what != Request::Photo && r.what != Request::None) achievements_cheated();
        if (r.what == Request::Photo) { if (!g_game_menu && in_control()) photo_start(); }
        else if (r.what == Request::Item) item_change(ctx, r.to.name, r.count);
        else if (r.what == Request::Rupees) flag_set_s32(ctx, kFlagRupees, r.count);
        else if (r.what == Request::Heal) { if (const uint32_t l = life_address(ctx, a)) wr32(l, (uint32_t)max_life(ctx, a)); }
        else if (r.what == Request::Hearts) {
            flag_set_s32(ctx, crc32_of("MaxHartValue"), r.count * 4);
            if (const uint32_t l = life_address(ctx, a)) wr32(l, (uint32_t)r.count * 4);
        }
        else if (r.what == Request::Life) { if (const uint32_t l = life_address(ctx, a)) wr32(l, (uint32_t)std::clamp(r.count, 1, std::max(1, max_life(ctx, a)))); }
        else if (r.what == Request::Chest) { if (!dev_chest(ctx, a, r.to.name)) overlay_notify("The chest could not be made", 3000); }
        else if (r.what == Request::Hour) extra_set_hour(r.to.x);
        else if (r.what == Request::BloodMoon) extra_blood_moon(ctx);
        else if (r.what == Request::None) g_travel.phase = Travel::Idle;
        else if (r.what == Request::Travel) travel_start(ctx, a, r.to);
        else if (r.what == Request::Inside) {
            const size_t space = r.to.name.find(' ');
            g_inside = {r.to.name.substr(0, space), r.to.name.substr(space + 1), Clock::now()};
        }
    }
    if (!world) photo_stop();
    if (title) g_travel.phase = Travel::Idle;

    static Clock::time_point safe_until{};
    if (g_travel.phase != Travel::Idle || dev_fly()) safe_until = now + std::chrono::seconds(3);
    if (dev_fly()) g_soft_landing = now;
    g_shield = now < safe_until || seconds_since(g_soft_landing) < 6;
    set_hook(0, true);
    set_hook(1, s.infinite_hearts || g_shield || play_log());
    set_hook(2, s.enemy_health || play_log());
    static int speed_off = 0;
    const bool speed = g_photo.on;
    speed_off = speed ? 0 : speed_off + 1;
    set_hook(3, speed || (g_hooks[3].on && speed_off < 5));

    g_play_talk = world && any_open({17, 74, 76});
    prompts_tick(world);
    dev_input_tick(pad, world);
    dev_tour_tick(pad, world);
    actions_tick(ctx, world, pad);
    g_buttons = pad.hold;
    set_hook(5, s.equip_sets);
    dressing_tick(ctx);
    companion_tick();
    mirror_tick(pad, world);
    dev_look_tick(pad, world, real);
    keymouse_tick(ctx, pad, world);
    menus_tick(ctx, pad, world, hud_tick(world, g_status.life));
    sensor_tick(ctx, world);
    g_cutscene = world && running_event("Demo");
    if (s.text_speed && world) text_tick(pad);
    extra_tick();
    options_tick(ctx, world);
    g_in_dungeon = world && !field;
    {
        const uint32_t ui = rd32(kUi);
        g_game_menu = !world || (ui && rd32(ui + kUiState) & 4);
        g_inventory = world && g_game_menu && screen_open(46);
        pointer_tick(pad, g_game_menu, world && any_open({17, 74, 76}));
    }
    if (world) {
        assists_tick(ctx, a, pad, dt);
        const bool going = g_travel.phase != Travel::Idle;
        travel_tick(ctx, a, dt);
        inside_tick(ctx, a);
        if (going && g_travel.phase == Travel::Idle && g_travel.to.turn) dev_look(true, g_travel.to.yaw, true, g_travel.to.pitch);
        dev_fly_tick(ctx, a, dt);
        photo_tick(pad, dt);
        korok_tick(ctx);
        places_tick(ctx);
        static double wait = 0;
        if (play_log() && (wait -= real) <= 0) {
            wait = 0.5;
            logf("play: at %.1f %.1f %.1f, field %d, life %d of %d, stamina %.1f, rupees %d, fps %.0f", here.x, here.y, here.z, field,
                 g_status.life, g_status.max_life, rdf32(rd32(kPlayerInfo) + 0x68), flag_s32(ctx, kFlagRupees), g_fps);
        }
    }

    achievements_tick(ctx, world, world && in_control(), dt);

    std::lock_guard lk(g_mtx);
    g_status.in_world = world;
    g_status.stage = world ? stage_name() : "";
    g_status.in_control = world && in_control();
    g_status.entering = !g_inside.map.empty();
    g_status.x = here.x;
    g_status.y = here.y;
    g_status.z = here.z;
    g_status.traveling = g_travel.phase != Travel::Idle;
    g_status.travel_name = g_travel.to.name;
    g_status.hour = extra_hour();
    g_status.stamina = world ? rdf32(rd32(kPlayerInfo) + 0x68) : 0;
    g_status.rupees = world ? flag_s32(ctx, kFlagRupees) : 0;
    g_status.travel_left = length(g_travel.target - here);
    g_status.photo = g_photo.on;
    g_status.path_playing = g_photo.playing;
    g_status.path_loop = g_photo.loop;
    g_status.keyframes = (int)g_photo.path.size();
    g_status.path_seconds = path_seconds();
}

namespace guest {
const char* event_name() {
    const uint32_t ui = rd32(kUi), events = rd32(kEvents);
    if (!ui || !events || !(rd32(ui + kUiState) & kUiEvent)) return "";
    const uint32_t latest = rd32(events + kEventLatest), name = is_heap(latest) ? rd32(latest + kEventName) : 0;
    return name >= 0x10000000 && name < g_mem2_end ? (const char*)g_mem + name : "";
}
const char* stage_name() {
    const uint32_t name = rd32(kStageName);
    return name >= 0x10000000 && name < g_mem2_end ? (const char*)g_mem + name : "";
}
bool stage_is_field() { return !strcmp(stage_name(), "MainField"); }
}

void dev_actor_move(PPCContext& ctx, uint32_t link, float x, float y, float z) { actor_move(ctx, link, {x, y, z}); }

PlayStatus play_status() {
    std::lock_guard lk(g_mtx);
    PlayStatus s = g_status;
    s.uptime = g_time;
    overlay_stats(s.fps, s.frame);
    s.target_age = g_status.target_age > 1e8 ? 1e9 : g_time + g_status.target_age;
    return s;
}

bool play_korok_found(size_t index) {
    std::lock_guard lk(g_mtx);
    return index < g_koroks_found.size() && g_koroks_found[index];
}

bool play_place_visited(size_t i) {
    std::lock_guard lk(g_mtx);
    return i < g_visited.size() && g_visited[i];
}

void play_travel(const PlaySpot& to) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Travel, to});
}
void play_inside(const std::string& map, const std::string& start) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Inside, {map + " " + start}});
}
void play_travel_stop() {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::None, {}});
}
void play_life(int quarters) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Life, {}, quarters});
}
void play_chest(const std::string& actor) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Chest, {actor}});
}
void play_item(const std::string& actor, int count) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Item, {actor}, count});
}
void play_rupees(int count) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Rupees, {}, count});
}
void play_heal() {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Heal, {}});
}
void play_hearts(int count) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Hearts, {}, std::clamp(count, 3, 30)});
}
void play_hour(float hour) {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Hour, {"", hour}});
}
void play_blood_moon() {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::BloodMoon, {}});
}
void play_photo_toggle() {
    std::lock_guard lk(g_mtx);
    g_requests.push_back({Request::Photo, {}});
}
void play_bench_view(const BenchView& v) {
    std::lock_guard lk(g_mtx);
    g_bench = v;
}
const PhotoFilter* play_photo_filter() { return g_filter ? &kFilters[g_filter] : nullptr; }
FreeCamera play_camera() {
    const Vec d = unit(g_cam_at - g_cam_pos);
    return {g_cam_pos.x, g_cam_pos.y, g_cam_pos.z, std::atan2(d.x, d.z) * 57.29578f, std::asin(std::clamp(d.y, -1.0f, 1.0f)) * 57.29578f};
}
bool play_photo_key(int k) {
    static const int keys[] = {SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_K, SDL_SCANCODE_BACKSPACE,
        SDL_SCANCODE_C, SDL_SCANCODE_P, SDL_SCANCODE_O, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS};
    return play_photo_active() && std::find(std::begin(keys), std::end(keys), k) != std::end(keys);
}
bool play_mirrored() { return g_mirrored; }
bool play_photo_active() {
    std::lock_guard lk(g_mtx);
    return g_status.photo;
}
