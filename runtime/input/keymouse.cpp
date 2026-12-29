#include "keymouse.h"
#include "actions.h"
#include "core/bridge.h"
#include "game/play.h"
#include "game/play_dev.h"
#include "game/play_guest.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

bool boot_loading_done();

namespace {
using Clock = std::chrono::steady_clock;

constexpr int kCodes = kMouseBase + 32;
constexpr double kDegreesPerCount = 0.022;

struct Key {
    bool down = false;
    uint32_t read = 0, order = 0;
    Clock::time_point until{};
};
Key g_keys[kCodes];
uint32_t g_order = 0;
std::atomic<uint32_t> g_reads{0};

SDL_Window* g_window = nullptr;
bool g_focused = true, g_released = false;
std::atomic<bool> g_grabbed{false};

std::mutex g_mtx;
struct Travelled { float x = 0, y = 0; } g_moved, g_tilted, g_flown;
bool g_tilting = false;
PointerInput g_pointer;
float g_pointer_x = 0, g_pointer_y = 0;
bool g_dragging = false;
std::atomic<int> g_notches{0};

bool valid(int code) { return code >= 0 && code < kCodes; }

void press(int code) {
    if (!valid(code)) return;
    Key& k = g_keys[code];
    k.down = true;
    k.read = g_reads + 2;
    k.order = ++g_order;
    const Settings& s = settings();
    if (code == s.stick_keys[MK_ITEM_NEXT]) ++g_notches;
    if (code == s.stick_keys[MK_ITEM_PREV]) --g_notches;
}
void let_go(int code) { if (valid(code)) g_keys[code].down = false; }

void grab(bool on) {
    if (!g_window || on == g_grabbed) return;
    static const bool shown = [] { const char* h = getenv("SHEIKAH_HIDDEN"); return !h || *h == '-'; }();
    g_grabbed = on;
    if (shown) SDL_SetWindowRelativeMouseMode(g_window, on);
}

void pointer_motion(float x, float y, float dx, float dy) {
    if (g_dragging) {
        g_pointer.held_moved = true;
        g_pointer.dx += dx;
        g_pointer.dy -= dy;
    }
    g_pointer.moved = g_pointer.steer = true;
    g_pointer_x = x;
    g_pointer_y = y;
    g_ui_input_source = 0;
}

void pointer_button(int button, bool down, float x, float y) {
    if (button == SDL_BUTTON_LEFT) {
        g_dragging = down;
        g_pointer.left |= down;
    } else if (button == SDL_BUTTON_RIGHT) g_pointer.right |= down;
    if (!down) return;
    g_pointer.moved = true;
    g_pointer_x = x;
    g_pointer_y = y;
    g_ui_input_source = 0;
}

struct Bow {
    enum { Rest, Drawn, Loose, PutAway } now = Rest;
    uint32_t reads = 0;
    Clock::time_point since{};
    bool trigger = false;
    void go(decltype(now) next) { now = next; reads = g_reads; since = Clock::now(); }
    bool after(int ms, uint32_t frames) const { return g_reads - reads >= frames && Clock::now() - since > std::chrono::milliseconds(ms); }
} g_bow;

struct Picker {
    bool on = false;
    int button = PB_RIGHT, queue = 0, rest = 0;
    double since = 0;
} g_picker;

void picker_tick(PadState& pad, bool play) {
    Picker& p = g_picker;
    const int turned = g_notches.exchange(0);
    if (!play) { p = {}; return; }
    if (turned && !p.on) {
        p.on = true;
        p.button = pad.hold & pad_button_bit(PB_ZR) ? PB_LEFT : PB_RIGHT;
        p.queue = p.rest = 0;
        p.since = play_clock();
    }
    if (!p.on) return;
    p.queue = std::clamp(p.queue + turned, -12, 12);
    pad.hold |= pad_button_bit(p.button);
    const double waited = play_clock() - p.since;
    if (!quick_choosing()) {
        if (waited > 0.8) p = {};
        return;
    }
    if (p.rest > 0) {
        if (p.rest-- > 2) pad.rx = p.queue < 0 ? -1.0f : 1.0f;
        else if (!p.rest) p.queue += p.queue < 0 ? 1 : -1;
        return;
    }
    if (p.queue) {
        pad.rx = p.queue < 0 ? -1.0f : 1.0f;
        p.rest = 4;
        p.since = play_clock();
    } else if (waited > 0.45) p = {};
}

struct Turn {
    uint32_t at;
    bool pitch;
    enum Stick : uint8_t { Stack, Reg } from;
    uint8_t stick;
    uint8_t option;
    uint8_t base;
    uint16_t param;
    enum Per : uint8_t { Frame, Always, F24, F27, F28, F30Frame } per;
    uint16_t also = 0;
    uint32_t squared = 0;
    uint16_t method = 0;
    uint32_t curve = 0;
    uint16_t angle = 0, low = 0;
};
constexpr Turn kTurns[] = {
    {0x02B927F4, true, Turn::Stack, 0x34, 1, 30, 0x1AC, Turn::Frame},
    {0x02B929F8, false, Turn::Stack, 0x30, 2, 30, 0x1B0, Turn::Frame},
    {0x02B951E0, true, Turn::Stack, 0x48, 1, 31, 0x190, Turn::Frame},
    {0x02B95668, false, Turn::Stack, 0x44, 2, 31, 0x194, Turn::Frame},
    {0x02B9C0AC, true, Turn::Reg, 22, 1, 31, 0x158, Turn::Always, 0x120, 0x101B32E4, 0, 0x02B96758, 0xCC, 0xBC},
    {0x02B9C93C, false, Turn::Reg, 31, 2, 31, 0x15C, Turn::Frame},
    {0x02B9EFCC, true, Turn::Stack, 0x34, 1, 29, 0xA8, Turn::F28},
    {0x02B9F084, false, Turn::Stack, 0x30, 2, 29, 0xAC, Turn::F28},
    {0x02BBE914, true, Turn::Stack, 0x18, 1, 31, 0x1E8, Turn::Always},
    {0x02BBE990, false, Turn::Reg, 31, 0, 31, 0x1EC, Turn::Always},
    {0x02BCB4C4, true, Turn::Reg, 31, 0, 31, 0, Turn::Always, 0, 0, 0x1AC},
    {0x02BCB580, false, Turn::Reg, 31, 0, 31, 0, Turn::Always, 0, 0, 0x1B4},
    {0x02BCEF84, true, Turn::Reg, 31, 0, 0, 0, Turn::F27},
    {0x02BCEFD4, true, Turn::Reg, 31, 0, 0, 0, Turn::F27},
    {0x02BCF690, false, Turn::Reg, 31, 0, 0, 0, Turn::F27},
    {0x02BD1498, false, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BD1BBC, true, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BD7710, true, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BD7758, false, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BDF1FC, false, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BDF248, true, Turn::Reg, 31, 0, 0, 0, Turn::Frame},
    {0x02BE8E20, true, Turn::Reg, 23, 1, 29, 0x108, Turn::Always, 0xD4, 0x101BBDCC, 0, 0x02BE5E94, 0xA4, 0x164},
    {0x02BE8E90, true, Turn::Reg, 23, 1, 29, 0x108, Turn::Always, 0xD4, 0x101BBDCC, 0, 0x02BE5E94, 0xA4, 0x164},
    {0x02BE9664, false, Turn::Reg, 31, 2, 29, 0x10C, Turn::Frame},
    {0x02BEEBC8, false, Turn::Reg, 28, 0, 0, 0, Turn::F24},
    {0x02BEEDFC, true, Turn::Reg, 31, 0, 0, 0, Turn::F24},
    {0x02BF053C, false, Turn::Stack, 0x2C, 2, 0, 0, Turn::Frame},
    {0x02BF0A68, true, Turn::Stack, 0x30, 1, 0, 0, Turn::Frame},
    {0x02BF5DAC, true, Turn::Reg, 23, 1, 30, 0x110, Turn::Always, 0xDC, 0x101BCB0C, 0, 0x02BF2FAC, 0xA0, 0x180},
    {0x02BF5E18, true, Turn::Reg, 23, 1, 30, 0x110, Turn::Always, 0xDC, 0x101BCB0C, 0, 0x02BF2FAC, 0xA0, 0x180},
    {0x02BF65B4, false, Turn::Reg, 31, 2, 30, 0x114, Turn::Frame},
    {0x02BF9100, false, Turn::Stack, 0x14, 2, 0, 0, Turn::Frame},
    {0x02BF93EC, true, Turn::Stack, 0x18, 1, 0, 0, Turn::F30Frame},
};
constexpr size_t kTurnCount = std::size(kTurns);

struct Wanted {
    float left = 0;
    int waited = 0;
    void add(float degrees) {
        if (!degrees) return;
        left += degrees;
    }
} g_wanted[2];
float g_option[3] = {1, 1, 1};

float frame_length() {
    constexpr uint32_t kFrameClock = 0x1047C258;
    const uint32_t clock = rd32(kFrameClock), at = clock ? rd32(clock + 0xC4) : 0;
    return at ? std::clamp(rdf32(at), 0.01f, 8.0f) : 1.0f;
}

void camera_turn(PPCContext& ctx, const Turn& t) {
    const Settings& s = settings();
    Wanted& want = g_wanted[t.pitch];
    if (!want.left) {
        if (!s.stick_camera) return;
        const float k = (t.pitch ? s.stick_camera_y : s.stick_camera_x) / 100.0f;
        ctx.f[1].ps0 *= t.squared ? std::sqrt(k) : k;
        return;
    }
    const float stick = t.from == Turn::Stack ? rdf32((uint32_t)ctx.r[1] + t.stick) : (float)ctx.f[t.stick].ps0;
    if (std::fabs(stick) < 1e-3f) return;
    float gain = g_option[t.option];
    if (t.param) gain *= rdf32(rd32((uint32_t)ctx.r[t.base] + t.param));
    if (t.also) gain *= rdf32((uint32_t)ctx.r[t.base] + t.also);
    if (t.method) {
        PPCContext c = ctx;
        guest_call(c, rd32((uint32_t)ctx.r[31] + t.method), {(uint32_t)ctx.r[30]});
        gain *= (float)c.f[1].ps0;
    }
    switch (t.per) {
    case Turn::Frame: gain *= frame_length(); break;
    case Turn::F24: gain *= (float)ctx.f[24].ps0; break;
    case Turn::F27: gain *= (float)ctx.f[27].ps0; break;
    case Turn::F28: gain *= (float)ctx.f[28].ps0; break;
    case Turn::F30Frame: gain *= (float)ctx.f[30].ps0 * frame_length(); break;
    case Turn::Always: break;
    }
    if (t.squared) gain *= rdf32(t.squared);
    if (!std::isfinite(gain) || std::fabs(gain) < 1e-6f) return;
    const float asked = want.left;
    float by = -asked;
    want = {};
    if (t.curve) {
        const uint32_t self = (uint32_t)ctx.r[t.base];
        const float now = rdf32(self + t.angle), a = rdf32(self + t.low), b = rdf32(self + t.low + 4);
        auto along = [&](float angle) {
            PPCContext c = ctx;
            c.f[1].ps0 = c.f[1].ps1 = angle;
            guest_call(c, t.curve, {self});
            return (float)c.f[1].ps0;
        };
        by = along(std::clamp(now + by, std::min(a, b), std::max(a, b))) - along(now);
        if (play_log()) logf("keymouse: curve %.3f in %.3f to %.3f, step %.5f", now, a, b, by);
        if (!by) by = 1e-9f;
    }
    if (t.squared) {
        const float w = std::sqrt(std::fabs(by / gain));
        ctx.f[1].ps0 = ((by < 0) != (gain < 0) ? -w : w) / stick;
    } else ctx.f[1].ps0 = by / (gain * stick);
    if (play_log()) logf("keymouse: camera %08X %s %.3f, gain %.4f, stick %.3f, rate %.3f, frame %.3f, yaw %.2f pitch %.2f", t.at, t.pitch ? "pitch" : "yaw", asked, gain, stick, ctx.f[1].ps0,
                         frame_length(), play_camera().yaw, play_camera().pitch);
}
template <size_t I> void camera_turn_at(PPCContext& ctx) { camera_turn(ctx, kTurns[I]); }

void camera_hooks() {
    static const bool done = [] {
        size_t good = 0;
        [&]<size_t... I>(std::index_sequence<I...>) {
            ((good += ppc_slot_hook(kTurns[I].at, rd32(kTurns[I].at), camera_turn_at<I>)), ...);
        }(std::make_index_sequence<kTurnCount>());
        if (good != kTurnCount) logf("keymouse: only %zu of %zu cameras follow the mouse", good, kTurnCount);
        return true;
    }();
    (void)done;
}

void choose_tick(PadState& pad, bool choosing) {
    static bool fresh = false;
    if (!choosing) { fresh = false; return; }
    if (std::fabs(pad.lx) < 0.3f) fresh = true;
    else if (fresh && !pad.rx) pad.rx = std::copysign(1.0f, pad.lx);
}

bool flick_tick(PadState& pad, float x) {
    static float gathered = 0;
    static int hold = 0;
    if (!settings().menu_mouse) { gathered = 0; hold = 0; return false; }
    gathered = std::clamp(gathered + x, -240.0f, 240.0f);
    if (hold > 0) hold--;
    else if (std::fabs(gathered) > 60) {
        hold = 3;
        pad.rx = gathered > 0 ? 1.0f : -1.0f;
        gathered -= gathered > 0 ? 60.0f : -60.0f;
    }
    if (hold > 1) pad.rx = pad.rx ? pad.rx : 0;
    return true;
}
}

