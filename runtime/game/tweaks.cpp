#include "tweaks.h"
#include "core/bridge.h"
#include "hud_shape.h"
#include "play_guest.h"
#include "core/runtime.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace {
Tweaks g_now;
bool g_started = false;

void set(PPCContext& ctx, int r, float v) { ctx.f[r].ps0 = ctx.f[r].ps1 = v; }
float get(const PPCContext& ctx, int r) { return (float)ctx.f[r].ps0; }

void site(uint32_t at, PPCSlotRun fn) {
    if (!ppc_slot_run(at, fn)) logf("tweaks: %08X cannot be changed", at);
}

void word(uint32_t at, uint32_t ins) {
    if (!ppc_slot_word(at, ins)) logf("tweaks: %08X cannot be changed", at);
}

constexpr uint32_t kNop = 0x60000000;

void number(uint32_t at, float value, bool on = true) {
    static std::map<uint32_t, float> before;
    const auto b = before.try_emplace(at, rdf32(at)).first;
    const float want = on ? value : b->second;
    if (rdf32(at) != want) wrf32(at, want);
}

constexpr float kTicksPerSecond = 62156250, kSlowest = 20;
constexpr int kFrames = 8;

struct Pace {
    float fps30 = 60, times1 = 2, times_half = 1;
    float over30 = 15, over1_5 = 0.75f, over1 = 0.5f;
} g_pace;
float g_recent[kFrames];
int g_recent_at = 0;
float g_stick_speed = 1;
float g_scene_limit = 0;
uint32_t g_scene_id = 0;

void set_pace(float fps) {
    fps = std::max(fps, kSlowest);
    g_pace.fps30 = fps;
    g_pace.times1 = fps / 30;
    g_pace.times_half = fps / 60;
    g_pace.over30 = 900 / fps;
    g_pace.over1_5 = 45 / fps;
    g_pace.over1 = 30 / fps;
}

float frame_ticks() {
    float sorted[kFrames], sum = 0, last = 0;
    std::copy(std::begin(g_recent), std::end(g_recent), sorted);
    std::sort(std::begin(sorted), std::end(sorted));
    sorted[kFrames - 1] = std::min(sorted[kFrames - 1], sorted[kFrames - 2] * 2);
    for (float t : sorted) sum += t;
    for (int i = 1; i <= 3; i++) last = std::max(last, g_recent[(g_recent_at + kFrames - i) % kFrames]);
    return std::min(sum / kFrames, last * 1.5f);
}

bool on_frame(PPCContext& ctx) {
    const uint32_t self = ctx.r[30];
    wr32(self + 0x78, ctx.r[0]);
    constexpr uint32_t kSpeedMark = 0x10327D60;
    g_stick_speed = rd32(kSpeedMark) == 0x1337 ? rdf32(kSpeedMark + 4) : g_now.menu_speed;
    if (const float forced = rdf32(self + 0xD0); forced != 0) {
        set_pace(forced);
        return false;
    }
    hle_call("gx2", "GX2SetSwapInterval", {0});
    const float ticks = (float)(int32_t)ctx.r[12];
    if (g_scene_limit != 0) {
        const float spare = std::max(0.0f, kTicksPerSecond / g_scene_limit - ticks);
        hle_call("coreinit", "OSSleepTicks", {0, (uint32_t)spare});
        set_pace(g_scene_limit);
        return false;
    }
    if (ticks <= 0) return false;
    g_recent[g_recent_at] = ticks;
    g_recent_at = (g_recent_at + 1) % kFrames;
    set_pace(kTicksPerSecond / frame_ticks());
    return false;
}

template <int R, float Pace::*V> bool load(PPCContext& ctx) {
    set(ctx, R, g_pace.*V);
    return false;
}

template <int R, int Thousandths> bool load_step(PPCContext& ctx) {
    set(ctx, R, Thousandths / 1000.0f * g_pace.over1);
    return false;
}

template <int R, int Thousandths> bool load_decay(PPCContext& ctx) {
    set(ctx, R, std::pow(Thousandths / 1000.0f, g_pace.over1));
    return false;
}

bool on_surf_grip(PPCContext& ctx) {
    wrf32(ctx.r[30] + 0x4C, std::pow(get(ctx, 0), g_pace.over1));
    return false;
}

bool on_surf_rub(PPCContext& ctx) {
    set(ctx, 6, 0.03f * g_pace.over1 * std::pow(rdf32(ctx.r[30] + 0x4C), g_pace.times1 - 1));
    return false;
}

bool on_surf_drag(PPCContext& ctx) {
    constexpr float kGroundLoss = 2.1f;
    const uint32_t at = ctx.r[30] + 0x3C;
    const float x = rdf32(at), y = rdf32(at + 4), z = rdf32(at + 8), speed = std::sqrt(x * x + y * y + z * z);
    const float lost = kGroundLoss * std::max(1 - g_pace.over1, 0.0f) * g_pace.over1 / 30;
    if (lost > 0 && speed > lost) {
        const float left = 1 - lost / speed;
        wrf32(at, x * left);
        wrf32(at + 4, y * left);
        wrf32(at + 8, z * left);
    }
    set(ctx, 8, 0.02f * g_pace.over1);
    return false;
}

