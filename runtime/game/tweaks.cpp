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

extern std::atomic<int32_t> g_sheikahHurry;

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

constexpr float kTicksPerSecond = 62156250, kSlowest = 10, kPause = kTicksPerSecond / 4;
constexpr int kFrames = 8;

struct Pace {
    float fps30 = 60, times1 = 2, times_half = 1;
    float over30 = 15, over1_5 = 0.75f, over1 = 0.5f;
    float waited = 0;
    int counts = 1;
    uint32_t frame = 0;
} g_pace;
double g_clock30 = 0;
float g_recent[kFrames];
int g_recent_at = 0;
float g_owed = 0;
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
    g_pace.waited = std::min(g_pace.waited + g_pace.over1, 1.5f);
    g_pace.counts = g_pace.waited > 0.99f;
    if (g_pace.counts) g_pace.waited -= 1;
    g_pace.frame++;
}

void add_frame(float ticks) {
    if (ticks > kPause) {
        float sorted[kFrames];
        std::copy(std::begin(g_recent), std::end(g_recent), sorted);
        std::nth_element(std::begin(sorted), sorted + kFrames / 2, std::end(sorted));
        ticks = sorted[kFrames / 2];
    }
    g_recent[g_recent_at] = ticks;
    g_recent_at = (g_recent_at + 1) % kFrames;
}

float frame_ticks() {
    constexpr float kMostOwed = kTicksPerSecond / 4, kMostPaid = 0.25f;
    float sorted[kFrames], sum = 0, last = 0;
    std::copy(std::begin(g_recent), std::end(g_recent), sorted);
    std::sort(std::begin(sorted), std::end(sorted));
    const float cut = std::max(sorted[kFrames - 1] - sorted[kFrames - 2] * 2, 0.0f);
    sorted[kFrames - 1] -= cut;
    for (float t : sorted) sum += t;
    for (int i = 1; i <= 3; i++) last = std::max(last, g_recent[(g_recent_at + kFrames - i) % kFrames]);
    const float calm = std::min(sum / kFrames, last * 1.5f);
    g_owed = std::min(g_owed + sum / kFrames - calm + cut / kFrames, kMostOwed);
    const float paid = calm * std::min(g_owed / kMostOwed, kMostPaid);
    g_owed -= paid;
    return calm + paid;
}

bool hurry_now() {
    constexpr int kLoadingScreen = 78, kShown = 2, kPatience = 900;
    static int spent = 0;
    const uint32_t s = guest::screen(kLoadingScreen);
    const bool covered = guest::is_heap(s) && rd8(s + 0x96) == kShown;
    spent = covered ? spent + 1 : 0;
    if (g_now.quick_travel && std::string_view(guest::event_name()).starts_with("Demo005_")) return true;
    return covered && spent < kPatience;
}