void keymouse_open(SDL_Window* window) {
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");
    g_window = window;
}

void keymouse_event(const SDL_Event& e, bool menu) {
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        if (!e.key.repeat) press(e.key.scancode);
        break;
    case SDL_EVENT_KEY_UP: let_go(e.key.scancode); break;
    case SDL_EVENT_MOUSE_MOTION: {
        if (menu) break;
        std::lock_guard lk(g_mtx);
        if (g_grabbed) {
            g_moved.x += e.motion.xrel;
            g_moved.y += e.motion.yrel;
        } else if (g_pointer.on) pointer_motion(e.motion.x, e.motion.y, e.motion.xrel, e.motion.yrel);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        const int button = e.button.button;
        if (!menu) {
            std::lock_guard lk(g_mtx);
            if (g_pointer.on) {
                pointer_button(button, down, e.button.x, e.button.y);
                if (button == SDL_BUTTON_LEFT || button == SDL_BUTTON_RIGHT) { let_go(kMouseBase + button); break; }
            }
        }
        if (!down) let_go(kMouseBase + button);
        else if (!menu) {
            if (button == SDL_BUTTON_LEFT) g_bow.trigger = true;
            press(kMouseBase + button);
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        if (menu) break;
        dev_fly_wheel(e.wheel.y);
        std::lock_guard lk(g_mtx);
        if (g_pointer.on || g_wheel_in_menu) { g_pointer.wheel += e.wheel.y; break; }
        const int code = e.wheel.y > 0 ? kWheelUp : kWheelDown;
        if (e.wheel.y) { press(code); let_go(code); }
        break;
    }
    default: break;
    }
}