bool on_surf_tilt(PPCContext& ctx) {
    const float keep = std::pow(0.5f, g_pace.over1);
    set(ctx, 30, 1 + keep - 2 * std::sqrt(keep) * std::cos(0.78539816f * g_pace.over1));
    return false;
}

bool on_air_tilt(PPCContext& ctx) {
    set(ctx, 30, 1 - std::pow(0.9f, g_pace.over1));
    return false;
}

bool on_flurry(PPCContext& ctx) {
    set(ctx, 13, get(ctx, 13) * g_pace.times1);
    ctx.fcmp(0, ctx.f[13].ps0, ctx.f[29].ps0);
    return false;
}

bool on_bow_time(PPCContext& ctx) {
    set(ctx, 1, rdf32(ctx.r[11] + 0xFC) * g_pace.over1);
    return false;
}

bool on_leaf_path(PPCContext& ctx) { set(ctx, 25, 30); return false; }
bool on_leaf_rest(PPCContext& ctx) { set(ctx, 0, get(ctx, 12) + g_pace.over1); return false; }
bool on_cycle(PPCContext& ctx) { set(ctx, 0, rdf32(ctx.r[9] + 0x36B4) / g_pace.times1); return false; }
bool on_ragdoll(PPCContext& ctx) { set(ctx, 12, 0.03333334f); return false; }
bool on_water_drag(PPCContext& ctx) {
    const float per_tick = get(ctx, 1), ticks = 1 / std::max(get(ctx, 2), 1e-3f);
    if (per_tick > 0 && per_tick < 1) set(ctx, 1, 1 - std::pow(1 - per_tick, ticks));
    return false;
}

thread_local float t_hinge_spin = 0;

template <uint32_t Read, bool Spin> bool on_hinge_speed(PPCContext& ctx) {
    const uint32_t speed = ctx.r[1] + 0x5C;
    ctx.r[4] = speed;
    const float part = std::min(g_pace.over1, 1.0f);
    if (part == 1) return false;
    float wanted[3], apart = 0, size = 0;
    for (int i = 0; i < 3; i++) wanted[i] = rdf32(speed + i * 4);
    {
        guest::Saved keep(ctx);
        guest_call(ctx, Read, {speed, rd32(ctx.r[29] + 0x18)});
    }
    for (int i = 0; i < 3; i++) {
        apart += (wanted[i] - rdf32(speed + i * 4)) * (wanted[i] - rdf32(speed + i * 4));
        size += wanted[i] * wanted[i];
    }
    if (Spin) t_hinge_spin = std::sqrt(size);
    const bool pushed = std::sqrt(apart) > 1 + t_hinge_spin * 0.6f;
    for (int i = 0; i < 3; i++) {
        const float now = rdf32(speed + i * 4);
        wrf32(speed + i * 4, pushed ? wanted[i] : now + (wanted[i] - now) * part);
    }
    return false;
}

struct Fall { float speed, extra; bool added = false; };
std::mutex g_fall_lock;
std::unordered_map<uint32_t, Fall> g_falls;
struct Leap { float start; uint32_t seen; };
std::unordered_map<uint32_t, Leap> g_leaps;
uint32_t g_world_steps = 0;
float g_last_step = 1 / 30.0f;

float leap_start(uint32_t body) {
    Leap& leap = g_leaps.try_emplace(body, Leap{g_last_step, g_world_steps}).first->second;
    if (g_world_steps - leap.seen > 8) leap.start = g_last_step;
    leap.seen = g_world_steps;
    return leap.start;
}

bool on_walker_speed(PPCContext& ctx) {
    ctx.r[4] = ctx.r[1] + 0x20;
    const uint32_t self = ctx.r[31], body = rd32(self + 4), input = rd32(self + 0x10);
    const float speed = rdf32(ctx.r[1] + 0x24), step = rdf32(input + 0x88), missing = 1 / 30.0f - step;
    std::lock_guard lk(g_fall_lock);
    if (ctx.r[28] != 1) {
        const auto f = g_falls.find(body);
        if (f != g_falls.end() && std::fabs(f->second.speed - speed) > 1e-3f) g_falls.erase(f);
        return false;
    }
    const float gravity = rdf32(input + 0xB4), change = (speed - rdf32(input + 0xA4)) * rdf32(input + 0x8C);
    const bool in_air = rd32(rd32(self + 0x14) + 0x10) != 0;
    if (!in_air) g_leaps.erase(body);
    const float share = in_air ? missing / 2 + step - leap_start(body) : 0;
    if (share != 0 && gravity < 0 && change < 0) g_falls[body] = {speed, -std::max(change, gravity) * share};
    else g_falls.erase(body);
    return false;
}

void add_falls() {
    for (auto& [body, f] : g_falls) {
        const uint32_t entity = rd32(body + 0x5C), at = entity + 0x1B4;
        f.added = entity && std::fabs(rdf32(at) - f.speed) < 1e-3f;
        if (f.added) wrf32(at, f.speed + f.extra);
    }
}