bool on_frame(PPCContext& ctx) {
    g_clock30 += g_pace.over1;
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
    constexpr int kHurriedFrames = 240;
    const bool hurry = hurry_now();
    g_sheikahHurry = hurry ? kHurriedFrames : 0;
    if (hurry) {
        add_frame(kTicksPerSecond / std::max(g_now.fps, 30));
        set_pace(30);
        return false;
    }
    if (g_scene_limit != 0) {
        const float whole = kTicksPerSecond / g_scene_limit;
        hle_call("coreinit", "OSSleepTicks", {0, (uint32_t)std::max(0.0f, whole - ticks)});
        add_frame(std::max(whole, ticks));
        const float passed = frame_ticks();
        set_pace(passed > whole * 1.05f ? kTicksPerSecond / passed : g_scene_limit);
        return false;
    }
    if (ticks <= 0) return false;
    add_frame(ticks);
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

template <int R, int Thousandths> bool load_share(PPCContext& ctx) {
    set(ctx, R, 1 - std::pow(1 - Thousandths / 1000.0f, g_pace.over1));
    return false;
}

float share_now(float share) { return 1 - std::pow(1 - std::clamp(share, 0.0f, 1.0f), g_pace.over1); }

template <int R, int At, int Offset = 0> bool read_step(PPCContext& ctx) {
    set(ctx, R, rdf32(ctx.r[At] + Offset) * g_pace.over1);
    return false;
}

template <int R, int At, int Offset = 0> bool read_share(PPCContext& ctx) {
    set(ctx, R, share_now(rdf32(ctx.r[At] + Offset)));
    return false;
}

template <int R, int At, int Offset> bool read_odds(PPCContext& ctx) {
    ctx.r[R] = std::max(1, (int)std::lround(rd32(ctx.r[At] + Offset) * g_pace.times1));
    return false;
}

template <int R, int A, int B> bool share_of(PPCContext& ctx) {
    set(ctx, R, share_now(get(ctx, A) * get(ctx, B)));
    return false;
}

template <int R, int A, int B> bool multiply_step(PPCContext& ctx) {
    set(ctx, R, get(ctx, A) * get(ctx, B) * g_pace.over1);
    return false;
}

template <int R, int A, int B> bool times_rate(PPCContext& ctx) {
    set(ctx, R, get(ctx, A) * get(ctx, B) * g_pace.times1);
    return false;
}

template <int R, int From, int Factor> bool grow_step(PPCContext& ctx) {
    set(ctx, R, get(ctx, From) * std::pow(get(ctx, Factor), g_pace.over1));
    return false;
}

template <int R, int From, int Step> bool add_step(PPCContext& ctx) {
    set(ctx, R, get(ctx, From) + get(ctx, Step) * g_pace.over1);
    return false;
}

template <int R, int From, int Step> bool take_step(PPCContext& ctx) {
    set(ctx, R, get(ctx, From) - get(ctx, Step) * g_pace.over1);
    return false;
}

template <int R, int Top, int Bottom> bool divide_step(PPCContext& ctx) {
    set(ctx, R, get(ctx, Top) / get(ctx, Bottom) * g_pace.over1);
    return false;
}

template <int R, int From, int By> bool count(PPCContext& ctx) {
    ctx.r[R] = ctx.r[From] + By * g_pace.counts;
    return false;
}

template <int R, int From> bool count_down(PPCContext& ctx) {
    ctx.r[R] = ctx.r[From] - g_pace.counts;
    ctx.cmp_s(0, (int32_t)ctx.r[R], 0);
    return false;
}

template <int R, int From> bool count_float(PPCContext& ctx) {
    set(ctx, R, get(ctx, From) - g_pace.counts);
    return false;
}

template <int R, int From, int Step> bool take_to_zero(PPCContext& ctx) {
    set(ctx, R, std::max(0.0f, get(ctx, From) - get(ctx, Step) * g_pace.over1));
    return false;
}

template <int R, int At, int Offset> bool store_count(PPCContext& ctx) {
    if (g_pace.counts) wr32(ctx.r[At] + Offset, ctx.r[R]);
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

bool on_surf_leap(PPCContext& ctx) {
    static uint32_t rising = 0;
    static float ticks = 0;
    const uint32_t board = ctx.r[30];
    ctx.r[4] = ctx.r[1] + 0xE8;
    if (rdf32(board + 0x4C) <= 0) {
        if (rising == board) rising = 0;
        return false;
    }
    if (rising != board) { rising = board; ticks = 0; }
    ticks += g_pace.over1;
    if (ticks < 0.99f) wr32(board + 0x5C, rd32(board + 0x5C) & ~6u);
    return false;
}

template <int R, int From> bool on_glide_brake(PPCContext& ctx) {
    set(ctx, R, rdf32(ctx.r[From]) * g_pace.over1);
    return false;
}

bool on_scope_sides(PPCContext& ctx) {
    constexpr float kSides = 160, kWide = 9 / 16.0f;
    const float tall = g_now.scene_w > 0 ? (float)g_now.scene_h / g_now.scene_w : kWide;
    const bool scope = rd8(ctx.r[28] + 0xC1C) == 2;
    set(ctx, 29, scope ? std::clamp(kSides - 800 * (tall - kWide), 1.0f, kSides) : kSides);
    return false;
}

bool on_scope_heading(PPCContext& ctx) {
    const uint32_t eye = ctx.r[28] + 0x550, aim = ctx.r[28] + 0x55C;
    const float x = rdf32(eye), z = rdf32(eye + 8), rounded = rdf32(ctx.r[1] + 0x10), kept = rdf32(ctx.r[30] + 0x130);
    const float away = std::hypot(rdf32(aim) - x, rdf32(aim + 8) - z), far = std::max(std::fabs(x), std::fabs(z));
    const float grain = std::nextafter(far, 1e9f) - far;
    const float apart = std::fabs(std::remainder(kept - rounded, 360.0f));
    set(ctx, 9, away > 0 && apart < 1.5f * grain / away * 57.29578f ? kept : rounded);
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

bool on_reach_speed(PPCContext& ctx) {
    constexpr uint32_t kOwnSteps[] = {0x023BF5E4, 0x028CB228, 0x03349904, 0x0218430C};
    uint32_t caller = rd32(rd32(ctx.r[1]) + 4);
    if (caller == 0x0344B19C || caller == 0x0344B1BC) caller = rd32(rd32(rd32(ctx.r[1])) + 4);
    const bool own = std::find(std::begin(kOwnSteps), std::end(kOwnSteps), caller) != std::end(kOwnSteps);
    set(ctx, 25, own ? 30 / get(ctx, 1) : get(ctx, 27) / get(ctx, 13));
    return false;
}

bool on_turn_angle(PPCContext& ctx) {
    constexpr uint32_t kNearlyOne = 0x3F7FFCB9, kBarelyOver = 0x3F8001A3;
    const uint32_t turn = ctx.r[3], whole = rd32(turn + 12) & 0x7FFFFFFF;
    if (whole < kNearlyOne || whole > kBarelyOver) {
        ctx.r[0] = ctx.lr;
        return false;
    }
    const float angle = 2 * std::hypot(rdf32(turn), rdf32(turn + 4), rdf32(turn + 8));
    set(ctx, 1, angle);
    set(ctx, 0, angle);
    ctx.r[3] = ctx.r[4] = std::bit_cast<uint32_t>(angle);
    return true;
}

template <int R> bool on_per_frame(PPCContext& ctx) {
    set(ctx, R, get(ctx, 1) * g_pace.over1);
    return false;
}

bool on_beast_turn(PPCContext& ctx) { set(ctx, 26, get(ctx, 10) - get(ctx, 27)); return false; }
bool on_beast_turn_limit(PPCContext& ctx) { set(ctx, 27, get(ctx, 25)); return false; }
bool on_sail_push(PPCContext& ctx) { set(ctx, 13, get(ctx, 12) * get(ctx, 28) * g_pace.over1); return false; }
bool on_sail_turn(PPCContext& ctx) { set(ctx, 9, get(ctx, 9) + get(ctx, 1) * g_pace.over1); return false; }
bool on_throw_lead(PPCContext& ctx) { set(ctx, 13, g_pace.times1); return false; }
bool on_throw_touch(PPCContext& ctx) { set(ctx, 1, std::pow(0.5f, g_pace.times1)); return false; }
bool on_rain_path(PPCContext& ctx) {
    const uint32_t at = ctx.r[28] + 0x60;
    const float before = rdf32(at);
    wrf32(at, before + (get(ctx, 9) - before) * g_pace.over1);
    return false;
}
bool on_device_brake(PPCContext& ctx) {
    set(ctx, 12, (get(ctx, 13) >= 0 ? get(ctx, 12) : get(ctx, 6)) * g_pace.over1);
    return false;
}
bool on_dragon_speed(PPCContext& ctx) {
    set(ctx, 6, get(ctx, 13) * share_now(get(ctx, 31)) + get(ctx, 8));
    return false;
}

thread_local uint32_t t_gust = 0;

void scale_gust(uint32_t object, float by) {
    for (uint32_t at = object + 0xA0; at < object + 0xAC; at += 4) wrf32(at, rdf32(at) * by);
}

bool on_gust_fade(PPCContext& ctx) {
    const float fade = std::pow(get(ctx, 0), g_pace.over1);
    set(ctx, 0, fade);
    set(ctx, 10, get(ctx, 10) * fade);
    return false;
}

bool on_gust_compare(PPCContext& ctx) {
    t_gust = ctx.r[29];
    scale_gust(t_gust, g_pace.times1);
    set(ctx, 7, rdf32(ctx.r[29] + 0xE4));
    return false;
}

bool on_gust_compared(PPCContext& ctx) {
    if (t_gust == ctx.r[29]) scale_gust(t_gust, g_pace.over1);
    t_gust = 0;
    set(ctx, 12, rdf32(ctx.r[1] + 0x1C));
    return false;
}

bool on_magnet_pull(PPCContext& ctx) {
    set(ctx, 28, get(ctx, 28) * g_pace.over1);
    ctx.r[10] = rd8(ctx.r[1] + 8);
    return false;
}

bool on_stored_hits(PPCContext& ctx) {
    ctx.r[0] = std::clamp((int)std::lround(4 * g_pace.times1) - 1, 0, 255);
    return false;
}

bool on_held_rope(PPCContext& ctx) {
    ctx.r[4] = ctx.r[1] + 0x5C;
    for (uint32_t i = 0; i < 12; i += 4) {
        const float old = rdf32(ctx.r[1] + 0xC8 + i);
        wrf32(ctx.r[4] + i, old + (rdf32(ctx.r[4] + i) - old) * g_pace.over1);
    }
    return false;
}

bool on_bird_bank(PPCContext& ctx) {
    const float same = std::clamp(get(ctx, 26) * get(ctx, 6) + get(ctx, 10), -1.0f, 1.0f);
    set(ctx, 1, std::cos(std::min(3.14159265f, std::acos(same) * g_pace.times1)));
    return false;
}

bool on_fish_turn(PPCContext& ctx) {
    static constexpr uint32_t kCallers[] = {0x02230364, 0x022304A4, 0x022C2918, 0x02466970, 0x024669EC, 0x02466A44};
    if (std::find(std::begin(kCallers), std::end(kCallers), ctx.lr) != std::end(kCallers)) {
        set(ctx, 1, share_now(get(ctx, 1)));
        set(ctx, 2, get(ctx, 2) * g_pace.over1);
        set(ctx, 3, get(ctx, 3) * g_pace.over1);
    }
    wr32(ctx.r[1] - 0x108, ctx.r[1]);
    ctx.r[1] -= 0x108;
    return false;
}

bool on_drop_wait(PPCContext& ctx) {
    ctx.r[0] = ctx.r[12] - ctx.r[4];
    ctx.cmp_s(0, g_pace.counts ? (int32_t)ctx.r[0] : 1, 0);
    return false;
}

bool on_eye_blink(PPCContext& ctx) { set(ctx, 9, g_pace.over1 / 60); return false; }
bool on_rain_brake(PPCContext& ctx) { set(ctx, 11, get(ctx, 9) * get(ctx, 10) * g_pace.over1); return false; }
bool on_horse_pitch(PPCContext& ctx) {
    set(ctx, 1, get(ctx, 13) + get(ctx, 7) * (1 - std::pow(1 - get(ctx, 31), g_pace.over1)));
    return false;
}

bool on_stick_circle(PPCContext& ctx) {
    ctx.r[31] = g_pace.counts ? ctx.r[0] & ctx.r[25] : (int32_t)rd32(ctx.r[30] + 0x19C0) < 0 ? 0xFFFFFFFF : 0;
    return false;
}

bool on_limp_wait(PPCContext& ctx) {
    ctx.r[9] -= g_pace.counts;
    ctx.cr0((int32_t)ctx.r[9]);
    return false;
}

bool on_crank_speed(PPCContext& ctx) {
    struct Turn { std::array<float, 3> speed; uint32_t seen; };
    static std::mutex mutex;
    static std::unordered_map<uint32_t, Turn> turns;
    const uint32_t speed = ctx.r[1] + 8, now = g_pace.frame;
    const float share = std::min(g_pace.over1, 1.0f);
    std::lock_guard lock(mutex);
    if (turns.size() > 256) turns.clear();
    const auto [turn, fresh] = turns.try_emplace(ctx.r[28]);
    Turn& t = turn->second;
    const bool again = !fresh && now - t.seen < 4;
    for (int i = 0; i < 3; i++) {
        const float read = rdf32(speed + i * 4);
        t.speed[i] = again ? t.speed[i] + (read - t.speed[i]) * share : read;
        wrf32(speed + i * 4, t.speed[i]);
    }
    t.seen = now;
    set(ctx, 0, rdf32(ctx.r[28] + 0x3C));
    return false;
}

bool on_fork_flight(PPCContext& ctx) { set(ctx, 0, rdf32(ctx.r[31] + 0x34) * g_pace.over1); return false; }
bool on_leaf_waits(PPCContext& ctx) { set(ctx, 13, get(ctx, 13) + g_pace.over1); return false; }
bool on_leaf_rest(PPCContext& ctx) { set(ctx, 0, get(ctx, 12) + g_pace.over1); return false; }
bool on_cycle(PPCContext& ctx) { set(ctx, 0, rdf32(ctx.r[9] + 0x36B4) / g_pace.times1); return false; }
bool on_ragdoll(PPCContext& ctx) { set(ctx, 12, 0.03333334f); return false; }
bool on_water_drag(PPCContext& ctx) {
    const float per_tick = get(ctx, 1), ticks = 1 / std::max(get(ctx, 2), 1e-3f);
    if (per_tick > 0 && per_tick < 1) set(ctx, 1, 1 - std::pow(1 - per_tick, ticks));
    return false;
}

bool on_current(PPCContext& ctx) {
    constexpr uint32_t kPhysicsTime = 0x1047C3D8;
    const float ticks = rdf32(rd32(kPhysicsTime) + 0x4C);
    set(ctx, 12, get(ctx, 10) * get(ctx, 30) / (ticks > 1e-3f ? ticks : 1));
    return false;
}

thread_local float t_hinge_spin = 0;

struct HingeBase { bool stepped = false; float speeds[2][3] = {}; };
std::mutex g_hinge_lock;
std::unordered_map<uint32_t, HingeBase> g_hinge_bases;

void note_hinge_bases() {
    std::lock_guard lk(g_hinge_lock);
    std::erase_if(g_hinge_bases, [](const auto& base) { return base.second.stepped; });
    for (auto& [body, base] : g_hinge_bases) {
        const uint32_t entity = rd32(body + 0x70);
        if (!entity) continue;
        base.stepped = true;
        for (int i = 0; i < 6; i++) base.speeds[i / 3][i % 3] = rdf32(entity + 0x1B0 + i / 3 * 0x10 + i % 3 * 4);
    }
}

template <uint32_t Read, bool Spin> bool on_hinge_speed(PPCContext& ctx) {
    const uint32_t speed = ctx.r[1] + 0x5C;
    ctx.r[4] = speed;
    const float part = std::min(g_pace.over1, 1.0f);
    if (part == 1) return false;
    float wanted[3], gained[3] = {}, apart = 0, size = 0;
    for (int i = 0; i < 3; i++) wanted[i] = rdf32(speed + i * 4);
    {
        std::lock_guard lk(g_hinge_lock);
        const uint32_t body = rd32(ctx.r[29] + 0x14);
        if (const auto base = g_hinge_bases.find(body); base != g_hinge_bases.end() && base->second.stepped)
            for (int i = 0; i < 3; i++) gained[i] = wanted[i] - base->second.speeds[Spin][i];
        if (!Spin) g_hinge_bases[body] = {};
    }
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
        wrf32(speed + i * 4, pushed ? wanted[i] : now + gained[i] + (wanted[i] - gained[i] - now) * part);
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
float g_carry_time = 1;
std::unordered_map<uint32_t, double> g_launches;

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
    const bool launched = in_air && gravity < 0 && speed > 1 && speed - rdf32(input + 0xA4) > 1;
    if (!in_air || launched) g_leaps.erase(body);
    if (launched && missing > 0) g_carry_time = 0;
    if ((launched || rd8(input + 8)) && missing > 0) g_launches[self] = g_clock30;
    const float share = in_air ? missing / 2 + step - leap_start(body) : 0;
    if (share != 0 && gravity < 0 && (change < 0 || launched))
        g_falls[body] = {speed, -(launched ? gravity : std::max(change, gravity)) * share};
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
        if (std::fabs(now - raised) < 1e-3f || (g_carry_time < 0.034f && f.speed > 1 && left > 0.5f && left < 1)) wrf32(at, f.speed);
        else if (raised * f.speed > 0 && left >= 0 && left <= 1) wrf32(at, f.speed * left);
    }
    g_falls.clear();
    g_carry_time += g_last_step;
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

void keep_slow_things(uint32_t world) {
    struct Share { float given, made; };
    static std::mutex mutex;
    static std::unordered_map<uint32_t, std::array<Share, 4>> worlds;
    std::lock_guard lock(mutex);
    std::array<Share, 4>& shares = worlds[world];
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t at = world + 0x29C + i * 0x20;
        const float now = rdf32(at);
        if (now != shares[i].made) shares[i].given = now;
        if (!(shares[i].given > 0.5f && shares[i].given < 1)) continue;
        shares[i].made = std::pow(shares[i].given, std::clamp(g_pace.over1, 0.01f, 30 / kSlowest));
        wrf32(at, shares[i].made);
    }
}

bool on_world_rest(PPCContext& ctx) {
    const uint32_t world = ctx.r[5];
    keep_slow_things(world);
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

constexpr uint32_t kSoftBounce = 0x1040A320;

bool on_world_step(PPCContext& ctx) {
    set(ctx, 1, rdf32(ctx.r[31] + 0x44));
    std::lock_guard lk(g_fall_lock);
    count_rest(ctx.r[31], rdf32(ctx.r[31] + 0x44));
    wrf32(kSoftBounce, rdf32(ctx.r[31] + 0x44) < 0.0325f ? 0 : 0.3f);
    add_falls();
    return false;
}

bool on_world_stepped(PPCContext& ctx) {
    ctx.r[5] = rd8(ctx.r[31] + 0x40);
    std::lock_guard lk(g_fall_lock);
    take_falls();
    g_last_step = rdf32(ctx.r[31] + 0x44);
    g_world_steps++;
    note_hinge_bases();
    return false;
}

template <int Self, bool Stepped> bool on_support(PPCContext& ctx) {
    std::lock_guard lk(g_fall_lock);
    if (const auto l = g_launches.find(ctx.r[Self]); l != g_launches.end()) {
        if (g_clock30 - l->second + (Stepped ? g_pace.over1 : 0) < 0.98) ctx.r[3] = 0;
        else if (!Stepped) g_launches.erase(l);
    }
    ctx.cmp_s(0, (int32_t)ctx.r[3], 0);
    return false;
}

struct Climb { uint32_t body = 0; double at = 0; std::array<float, 3> from{}, step{}; float owed = 0; } g_climb;

bool on_climb_target(PPCContext& ctx) {
    constexpr uint32_t kStep = 0x34, kPlace = 0x120;
    constexpr float kReached = 0.967f;
    const uint32_t climb = ctx.r[31], body = rd32(climb + 0xC), entity = body ? rd32(body + 0x70) : 0;
    ctx.r[3] = climb + 0x70;
    if (!entity || g_pace.over1 > 0.97f) return false;
    std::array<float, 3> place, step;
    for (int i = 0; i < 3; i++) {
        place[i] = rdf32(entity + kPlace + i * 4);
        step[i] = rdf32(climb + kStep + i * 4);
    }
    const auto dot = [](const auto& a, const auto& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const float before = dot(g_climb.step, g_climb.step);
    if (body == g_climb.body && g_clock30 - g_climb.at < 3 && before > 1e-8f) {
        const std::array<float, 3> moved = {place[0] - g_climb.from[0], place[1] - g_climb.from[1], place[2] - g_climb.from[2]};
        g_climb.owed = std::clamp(g_climb.owed + kReached - dot(moved, g_climb.step) / before, -1.0f, 1.0f);
    }
    g_climb = {body, g_clock30, place, step, g_climb.owed};
    for (int i = 0; i < 3; i++) wrf32(climb + kStep + i * 4, step[i] * (1 + g_climb.owed / 2));
    return false;
}

bool on_balloon(PPCContext& ctx) {
    struct Seen { double at = -9; float height = 0, error = 0; };
    static std::mutex mutex;
    static std::unordered_map<uint32_t, Seen> all;
    std::lock_guard lock(mutex);
    if (all.size() > 256) all.clear();
    Seen& seen = all[ctx.r[30]];
    const float height = get(ctx, 31), speed = get(ctx, 25), frame = g_pace.over1, passed = (float)(g_clock30 - seen.at);
    if (passed > 0.5f * frame && passed < 3) {
        const float error = (height - seen.height) * 30 / passed - speed;
        if (std::abs(error) < 3) seen.error += (error / frame - seen.error) * std::min(passed / 4, 1.0f);
    } else {
        seen.error = 0;
    }
    seen = {g_clock30, height, seen.error};
    if (frame < 0.97f) set(ctx, 25, speed - seen.error * (1 - frame));
    return false;
}

template <int Reg, int From, uint32_t Off, bool Word> bool on_balloon_at(PPCContext& ctx) {
    if (Word) ctx.r[Reg] = rd32(ctx.r[From] + Off);
    else set(ctx, Reg, rdf32(ctx.r[From] + Off));
    return on_balloon(ctx);
}

struct Drop { uint32_t at; float moves[3], after[3]; };
thread_local Drop t_drop;

float wide(uint16_t half) { return std::bit_cast<float>((uint32_t)half << 16); }

void drop_more(PPCContext& ctx) {
    constexpr double whole = 1 / 30.0;
    const uint32_t body = ctx.r[18], kind = rd8(body + 8), speed = body + 0xD0;
    const double step = rdf32(ctx.r[25] + 8), part = step / whole;
    t_drop.at = 0;
    if (kind == 4 || kind == 7 || step <= 0 || step == (float)whole || part > 4) return;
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
bool on_mark_view_angle(PPCContext& ctx) { set(ctx, 3, rdf32(ctx.r[30] + 0x68) * g_now.fov); return false; }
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
constexpr float kMapWide = 1500;
constexpr uint32_t kMapView = 0x1052BC4C;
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
    case Pane::RightSide: scale(width, narrow); if (edges) add(x, g_shape.side); break;
    case Pane::PushRight: add(x, g_shape.side); break;
    case Pane::PushFar: add(x, g_shape.far); break;
    case Pane::Widen: scale(width, g_shape.wide); break;
    case Pane::WidenSize: scale(size, g_shape.wide); break;
    case Pane::Taller: scale(height, g_shape.wide); break;
    case Pane::Map: scale(width, narrow); break;
    }
}

void place_map() {
    const float half = !g_map_small && g_shape.hud ? 640 * g_shape.wide : 640;
    if (rdf32(kMapView)) wrf32(kMapView, 2 * half);
    number(0x10219A74, half + 100);
    number(0x10219A78, !g_map_small && g_shape.ratio < 1.77f ? 335 : 460);
    number(0x10221740, half);
    number(0x10221750, 150 - half);
    number(0x10221754, half - 150);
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
    const uint32_t to = ctx.r[7] + ctx.r[29];
    if (v == kMapWide && to == pane + kPaneParts[3] && g_shape.hud) {
        char name[kNameLength + 1];
        copy_name(name, pane + 0x80, 0);
        for (const char* wide : {"N_Cut_00", "N_Cut_01", "N_Capture_00", "P_MapCapture_00", "N_IconArea_00", "W_Shadow_00"})
            if (!strcmp(name, wide)) set(ctx, 1, v *= g_shape.wide);
    }
    wrf32(to, v);
    return false;
}

bool on_map_place(PPCContext& ctx) {
    ctx.cmp_s(0, (int32_t)ctx.r[3], 0);
    g_map_small = ctx.r[31] == 0;
    place_map();
    return false;
}

constexpr uint32_t kFollowPane = 0x04000000;

bool on_pane_view(PPCContext& ctx) {
    const bool loose = !strncmp((const char*)g_mem + rd32(ctx.r[31] + 0x18), "P_IconSeekMainR_01", 28);
    wr32(ctx.r[4] + 0x10, ctx.r[0] | (loose ? kFollowPane : 0));
    if (!g_part_weather) return false;
    std::lock_guard lock(g_placed_lock);
    const uint32_t at = ctx.r[4] + 8;
    auto& [own, made] = g_strips[at];
    own = made = rdf32(at);
    if (g_shape.hud) wrf32(at, made = g_shape.narrow);
    return false;
}

bool on_flat_effects(PPCContext& ctx) {
    const uint32_t view = ctx.r[31] = ctx.r[4], shown = view + 0x80;
    if (g_shape.hud && rdf32(view + 0x40) == 2.0f / 1280 && rdf32(view + 0x54) == 2.0f / 720 && rdf32(shown) == 2.0f / 1280) scale(shown, g_shape.narrow);
    return false;
}

bool on_flat_emitter(PPCContext& ctx) {
    ctx.r[9] = rd32(ctx.r[31] + 0x2C);
    const uint32_t at = ctx.r[4] + 0x40;
    if (g_shape.hud && rdf32(at + 0x2C) == -1000 && std::fabs(rdf32(at + 0xC)) <= 700 && std::fabs(rdf32(at + 0x1C)) <= 400) scale(at + 0xC, g_shape.wide);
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
    site(0x03B66EA0, on_flat_effects);
    site(0x03B6BA2C, on_flat_emitter);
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
    site(0x02CB82BC, on_glide_brake<0, 10>);
    site(0x02CB82F4, on_glide_brake<8, 5>);
    site(0x02CB8474, on_glide_brake<0, 8>);
    site(0x02CB84B8, on_glide_brake<7, 10>);
    site(0x03361F68, on_surf_leap);
    site(0x02B92A50, on_scope_heading);
    for (uint32_t at : {0x03402220u, 0x034022A4u, 0x03402318u, 0x03402398u}) site(at, on_scope_sides);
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
    site(0x0348BA3C, on_reach_speed);
    site(0x03F96270, on_turn_angle);
    site(0x026EF3B0, on_per_frame<31>);
    site(0x02204A8C, on_fork_flight);
    site(0x022CA334, on_leaf_waits);
    site(0x0222C664, on_beast_turn);
    site(0x0222C6C8, on_beast_turn_limit);
    site(0x02161688, on_sail_push);
    for (uint32_t at : {0x021616B0u, 0x021616E8u, 0x0216173Cu}) site(at, on_sail_turn);
    site(0x02B15BF4, on_throw_lead);
    site(0x02425FB8, on_throw_touch);
    site(0x02916D0C, on_crank_speed);
    site(0x0256278C, load_step<13, 300>);
    site(0x0256274C, load_step<11, 10>);
    site(0x0212EAEC, read_step<10, 6>);
    site(0x0212EBDC, read_step<13, 11>);
    site(0x0212ECB4, read_step<13, 10>);
    site(0x0344D7B8, load_decay<13, 950>);
    site(0x02124F88, count<12, 12, -1>);
    site(0x02124FA0, count<12, 12, -1>);
    site(0x021242A0, read_step<0, 8>);
    site(0x0212431C, on_rain_path);
    site(0x021250DC, load_share<0, 330>);
    site(0x02125138, load_share<8, 100>);
    site(0x0212A008, load_decay<0, 980>);
    site(0x0212A218, load_decay<7, 900>);
    site(0x02129F44, on_device_brake);
    site(0x0212A1C8, count<10, 10, 1>);
    site(0x023BF468, divide_step<2, 1, 7>);
    site(0x023BF4AC, divide_step<2, 1, 13>);
    site(0x023BF4FC, on_rain_brake);
    site(0x023BF51C, load_share<0, 330>);
    site(0x028CE308, load_share<6, 100>);
    site(0x02724614, load_share<7, 100>);
    site(0x02963AC8, load_share<13, 100>);
    site(0x020797F8, read_step<12, 6>);
    site(0x02378160, load_share<0, 100>);
    site(0x023793C4, load_share<12, 100>);
    site(0x029000F4, load<13, &Pace::over1>);
    site(0x02B2361C, load_share<10, 50>);
    site(0x02B236D4, on_eye_blink);
    site(0x02B2385C, load_step<28, 10>);
    site(0x026EDABC, take_step<10, 10, 30>);
    site(0x026F084C, take_to_zero<0, 8, 29>);
    site(0x026F2324, add_step<8, 10, 12>);
    site(0x020BC4E8, read_step<7, 10>);
    site(0x028F3A08, add_step<6, 6, 30>);
    site(0x028F3B1C, add_step<6, 6, 30>);
    site(0x0207C4FC, load_decay<0, 950>);
    site(0x0277C938, take_step<7, 7, 8>);
    site(0x02409E7C, load_share<10, 200>);
    site(0x0240A078, load_step<12, 10>);
    site(0x02057DFC, load_share<12, 400>);
    site(0x02058304, load_share<9, 100>);
    site(0x0205DD28, load_share<0, 700>);
    site(0x02A0E128, load<13, &Pace::over1>);
    site(0x0296ADB4, take_to_zero<12, 11, 30>);
    site(0x023B15C4, add_step<7, 7, 30>);
    site(0x021CE5C4, add_step<12, 12, 31>);
    site(0x0211B2CC, load_share<13, 50>);
    site(0x0211A498, load_share<12, 20>);
    site(0x024974B0, load_share<10, 100>);
    site(0x025486EC, load_share<13, 160>);
    site(0x0257FC10, load_share<10, 10>);
    site(0x02579C00, load_share<0, 50>);
    site(0x0260EADC, load_share<8, 800>);
    site(0x0260EA48, load_share<13, 200>);
    site(0x02D5BA94, on_stick_circle);
    site(0x02D5BCCC, count<0, 9, -1>);
    site(0x02D62380, store_count<8, 30, 0x16AC>);
    site(0x0335495C, load_share<12, 200>);
    site(0x03354974, load_share<12, 50>);
    site(0x0335B690, take_step<10, 12, 31>);
    site(0x0335B6E0, load_step<0, 10>);
    site(0x0335B40C, on_limp_wait);
    site(0x032ECFC4, on_horse_pitch);
    site(0x0334212C, store_count<8, 31, 0x16C>);
    site(0x0266919C, count<11, 11, 1>);
    site(0x024C4298, add_step<0, 0, 13>);
    site(0x024C7950, add_step<8, 8, 0>);
    site(0x02451BA8, add_step<10, 11, 31>);
    site(0x02451C08, add_step<10, 11, 31>);
    site(0x02723E70, read_share<1, 30, 0x84>);
    site(0x02724384, read_share<1, 30, 0x84>);
    site(0x027244F0, read_share<1, 30, 0x84>);
    site(0x028CDB8C, read_share<1, 30, 0xE4>);
    site(0x028CE0A0, read_share<1, 30, 0xE4>);
    site(0x028CE208, read_share<1, 30, 0xE4>);
    site(0x027FBC74, add_step<31, 31, 30>);
    site(0x02577EEC, on_dragon_speed);
    site(0x02577EC8, load_share<1, 10>);
    site(0x02577DB0, load_share<1, 20>);
    site(0x0257883C, add_step<12, 0, 31>);
    site(0x0257FBF0, load_share<1, 10>);
    site(0x0257FAD0, load_share<1, 20>);
    site(0x026411C8, divide_step<2, 0, 11>);
    site(0x028B20EC, add_step<10, 10, 11>);
    site(0x026F1770, grow_step<0, 0, 13>);
    site(0x026F1794, add_step<7, 12, 0>);
    site(0x026F18E0, add_step<6, 6, 9>);
    site(0x026F18D0, grow_step<28, 28, 12>);
    site(0x02938880, read_step<8, 10>);
    site(0x02938AEC, read_step<7, 10>);
    site(0x02938D54, times_rate<0, 11, 12>);
    site(0x02938D64, add_step<0, 6, 10>);
    site(0x02938DB8, add_step<0, 6, 10>);
    site(0x02938F08, times_rate<0, 13, 9>);
    site(0x02938F18, add_step<12, 6, 12>);
    site(0x02938F6C, add_step<12, 6, 12>);
    site(0x029390C8, times_rate<12, 0, 8>);
    site(0x029390D8, add_step<11, 6, 13>);
    site(0x029390F8, add_step<11, 6, 13>);
    site(0x028CCFB0, load_share<1, 160>);
    site(0x028CCFEC, load_share<1, 160>);
    site(0x028D4DF0, load_share<12, 60>);
    site(0x028B4B8C, load_step<31, 200>);
    site(0x028B4C70, load_step<31, 200>);
    site(0x0277C96C, take_step<7, 7, 8>);
    site(0x02A0E144, add_step<12, 12, 13>);
    site(0x026A3B30, load_step<12, -500>);
    site(0x026A3B4C, load_step<0, 500>);
    site(0x028C60F8, load<1, &Pace::over1>);
    site(0x026690BC, count<5, 4, 1>);
    site(0x0256A7AC, count<0, 7, -1>);
    site(0x02576938, count_down<5, 12>);
    site(0x026E3320, count<5, 7, -1>);
    site(0x029032A8, count<11, 11, -1>);
    site(0x0276FF00, count<10, 10, 1>);
    site(0x024C78AC, count<9, 9, -1>);
    site(0x0264DC38, count<0, 7, -1>);
    site(0x029AC2CC, count<12, 12, -1>);
    site(0x02536F98, count<7, 7, 1>);
    site(0x02075390, add_step<0, 0, 13>);
    site(0x032D1F74, multiply_step<24, 7, 8>);
    site(0x024AFFDC, multiply_step<1, 12, 0>);
    site(0x0236B9D4, add_step<9, 9, 10>);
    site(0x031A710C, load_step<1, 50>);
    site(0x0366F068, load_step<9, 200>);
    site(0x0319CC1C, on_gust_fade);
    site(0x0319CC30, on_gust_compare);
    site(0x0319CF78, on_gust_compared);
    site(0x0319B3BC, load_step<12, 10>);
    site(0x0319B4D0, load_step<8, 10>);
    site(0x03193080, load_step<2, 20>);
    site(0x0319D6B0, load_step<0, 15000>);
    site(0x036634FC, read_step<6, 29, 0x154>);
    site(0x03666F90, count_float<12, 12>);
    site(0x0366764C, count_float<7, 9>);
    site(0x03666A34, read_odds<22, 31, 0x378>);
    site(0x03666AA0, read_odds<22, 31, 0x378>);
    site(0x03666FF4, read_odds<24, 31, 0x37C>);
    site(0x03667028, count<9, 9, -1>);
    site(0x0366CE10, load_step<0, 1>);
    site(0x0366D030, divide_step<12, 31, 11>);
    site(0x0366D050, divide_step<12, 31, 11>);
    site(0x0366D0D8, read_step<10, 11, 0x23E4>);
    site(0x0366D0FC, read_step<12, 8, 0x23E4>);
    site(0x0366D118, read_step<13, 12, -0x41A0>);
    site(0x0366D144, read_step<13, 12, -0x41A0>);
    site(0x02B01124, on_magnet_pull);
    site(0x02AF17E0, on_stored_hits);
    site(0x020A33AC, multiply_step<13, 27, 28>);
    site(0x03384EA0, on_held_rope);
    site(0x020B6E18, read_step<0, 27, 0x1C>);
    site(0x0246859C, load_step<10, 9000>);
    site(0x032A7D68, take_step<10, 0, 31>);
    site(0x032A7E6C, take_step<12, 12, 31>);
    site(0x032A7E80, take_step<12, 30, 31>);
    site(0x032A7EBC, take_step<11, 11, 31>);
    site(0x032A7ED0, take_step<11, 30, 31>);
    site(0x032A7EFC, take_step<13, 13, 31>);
    site(0x0222AD14, read_step<25, 12>);
    site(0x0222AD90, read_step<1, 10>);
    site(0x02230C90, read_step<24, 7>);
    site(0x02231074, on_bird_bank);
    site(0x0222DA68, read_step<24, 30, 0xB0>);
    site(0x0222DE44, read_step<27, 10, -0x39C8>);
    site(0x0222DF1C, read_step<1, 10, -0x39C8>);
    site(0x02331160, read_step<24, 12>);
    site(0x0233354C, read_step<24, 30, 0x6C>);
    site(0x037CDB00, on_fish_turn);
    site(0x02244CDC, load_share<1, 100>);
    site(0x02342044, load_decay<1, 950>);
    site(0x0212CDEC, load_share<30, 100>);
    site(0x02169A08, divide_step<11, 30, 13>);
    site(0x0215A494, divide_step<2, 30, 13>);
    site(0x02205AD0, read_share<1, 11>);
    site(0x0208B3D4, count<0, 9, 1>);
    site(0x022BEA10, count<10, 10, 1>);
    site(0x02062BB0, load_step<7, 2500>);
    site(0x02062C3C, load_step<7, 2500>);
    site(0x0201D438, load_share<13, 300>);
    site(0x0201D468, load_share<13, 300>);
    site(0x0201D618, load_share<13, 300>);
    site(0x02060CF4, share_of<7, 31, 13>);
    site(0x02060DE0, share_of<7, 31, 13>);
    site(0x022B2AB4, count<11, 12, 1>);
    site(0x022B2AB8, on_drop_wait);
    site(0x02170498, count_down<12, 12>);
    site(0x020A305C, count<6, 6, -1>);
    site(0x0216A678, count<0, 12, -1>);
    site(0x032BE92C, read_step<24, 9>);
    site(0x0379B484, add_step<13, 13, 12>);
    site(0x0382B640, add_step<12, 12, 13>);
    site(0x037A6590, read_step<1, 10>);
    site(0x0315586C, read_step<0, 10>);
    site(0x032E2D84, read_step<7, 12>);
    site(0x0228B23C, read_step<13, 9>);
    site(0x0228B380, read_step<6, 6>);
    site(0x022AC944, on_leaf_rest);
    site(0x0209FFC0, on_cycle);
    site(0x0333D350, on_ragdoll);
    site(0x034859A8, on_hinge_speed<0x03488BE0, true>);
    site(0x034859C4, on_hinge_speed<0x03488B40, false>);
    site(0x034A8134, on_water_drag);
    site(0x034A81AC, on_water_drag);
    site(0x034A8368, on_current);
    site(0x0344AD78, on_walker_speed);
    site(0x0344D16C, on_support<31, false>);
    site(0x0344E340, on_support<30, true>);
    site(0x033450CC, on_climb_target);
    site(0x02102B28, on_balloon_at<13, 30, 0x58, false>);
    site(0x02102BF8, on_balloon_at<8, 30, 0xC, true>);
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
    site(0x0318FEB8, t.fov != 1 ? on_mark_view_angle : nullptr);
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