void keymouse_focus(bool focused) {
    g_focused = focused;
    if (focused) return;
    grab(false);
    for (Key& k : g_keys) k = {};
    std::lock_guard lk(g_mtx);
    g_dragging = false;
}

void keymouse_update(bool menu, bool live, bool free_camera) {
    const Settings& s = settings();
    const bool pointing = g_pointer_wanted && s.menu_mouse && !g_released && !menu && g_focused;
    {
        std::lock_guard lk(g_mtx);
        if (pointing != g_pointer.on) {
            g_pointer = {};
            g_pointer.on = pointing;
            g_dragging = false;
        }
    }
    if (menu) for (int b = kMouseBase; b < kCodes; b++) g_keys[b].down = false;
    const bool look = s.mouse_look && g_focused && !g_released && !menu && !pointing && !key_held(SDL_SCANCODE_LALT) && boot_loading_done();
    grab(look && (g_grabbed || ((live || free_camera) && g_ui_input_source == 0)));
}

void keymouse_script(int code, float seconds) {
    if (!valid(code)) return;
    press(code);
    g_keys[code].down = false;
    g_keys[code].until = Clock::now() + std::chrono::milliseconds((int)(seconds * 1000));
}

void keymouse_push(float x, float y) {
    std::lock_guard lk(g_mtx);
    if (g_pointer.on) return pointer_motion(x, y, 0, 0);
    g_moved.x += x;
    g_moved.y += y;
}