void take_falls() {
    for (const auto& [body, f] : g_falls) {
        const uint32_t entity = rd32(body + 0x5C), at = entity + 0x1B4;
        if (!f.added || !entity) continue;
        const float raised = f.speed + f.extra, now = rdf32(at), left = now / raised;
        if (std::fabs(now - raised) < 1e-3f) wrf32(at, f.speed);
        else if (raised * f.speed > 0 && left >= 0 && left <= 1) wrf32(at, f.speed * left);
    }
    g_falls.clear();
}

std::atomic<bool> g_rest_step{true};
std::unordered_map<uint32_t, float> g_rest_time;

void count_rest(uint32_t worlds, float seconds) {
    float& time = g_rest_time[worlds];
    time += std::clamp(seconds * 30, 0.0f, 1.0f);
    const bool whole = time > 0.98f;
    if (whole) time = std::max(time - 1, 0.0f);
    g_rest_step = whole;
}

template <int Count, int Masked> bool on_rest_count(PPCContext& ctx) {
    if (!g_rest_step) {
        ctx.r[Count]--;
        ctx.cmp_s(0, 1, 0);
        return false;
    }
    ctx.r[Masked] = ctx.r[Count] & 3;
    ctx.cmp_s(0, (int32_t)ctx.r[Masked], 0);
    return false;
}

constexpr uint32_t kRestFlags = 0x32D, kRestCount = 0x32F;
thread_local std::array<uint8_t, 3> g_rest_flags;

bool on_world_rest(PPCContext& ctx) {
    const uint32_t world = ctx.r[5];
    ctx.r[6] = rd8(world + kRestCount);
    for (int i = 0; i < 3; i++) g_rest_flags[i] = rd8(world + kRestFlags + i);
    return false;
}

bool on_world_rested(PPCContext& ctx) {
    const uint32_t world = ctx.r[3] = rd32(ctx.r[30] + 0xC);
    if (!g_rest_step)
        for (int i = 0; i < 3; i++) wr8(world + kRestFlags + i, g_rest_flags[i]);
    return false;
}

bool on_world_step(PPCContext& ctx) {
    set(ctx, 1, rdf32(ctx.r[31] + 0x44));
    std::lock_guard lk(g_fall_lock);
    count_rest(ctx.r[31], rdf32(ctx.r[31] + 0x44));
    add_falls();
    return false;
}

bool on_world_stepped(PPCContext& ctx) {
    ctx.r[5] = rd8(ctx.r[31] + 0x40);
    std::lock_guard lk(g_fall_lock);
    take_falls();
    g_last_step = rdf32(ctx.r[31] + 0x44);
    g_world_steps++;
    return false;
}

struct Drop { uint32_t at; float moves[3], after[3]; };
thread_local Drop t_drop;

float wide(uint16_t half) { return std::bit_cast<float>((uint32_t)half << 16); }

void drop_more(PPCContext& ctx) {
    constexpr double whole = 1 / 30.0;
    const uint32_t body = ctx.r[18], kind = rd8(body + 8), speed = body + 0xD0;
    const double step = rdf32(ctx.r[25] + 8), part = step / whole;
    t_drop.at = 0;
    if (kind == 4 || kind == 7 || step <= 0 || step == (float)whole || part > 2) return;
    const double drag = wide(rd16(body + 0xB4)), pull = wide(rd16(body + 0x11E)) * wide(rd16(body + 0xB8)), slowed = 1 - drag * step, kept = 1 - drag * whole;
    if (drag < 0 || kept <= 0) return;
    const double kept_part = std::pow(kept, part), lost = 1 - kept;
    t_drop.at = speed;
    for (int i = 0; i < 3; i++) {
        const double now = rdf32(speed + i * 4), gain = rdf32(ctx.r[26] + i * 4) * pull;
        double after = now, moves = now + gain * (1 / part - 1) / 2;
        if (lost > 1e-4) {
            const double limit = gain / part * kept / lost, from = now / slowed - gain - limit;
            after = limit + from * kept_part;
            moves = limit + from * kept * (1 - kept_part) / (lost * part);
        }
        t_drop.after[i] = (float)after;
        t_drop.moves[i] = (float)moves;
        wrf32(speed + i * 4, t_drop.moves[i]);
    }
}

void drop_done() {
    const uint32_t at = std::exchange(t_drop.at, 0);
    if (!at) return;
    for (int i = 0; i < 3; i++) if (rdf32(at + i * 4) != t_drop.moves[i]) return;
    for (int i = 0; i < 3; i++) wrf32(at + i * 4, t_drop.after[i]);
}

bool on_spun_move(PPCContext& ctx) {
    ctx.r[6] = ctx.r[18] + 0x10;
    drop_more(ctx);
    return false;
}

bool on_spun_moved(PPCContext& ctx) {
    ctx.r[5] = ctx.r[1] + 0x20;
    drop_done();
    return false;
}

bool on_loose_move(PPCContext& ctx) {
    ctx.r[3] = ctx.r[25];
    drop_more(ctx);
    return false;
}

bool on_loose_moved(PPCContext& ctx) {
    ctx.r[4] = rd8(ctx.r[18] + 9);
    drop_done();
    return false;
}

bool on_fence(PPCContext& ctx) {
    ctx.r[0] = 1 - ctx.r[10];
    ctx.r[6] = ctx.r[12] + ctx.r[0];
    return false;
}

bool leave(PPCContext&) { return true; }

bool on_scene_begin(PPCContext& ctx) {
    constexpr int kSlow[] = {1100, 1110, 1120, 1130, 1140, 1150, 1160, 1170, 1180, 1190, 1200, 1210, 1220, 1230, 1240, 1250,
                             1620, 1630, 1690, 3340, 3480, 3481};
    const uint32_t name = ctx.r[12] = rd32(ctx.r[29] + 8);
    if (!name || rd8(name + 1) != 'e' || rd8(name + 2) != 'm' || rd8(name + 3) != 'o') return false;
    const auto digit = [&](uint32_t at) { return (int)rd8(name + at) - '0'; };
    const int id = digit(4) * 1000 + digit(5) * 100 + digit(6) * 10 + digit(8);
    const float limit = id == 1030 ? 60 : std::find(std::begin(kSlow), std::end(kSlow), id) != std::end(kSlow) ? 30 : 0;
    if (!limit) return false;
    g_scene_id = ctx.r[9];
    g_scene_limit = limit;
    logf("tweaks: scene %d runs at %.0f FPS", id, limit);
    return false;
}

bool on_scene_end(PPCContext& ctx) {
    ctx.r[11] = rd32(ctx.r[30] + 0x27C);
    if (rd32(ctx.r[30] + 0x274) == g_scene_id) g_scene_limit = 0;
    return false;
}

bool on_buttons(PPCContext& ctx) {
    constexpr uint32_t kStickMask = 0x030BD28C;
    constexpr int kStep = 1092;
    const uint32_t pad = ctx.r[3], held = ctx.r[4], touched = ctx.r[5];
    uint32_t sticks = 0, cross = 0;
    for (int side = 0; side < 2; side++) {
        const int32_t shift = (int32_t)rd32(pad + 252 + side * 4);
        if (shift < 0) continue;
        set(ctx, 1, rdf32(pad + 232 + side * 4));
        set(ctx, 2, rdf32(pad + 240 + side * 4));
        sticks |= guest_call(ctx, kStickMask, {pad, held, pad + 280 + side * 8, (uint32_t)shift});
        cross |= 15u << (shift & 31);
    }
    const uint32_t now = (rd32(pad + 268) & ~cross) | sticks;
    wr32(pad + 268, now);
    wr32(pad + 4, held & ~now);
    wr32(pad, now & ~held);
    uint32_t repeats = 0;
    const uint32_t step = (uint32_t)(32768 / g_pace.fps30 * g_stick_speed);
    const int count = (int)rd32(pad + 248);
    for (int i = 0; i < count; i++) {
        const uint32_t frames = pad + 40 + 2 * i, part = pad + 104 + 2 * i;
        if (!(now >> i & 1)) {
            wr16(frames, 0);
            wr16(part, 0);
            continue;
        }
        const uint32_t sum = (rd16(part) + step) & 0xFFFF;
        if (sum < kStep) {
            wr16(part, (uint16_t)sum);
            continue;
        }
        wr16(part, (uint16_t)(sum - kStep));
        const uint32_t shown = rd16(frames), wait = rd8(pad + 168 + i), every = rd8(pad + 200 + i);
        if (every && shown >= wait && (shown - wait) % every == 0) repeats |= 1u << i;
        wr16(frames, (uint16_t)(shown + 1));
    }
    wr32(pad + 8, repeats);
    const uint32_t touch = rd32(pad + 12);
    if (touched) wr32(pad + 12, touch & 1 ? 0 : (touch & ~2u) | 4);
    else wr32(pad + 12, touch & 1 ? (touch & ~4u) | 2 : 0);
    wr32(pad + 16, (uint32_t)(int32_t)rdf32(pad + 272));
    wr32(pad + 20, (uint32_t)(int32_t)rdf32(pad + 276));
    return true;
}

bool on_actor_sight(PPCContext& ctx) {
    set(ctx, 9, g_now.actors);
    wrf32(ctx.r[28] + 0x13BC, g_now.actors);
    return false;
}

bool on_object_sight(PPCContext& ctx) { set(ctx, 0, g_now.objects); return false; }

bool on_object_fade(PPCContext& ctx) {
    const float divide = 2 - g_now.objects;
    set(ctx, 13, get(ctx, 1) * get(ctx, 1) * divide);
    set(ctx, 1, divide);
    return false;
}

bool on_tree_sight(PPCContext& ctx) { set(ctx, 12, g_now.trees); return false; }
bool on_view_angle(PPCContext& ctx) { set(ctx, 1, rdf32(ctx.r[31] + 0x68) * g_now.fov); return false; }
bool on_wear(PPCContext& ctx) { set(ctx, 31, get(ctx, 1) * g_now.wear); return false; }

bool on_draw_speed(PPCContext& ctx) { set(ctx, 0, g_now.arrow_speed); return false; }