bool key_held(int code) {
    if (!valid(code)) return false;
    const Key& k = g_keys[code];
    return k.down || (int32_t)(k.read - g_reads) > 0 || (k.until != Clock::time_point{} && Clock::now() < k.until);
}

float key_axis(int more, int less) {
    const bool a = key_held(more), b = key_held(less);
    if (a && b) return g_keys[more].order > g_keys[less].order ? 1.0f : -1.0f;
    return a ? 1.0f : b ? -1.0f : 0.0f;
}

KeyFrame keymouse_frame() {
    KeyFrame f;
    const Settings& s = settings();
    if (!g_focused || s.keyboard_off) return f;
    for (int b = 0; b < PB_COUNT; b++)
        if (key_held(s.keys[b][0]) || key_held(s.keys[b][1])) f.buttons |= pad_button_bit(b);
    for (int id = 0; id < kActions; id++)
        if (key_held(s.act_keys[id][0]) || key_held(s.act_keys[id][1])) f.actions |= 1ull << id;
    f.move_x = key_axis(s.stick_keys[MK_RIGHT], s.stick_keys[MK_LEFT]);
    f.move_y = key_axis(s.stick_keys[MK_UP], s.stick_keys[MK_DOWN]);
    f.look_x = key_axis(s.stick_keys[MK_CAM_RIGHT], s.stick_keys[MK_CAM_LEFT]);
    f.look_y = key_axis(s.stick_keys[MK_CAM_UP], s.stick_keys[MK_CAM_DOWN]);
    const float reach = std::max(1.0f, std::hypot(f.move_x, f.move_y)) / (key_held(s.stick_keys[MK_WALK]) ? 0.45f : 1.0f);
    f.move_x /= reach;
    f.move_y /= reach;
    return f;
}