bool spawn_blocked(uint32_t text) {
    static constexpr struct { int bit; std::string_view start; } kKinds[] = {
        {kNoYiga, "Enemy_Assassin_"}, {kNoSkeletons, "Enemy_Bokoblin_Bone"}, {kNoSkeletons, "Enemy_Moriblin_Bone"}, {kNoSkeletons, "Enemy_Lizalfos_Bone"},
        {kNoKeese, "Enemy_Keese"}, {kNoChuchus, "Enemy_Chuchu"}, {kNoOctoroks, "Enemy_Octarock"}, {kNoLizalfos, "Enemy_Lizalfos"}, {kNoAnimals, "Animal_"},
    };
    if (text < 0x10000000 || text >= g_mem2_end) return false;
    const std::string_view name = (const char*)g_mem + text;
    for (const auto& k : kKinds)
        if (g_now.no_spawn & k.bit && name.starts_with(k.start)) return true;
    return false;
}

bool on_random_spawn(PPCContext& ctx) {
    const uint32_t text = rd32(ctx.r[1] + 0x40);
    static const bool log = getenv("SHEIKAH_PLAY_LOG") != nullptr;
    const bool blocked = spawn_blocked(text);
    if (log) logf("tweaks: random spawn %s%s", text > 0x10000000 && text < g_mem2_end ? (const char*)g_mem + text : "?", blocked ? " prevented" : "");
    if (blocked) ctx.r[3] = 0;
    ctx.cmp_s(0, (int32_t)ctx.r[3], blocked ? 1 : 0);
    return false;
}

bool on_title_version(PPCContext& ctx) {
    static const uint32_t text = [] {
        const std::string name = "Sheikah Recomp " SHEIKAH_VERSION;
        const uint32_t at = sys_alloc(64);
        memcpy(g_mem + at, name.c_str(), std::min<size_t>(name.size() + 1, 63));
        return at;
    }();
    ctx.r[4] = text;
    return false;
}

struct Shape {
    float ratio = 16.0f / 9, narrow = 1, wide = 1, side = 0, far = 0;
    int hud = 0;
} g_shape;

bool on_ratio_doll(PPCContext& ctx) { set(ctx, 4, g_shape.ratio); return false; }
bool on_ratio_world(PPCContext& ctx) { set(ctx, 12, g_shape.ratio); return false; }
bool on_grass_cull(PPCContext& ctx) { set(ctx, 11, g_shape.hud ? g_shape.narrow : 1); return false; }

constexpr size_t kNameLength = 34;
char g_screen[kNameLength + 1], g_part[kNameLength + 1];
bool g_part_weather = false;
const std::vector<const PaneGroup*>* g_screen_rules = nullptr;
uint32_t g_map_pane = 0;
bool g_map_small = true;

void copy_name(char* to, uint32_t from, char stop) {
    size_t i = 0;
    for (; i < kNameLength; i++) {
        const char c = (char)rd8(from + (uint32_t)i);
        if (!c || c == stop) break;
        to[i] = c;
    }
    to[i] = 0;
}

const std::vector<const PaneGroup*>* rules_of(std::string_view screen) {
    static const std::map<std::string_view, std::vector<const PaneGroup*>> all = [] {
        std::map<std::string_view, std::vector<const PaneGroup*>> m;
        for (const PaneGroup& g : kPaneGroups)
            for (const char* s : g.screens) m[s].push_back(&g);
        return m;
    }();
    const auto it = all.find(screen);
    return it == all.end() ? nullptr : &it->second;
}

void scale(uint32_t at, float by) { wrf32(at, rdf32(at) * by); }
void add(uint32_t at, float by) { wrf32(at, rdf32(at) + by); }

struct Placed {
    std::array<char, kNameLength> name;
    const PaneRule* rule;
    std::array<float, 4> own, made;
};
constexpr std::array<uint32_t, 4> kPaneParts = {0x1C, 0x34, 0x38, 0x3C};
constexpr uint32_t kPaneFlags = 0x44, kPaneMoved = 0x10;
std::mutex g_placed_lock;
std::unordered_map<uint32_t, Placed> g_placed;
std::unordered_map<uint32_t, std::array<float, 2>> g_strips;

std::array<float, 4> parts_of(uint32_t pane, uint32_t size) { return {rdf32(pane + kPaneParts[0]), rdf32(pane + kPaneParts[1]), rdf32(pane + kPaneParts[2]), size ? rdf32(size) : 0}; }

float to_edge(float x) { return x + std::copysign((640 - std::fabs(x)) * (1 - g_shape.narrow), x < 0 ? -1.0f : 1.0f); }

void place(uint32_t size, uint32_t pane, const PaneRule& rule) {
    const uint32_t x = pane + 0x1C, width = pane + 0x34, height = pane + 0x38;
    const bool edges = g_shape.hud == 1;
    const float narrow = g_shape.narrow;
    switch (rule.move) {
    case Pane::Narrow: scale(width, narrow); break;
    case Pane::NarrowIn: scale(width, narrow); scale(x, narrow); break;
    case Pane::MoveIn: scale(x, narrow); break;
    case Pane::Side: scale(width, narrow); edges ? wrf32(x, to_edge(rdf32(x))) : scale(x, narrow); break;
    case Pane::Edge: scale(width, narrow); wrf32(x, to_edge(rdf32(x))); break;
    case Pane::PushEdge: wrf32(x, to_edge(rdf32(x))); break;
    case Pane::SideOf: {
        const float parent = rule.side != kClock ? rule.side : edges ? 342 * 0.85f : 342 / 0.85f;
        scale(width, narrow);
        wrf32(x, edges ? to_edge(rdf32(x) + parent) - parent : (rdf32(x) - parent) * (1 - narrow));
        break;
    }
    case Pane::Left: scale(width, narrow); add(x, -g_shape.side); break;
    case Pane::LeftSide: scale(width, narrow); if (edges) add(x, -g_shape.side); break;
    case Pane::Right: scale(width, narrow); add(x, g_shape.side); break;
    case Pane::PushRight: add(x, g_shape.side); break;
    case Pane::PushFar: add(x, g_shape.far); break;
    case Pane::Widen: scale(width, g_shape.wide); break;
    case Pane::WidenSize: scale(size, g_shape.wide); break;
    case Pane::Taller: scale(height, g_shape.wide); break;
    case Pane::Map: scale(width, narrow); break;
    }
}

void place_map() {
    if (g_map_pane) wrf32(g_map_pane + kPaneParts[0], g_shape.hud == 1 && g_map_small ? g_shape.side : 0);
}

void place_new(PPCContext& ctx, uint32_t pane, const PaneRule& rule) {
    std::lock_guard lock(g_placed_lock);
    Placed& p = g_placed[pane];
    memcpy(p.name.data(), g_mem + pane + 0x80, kNameLength);
    p.rule = &rule;
    if (rule.move == Pane::Map) g_map_pane = pane;
    p.own = parts_of(pane, ctx.r[27]);
    if (g_shape.hud) place(ctx.r[27], pane, rule);
    p.made = parts_of(pane, ctx.r[27]);
}

void place_again() {
    std::lock_guard lock(g_placed_lock);
    std::erase_if(g_placed, [&](auto& entry) {
        auto& [pane, p] = entry;
        if (strncmp(p.name.data(), (const char*)g_mem + pane + 0x80, kNameLength)) return true;
        const uint32_t size = pane + kPaneParts[3];
        const std::array<float, 4> now = parts_of(pane, size);
        for (int i = 0; i < 4; i++)
            if (now[i] == p.made[i]) wrf32(pane + kPaneParts[i], p.own[i]);
        const std::array<float, 4> before = parts_of(pane, size);
        if (g_shape.hud) place(size, pane, *p.rule);
        const std::array<float, 4> after = parts_of(pane, size);
        for (int i = 0; i < 4; i++)
            if (before[i] != p.own[i]) wrf32(pane + kPaneParts[i], before[i]);
            else p.made[i] = after[i];
        wr8(pane + kPaneFlags, rd8(pane + kPaneFlags) | kPaneMoved);
        return false;
    });
    if (!g_placed.contains(g_map_pane)) g_map_pane = 0;
    place_map();
    std::erase_if(g_strips, [](auto& strip) {
        auto& [own, made] = strip.second;
        if (rdf32(strip.first) != made) return true;
        wrf32(strip.first, made = g_shape.hud ? g_shape.narrow : own);
        return false;
    });
}

bool on_layout(PPCContext& ctx) {
    copy_name(g_screen, rd32(ctx.r[1] + 0x1C), '.');
    g_part[0] = 0;
    g_part_weather = false;
    g_screen_rules = rules_of(g_screen);
    ctx.r[11] = rd32(ctx.r[30] + 0xC);
    return false;
}

bool on_pane(PPCContext& ctx) {
    ctx.r[0] = rd32(ctx.r[30] + 0x24);
    const uint32_t pane = ctx.r[31];
    char name[kNameLength + 1];
    copy_name(name, pane + 0x80, 0);
    if (name[0] == 'P' && name[1] == 'a') {
        memcpy(g_part, name, sizeof name);
        g_part_weather = !strcmp(name, "Pa_Weather_00");
    }
    if (!g_screen_rules) return false;
    for (const PaneGroup* g : *g_screen_rules) {
        if (g->part && strcmp(g->part, g_part)) continue;
        for (const PaneRule& r : g->rules)
            if (!strcmp(r.name, name)) { place_new(ctx, pane, r); break; }
        break;
    }
    return false;
}

bool on_pane_moving(PPCContext& ctx) {
    float v = get(ctx, 1);
    const uint32_t pane = ctx.r[30], parent = rd32(pane + 0xC);
    if (ctx.r[27] == 0 && parent) {
        char name[kNameLength + 1], above[kNameLength + 1];
        copy_name(name, pane + 0x80, 0);
        copy_name(above, parent + 0x80, 0);
        const bool gauge = !strcmp(name, "Pa_TempMeter_00") || !strcmp(name, "Pa_SoundGauge_00") || !strcmp(name, "Pa_Sensor_00");
        if (gauge && !strcmp(above, "N_All_00")) set(ctx, 1, v = (v - 392) * g_shape.narrow + 392);
    }
    wrf32(ctx.r[7] + ctx.r[29], v);
    return false;
}