void keymouse_bow(PadState& pad, bool live) {
    const bool shot = std::exchange(g_bow.trigger, false);
    if (!settings().mouse_bow || !live) { g_bow.now = Bow::Rest; return; }
    constexpr int kDraw = kMouseBase + SDL_BUTTON_RIGHT, kShoot = kMouseBase + SDL_BUTTON_LEFT;
    const Settings& s = settings();
    const bool aim = g_grabbed && key_held(kDraw);
    auto mine = [&](int code) { return code == kDraw || (code == kShoot && (aim || g_bow.now != Bow::Rest)); };
    auto others = [&](const std::array<int, 2>& k) { return (!mine(k[0]) && key_held(k[0])) || (!mine(k[1]) && key_held(k[1])); };
    for (int b = 0; b < PB_COUNT; b++)
        if ((mine(s.keys[b][0]) || mine(s.keys[b][1])) && !others(s.keys[b])) pad.hold &= ~pad_button_bit(b);
    for (int id = 0; id < kActions; id++)
        if ((mine(s.act_keys[id][0]) || mine(s.act_keys[id][1])) && !others(s.act_keys[id])) pad.acts &= ~(1ull << id);
    switch (g_bow.now) {
    case Bow::Rest: if (aim) g_bow.go(Bow::Drawn); break;
    case Bow::Drawn:
        if (!aim) g_bow.go(Bow::PutAway);
        else if (shot) g_bow.go(Bow::Loose);
        break;
    case Bow::Loose: if (g_bow.after(120, 3)) g_bow.go(aim ? Bow::Drawn : Bow::Rest); break;
    case Bow::PutAway: if (g_bow.after(100, 3)) g_bow.go(Bow::Rest); break;
    }
    const uint64_t draw = 1ull << ACT_BOW, stop = 1ull << ACT_CANCEL;
    if (g_bow.now == Bow::Drawn || g_bow.now == Bow::PutAway) { pad.hold |= pad_button_bit(PB_ZR); pad.acts |= draw; }
    if (g_bow.now == Bow::PutAway) { pad.hold |= pad_button_bit(PB_B); pad.acts |= stop; }
}