bool on_map_place(PPCContext& ctx) {
    ctx.cmp_s(0, (int32_t)ctx.r[3], 0);
    g_map_small = ctx.r[31] == 0;
    place_map();
    return false;
}

bool on_pane_view(PPCContext& ctx) {
    wr32(ctx.r[4] + 0x10, ctx.r[0]);
    if (!g_part_weather) return false;
    std::lock_guard lock(g_placed_lock);
    const uint32_t at = ctx.r[4] + 8;
    auto& [own, made] = g_strips[at];
    own = made = rdf32(at);
    if (g_shape.hud) wrf32(at, made = g_shape.narrow);
    return false;
}

void set_shape(const Tweaks& t) {
    const double ratio = (double)t.scene_w / t.scene_h, narrow = 16.0 / 9 / ratio;
    const Shape next = {(float)ratio, (float)narrow, (float)(1 / narrow), (float)(narrow * (360 * ratio - 640)), (float)(narrow * (t.scene_w / 2.0 - 640)), t.hud};
    const bool moved = next.hud != g_shape.hud || (next.hud && std::fabs(next.ratio - g_shape.ratio) > 0.01f);
    g_shape = next;
    for (uint32_t at : {0x101BF8E8u, 0x1030A57Cu, 0x1036DD4Cu}) number(at, (float)ratio);
    number(0x1047BFB8, t.hud ? 60 : 120);
    site(0x02E2C578, on_ratio_doll);
    site(0x0386D020, on_ratio_world);
    site(0x035B0A38, on_grass_cull);
    site(0x03A3EDC4, on_layout);
    site(0x03C496B8, on_pane);
    site(0x03C46298, t.hud ? on_pane_moving : nullptr);
    site(0x02F60204, on_map_place);
    site(0x03C56CD0, on_pane_view);
    if (moved && g_started) place_again();
}

void set_any_rate() {
    set_pace((float)g_now.fps);
    std::fill(std::begin(g_recent), std::end(g_recent), kTicksPerSecond / 30);
    number(0x1031E2C0, 2);
    number(0x100775AC, -999);
    site(0x031FA97C, on_frame);
    site(0x03053BD4, leave);
    site(0x030BD694, on_buttons);
    site(0x031D2D2C, on_scene_begin);
    site(0x031D3798, on_scene_end);
    site(0x031FAAFC, on_fence);
    site(0x031FACCC, leave);
    site(0x02C6B8F8, on_flurry);
    site(0x02D5F760, on_bow_time);
    site(0x03793380, load<0, &Pace::over1>);
    site(0x03415C24, load<0, &Pace::over1>);
    site(0x02D90D30, load<11, &Pace::fps30>);
    site(0x02D90D8C, load<11, &Pace::fps30>);
    site(0x037DC360, load<13, &Pace::over1>);
    site(0x02F62B40, load<0, &Pace::over1>);
    site(0x020E551C, load<11, &Pace::over30>);
    site(0x020E731C, load<13, &Pace::over30>);
    site(0x020E3EB8, load<13, &Pace::times_half>);
    site(0x020E5398, load<13, &Pace::times_half>);
    site(0x033609E0, load<0, &Pace::over1>);
    site(0x0335FD9C, load_decay<12, 960>);
    site(0x0335FDD4, load_decay<12, 960>);
    site(0x0335FF10, on_surf_rub);
    site(0x0335FF24, load_step<9, 3000>);
    site(0x033600A8, on_surf_drag);
    site(0x0335FE1C, on_surf_grip);
    site(0x0335FE58, on_surf_grip);
    site(0x033601F4, load_decay<8, 500>);
    site(0x0336023C, load_decay<8, 500>);
    site(0x03360DC0, on_surf_tilt);
    site(0x03361038, on_air_tilt);
    site(0x03360930, load_step<12, 50>);
    site(0x03361F84, load_step<13, 20>);
    site(0x02B951F0, load<11, &Pace::over1_5>);
    site(0x02B95240, load<9, &Pace::fps30>);
    site(0x0348BA3C, on_leaf_path);
    site(0x022AC944, on_leaf_rest);
    site(0x0209FFC0, on_cycle);
    site(0x0333D350, on_ragdoll);
    site(0x034859A8, on_hinge_speed<0x03488BE0, true>);
    site(0x034859C4, on_hinge_speed<0x03488B40, false>);
    site(0x034A8134, on_water_drag);
    site(0x034A81AC, on_water_drag);
    site(0x0344AD78, on_walker_speed);
    site(0x037FFAE8, on_world_step);
    site(0x037FFAFC, on_world_stepped);
    site(0x040CA8F8, on_rest_count<4, 7>);
    site(0x040CC200, on_rest_count<10, 0>);
    site(0x040C2EA8, on_world_rest);
    site(0x040C2F08, on_world_rested);
    site(0x040CA654, on_spun_move);
    site(0x040CA65C, on_spun_moved);
    site(0x040CA8E8, on_loose_move);
    site(0x040CA8F0, on_loose_moved);
    word(0x0333D80C, 0xFD20F890);
    word(0x0333DC78, 0xFD20F090);
    word(0x0333DD58, 0xFD20F090);
    for (uint32_t at : {0x03793328u, 0x03793334u, 0x0379338Cu, 0x03415C2Cu, 0x0307CCE0u}) word(at, kNop);
}