void keymouse_read() { ++g_reads; }
void keymouse_release_toggle() { g_released = !g_released; }
bool keymouse_pointing() {
    std::lock_guard lk(g_mtx);
    return g_pointer.on;
}
void keymouse_tilt(bool held) { g_tilting = held; }

void keymouse_tick(PPCContext& ctx, PadState& pad, bool world) {
    constexpr uint32_t kSpeedOption = 0x02E5C254, kSpeedSideways = 0x10467CFC;
    static double asked = -10;
    camera_hooks();
    const Settings& s = settings();

    Travelled by;
    {
        std::lock_guard lk(g_mtx);
        by = std::exchange(g_moved, {});
        Travelled* other = g_tilting ? &g_tilted : play_photo_active() ? &g_flown : nullptr;
        if (other) {
            other->x += by.x;
            other->y += by.y;
            by = {};
        }
    }
    const bool play = world && !g_game_menu && !g_play_talk && !play_photo_active();
    const bool choosing = world && quick_choosing();
    picker_tick(pad, play || choosing);
    choose_tick(pad, choosing);
    if (choosing) flick_tick(pad, by.x);
    if (!play) by = {};

    if (world && play_clock() - asked > 1) {
        asked = play_clock();
        guest_call(ctx, kSpeedOption, {});
        const float now = (float)ctx.f[1].ps0, side = rdf32(kSpeedSideways);
        if (std::fabs(now) > 0.01f && std::fabs(now) < 100) {
            g_option[1] = now;
            g_option[2] = now * (std::fabs(side) > 0.01f && std::fabs(side) < 100 ? side : 1.0f);
        }
    }
    for (Wanted& w : g_wanted)
        if (!play || (w.left && ++w.waited > 2)) w = {};
    if (!play) return;
    const float aim = pad.hold & pad_button_bit(PB_ZR) ? s.mouse_sens_aim / 100.0f : 1.0f;
    const float k = (float)kDegreesPerCount * s.mouse_sens / 100.0f * aim;
    g_wanted[0].add(by.x * k * (play_mirrored() ? -1.0f : 1.0f));
    g_wanted[1].add(-by.y * k * s.mouse_sens_y / 100.0f * (s.mouse_invert_y ? -1.0f : 1.0f));
    const float x = g_wanted[0].left, y = g_wanted[1].left;
    if (!x && !y) return;
    const float part = x && y ? 0.70710678f : 1.0f;
    pad.rx = x ? std::copysign(part, x) : 0;
    pad.ry = y ? std::copysign(part, y) : 0;
}

PointerInput input_pointer() {
    int w = 1, h = 1;
    if (g_window) SDL_GetWindowSize(g_window, &w, &h);
    const float s = std::max(0.01f, std::min(w / 1280.0f, h / 720.0f));
    std::lock_guard lk(g_mtx);
    if (g_ui_input_source == 1) g_pointer.steer = false;
    PointerInput r = g_pointer;
    r.x = (g_pointer_x - w / 2.0f) / s;
    r.y = (h / 2.0f - g_pointer_y) / s;
    r.dx /= s;
    r.dy /= s;
    const bool on = g_pointer.on, steer = g_pointer.steer;
    g_pointer = {};
    g_pointer.on = on;
    g_pointer.steer = steer;
    return r;
}

FreeInput input_free_mouse() {
    std::lock_guard lk(g_mtx);
    FreeInput r;
    r.mouse_x = g_flown.x;
    r.mouse_y = g_flown.y;
    g_flown = {};
    return r;
}

void input_tilt_mouse(float& x, float& y) {
    std::lock_guard lk(g_mtx);
    x = g_tilted.x;
    y = g_tilted.y;
    g_tilted = {};
}