void set_more_memory() {
    constexpr struct { uint32_t at, ins; } kHeaps[] = {
        {0x02C5E660, 0x3D208B60}, {0x032015E0, 0x3C600100}, {0x03201A44, 0x3C600080}, {0x03201A5C, 0x38630000},
        {0x037FD6A4, 0x3CC00500}, {0x037FD758, 0x3C600008}, {0x037FD6D4, 0x3C600008}, {0x02C5A208, 0x3C600400},
        {0x0338CDBC, 0x3C600080}, {0x033C9D80, 0x3C600020}, {0x030AA5F4, 0x3CE04000}, {0x034ED614, 0x3C601C20},
        {0x034ED66C, 0x3C601FD0}, {0x034ED55C, 0x3C600060}, {0x034ECED8, 0x3C600600}, {0x034ED1E4, 0x3CC003A0},
        {0x0340F31C, 0x38E000A7}, {0x0340F320, kNop}, {0x0340F324, kNop}, {0x0340F328, kNop}, {0x0340F32C, kNop},
        {0x0340F334, 0x392001FB}, {0x0340F338, kNop}, {0x0340F33C, kNop}, {0x0340F3F4, 0x3C001940}, {0x0340F370, 0x3F402200},
        {0x037C0F30, 0x3B80009A}, {0x02C4136C, 0x39401400}, {0x02C413F0, 0x39401400}, {0x02C43E64, 0x39401400}, {0x02C46340, 0x39401400},
    };
    for (const auto& h : kHeaps) word(h.at, h.ins);
    mem_set_ram_mappings(0xA0000000, 0xE0000000);
    logf("tweaks: the game gets more memory");
}

constexpr uint32_t kMasterFlags = 0x1F9;
std::atomic<uint32_t> g_master_at{0};
uint32_t g_master_made = 0;

bool on_master_flags(PPCContext& ctx) {
    g_master_made = (uint32_t)g_now.master_flags;
    ctx.r[0] = (ctx.r[9] & ~kMasterFlags) | g_master_made;
    g_master_at = ctx.r[30] + 0x14;
    return false;
}

void set_options(const Tweaks& t) {
    const bool sight = t.far_sight;
    word(0x03857F58, sight ? kNop : 0);
    site(0x03857F5C, sight ? on_actor_sight : nullptr);
    word(0x03137ECC, sight ? kNop : 0);
    site(0x03137ED0, sight ? on_object_sight : nullptr);
    site(0x0313A60C, sight ? on_object_fade : nullptr);
    site(0x0313A678, sight ? on_object_fade : nullptr);
    site(0x033CB550, sight ? on_tree_sight : nullptr);
    number(0x1030A774, t.grass, sight);
    site(0x0386CFE8, t.fov != 1 ? on_view_angle : nullptr);
    site(0x024ACBF4, t.wear != 1 ? on_wear : nullptr);
    word(0x029E949C, t.amiibo ? 0x7D7D5B78 : 0);
    word(0x02EB6758, t.arrows ? kNop : 0);
    word(0x02D452A4, t.hearts ? kNop : 0);
    word(0x02D90CC0, t.stamina ? 0xFFA00890 : 0);
    word(0x02E9F2C0, t.stamps ? 0x3800270F : 0);
    for (uint32_t at : {0x024A0164u, 0x024A019Cu}) site(at, t.arrow_speed != 1 ? on_draw_speed : nullptr);
    word(0x02D741C8, t.urbosa ? 0x2C0B0000 : 0);
    word(0x02CE0328, t.revali ? kNop : 0);
    word(0x02D74498, t.daruk ? kNop : 0);
    word(0x02D91DBC, t.mipha ? 0xEC0D0332 : 0);
    word(0x020957DC, t.cycle_energy ? 0xFD800090 : 0);
    word(0x02A32A30, t.cycle_everywhere ? 0x38600001 : 0);
    if (const uint32_t at = g_master_at; at && (rd32(at) & kMasterFlags) == g_master_made) {
        wr32(at, (rd32(at) & ~kMasterFlags) | (uint32_t)t.master_flags);
        g_master_made = (uint32_t)t.master_flags;
    }
    word(0x02AF94FC, t.master_damage_all ? kNop : 0);
    site(0x029FFB3C, t.no_spawn ? on_random_spawn : nullptr);
}
}

void tweaks_start(const Tweaks& t) {
    g_now = t;
    set_shape(t);
    set_any_rate();
    for (uint32_t at : {0x03041118u, 0x03041174u, 0x03040A1Cu}) site(at, on_title_version);
    site(0x031696C4, on_master_flags);
    if (t.more_memory) set_more_memory();
    set_options(t);
    g_started = true;
}

void tweaks_change(const Tweaks& t) {
    if (!g_started || t == g_now) return;
    Tweaks next = t;
    next.more_memory = g_now.more_memory;
    const bool shape = next.scene_w != g_now.scene_w || next.scene_h != g_now.scene_h || next.hud != g_now.hud;
    g_now = next;
    if (shape) set_shape(next);
    set_options(next);
}
