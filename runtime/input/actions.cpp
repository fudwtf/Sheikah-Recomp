#include "actions.h"
#include "core/bridge.h"
#include "game/play.h"
#include "game/play_guest.h"
#include "core/runtime.h"

#include <array>
#include <cmath>

std::atomic<bool> g_play_live{false}, g_play_talk{false};

namespace {
constexpr uint32_t kAskHeld = 0x02DE4290, kAskPressed = 0x02DE42CC, kGameOption = 0x02E199A4;
constexpr uint32_t kMasks[2] = {0x04, 0x110}, kSourceSize = 0x120;
constexpr double kPressKept = 0.1, kTalkKept = 0.25;

constexpr uint64_t one(int id) { return 1ull << id; }

struct Buttons {
    int8_t of[kActions]{};
    constexpr Buttons() {
        for (auto& b : of) b = -1;
        auto set = [&](PadButton b, std::initializer_list<int> ids) { for (int id : ids) of[id] = (int8_t)b; };
        set(PB_A, {0, 5, 16, 26, 34, 38});
        set(PB_B, {1, 7, 9, 12, 14, 20, 25, 30, 39});
        set(PB_X, {2, 4, 6, 8, 10, 11, 19});
        set(PB_Y, {3, 36});
        set(PB_L, {27, 33, 40});
        set(PB_R, {28, 31, 32});
        set(PB_ZL, {13, 29});
        set(PB_ZR, {18});
        set(PB_UP, {21, 23});
        set(PB_DOWN, {22, 24, 35, 37});
        set(PB_L3, {17});
        set(PB_R3, {15});
    }
};
constexpr Buttons kFrom;

constexpr struct { int id; const char* text; } kShown[] = {
    {0, "Interact"}, {2, "Jump"}, {3, "Attack"}, {5, "Shield Bash"}, {9, "Lower Shield"}, {10, "Hop"}, {11, "Dodge"},
    {12, "Sprint"}, {13, "Shield / Lock On"}, {14, "Cancel"}, {15, "Scope"}, {17, "Crouch"}, {18, "Bow"}, {19, "Paraglider"},
    {25, "Dismount"}, {26, "Spur Horse"}, {27, "Soothe Horse"}, {28, "Throw Weapon"}, {31, "Take Photo"}, {33, "Aim Rune"}, {34, "Use Rune"},
    {35, "Whistle"}, {36, "Swim Spin"}, {37, "Throw Distance"}, {38, "Motorcycle Accelerate"}, {39, "Motorcycle Brake"},
    {40, "Motorcycle Jump"}};

constexpr uint64_t from_button(std::initializer_list<int> buttons) {
    uint64_t ids = 0;
    for (int id = 0; id < kActions; id++)
        for (int b : buttons)
            if (kFrom.of[id] == b) ids |= one(id);
    return ids;
}

struct Answers {
    std::atomic<uint64_t> ours{0}, held{0}, pressed{0};
    std::atomic<bool> live{false}, read{false};
    std::atomic<double> talk{-10}, asked[kActions]{};
    uint32_t yes = 0, no = 0;
} g_answers;
std::atomic<bool> g_traded{false};

const Settings& standard() {
    static const Settings made = [] { Settings s; s.reset_input_defaults(); return s; }();
    return made;
}

bool same_key_as_talking(int id) {
    if (kFrom.of[id] == PB_A) return false;
    const Settings& s = settings();
    auto shared = [&](auto& map) { return map[id][0] != kUnbound && map[id][0] == map[ACT_INTERACT][0]; };
    return shared(s.act_keys) || shared(s.act_pads);
}

template <bool Pressed> void on_question(PPCContext& ctx) {
    const uint32_t id = ctx.r[4];
    if (id >= kActions) return;
    Answers& a = g_answers;
    const double now = play_clock();
    a.asked[id] = now;
    if (!a.live || !(a.ours & one(id))) return;
    if (Pressed) a.read = true;
    const bool talking = now - a.talk < kTalkKept && same_key_as_talking(id);
    ctx.r[3] = !talking && (Pressed ? a.pressed : a.held) & one(id) ? a.yes : a.no;
}

uint32_t button_source(uint32_t mask) {
    const uint32_t at = sys_alloc(kSourceSize, 0x40);
    for (uint32_t o : kMasks) wr32(at + o, mask);
    return at;
}
}

const char* action_name(int id) {
    for (auto& s : kShown)
        if (s.id == id) return s.text;
    return nullptr;
}

int action_button(int id) { return kFrom.of[id]; }

uint64_t actions_custom() {
    const Settings &s = settings(), &std = standard();
    uint64_t ours = 0;
    for (int id = 0; id < kActions; id++) {
        const int b = kFrom.of[id];
        const bool rebound = s.act_keys[id] != std.act_keys[id] || s.act_pads[id] != std.act_pads[id];
        const bool button_moved = b > PB_Y && action_name(id) && (s.keys[b] != std.keys[b] || s.pad[b] != std.pad[b] || s.pad2[b] != kUnbound);
        if (rebound || button_moved) ours |= one(id);
    }
    if (g_traded) ours |= from_button({PB_B, PB_X});
    if (ours & one(ACT_GUARD)) ours |= one(ACT_LOCK_ON);
    g_answers.ours = ours;
    return ours;
}

bool action_held_by_pad(int id, int slot, int& code) {
    const Settings &s = settings(), &std = standard();
    code = s.act_pads[id][slot];
    if (g_traded && slot == 0 && code == std.act_pads[id][0]) {
        if (kFrom.of[id] == PB_B) code = std.pad[PB_X];
        else if (kFrom.of[id] == PB_X) code = std.pad[PB_B];
    }
    return code != kUnbound;
}

uint32_t actions_buttons(uint32_t raw, uint64_t held) {
    const uint64_t ours = g_answers.ours;
    const PadButton jump = g_traded ? PB_B : PB_X, back = g_traded ? PB_X : PB_B;
    const struct { PadButton to; uint64_t ids; bool always; } rules[] = {
        {PB_A, one(ACT_INTERACT), true},
        {back, one(ACT_CANCEL) | one(ACT_SPRINT), true},
        {jump, one(ACT_JUMP), true},
        {PB_Y, one(ACT_ATTACK) | one(ACT_WATER_SPIN), true},
        {PB_ZL, one(ACT_GUARD), (ours & one(ACT_GUARD)) != 0},
        {PB_ZR, one(ACT_BOW), (ours & one(ACT_BOW)) != 0},
    };
    for (auto& r : rules) {
        if (!r.always) continue;
        const uint32_t bit = pad_button_bit(r.to);
        raw = held & r.ids ? raw | bit : raw & ~bit;
    }
    return raw;
}

int action_prompt(bool pad, int button) {
    const Settings& s = settings();
    int found = kUnbound;
    for (auto& shown : kShown) {
        if (kFrom.of[shown.id] != button) continue;
        const int code = (pad ? s.act_pads : s.act_keys)[shown.id][0];
        if (code == kUnbound || code == found) continue;
        if (found != kUnbound) return kUnbound;
        found = code;
    }
    return found;
}

bool action_asked(int id, double seconds) { return play_clock() - g_answers.asked[id] < seconds; }

void actions_tick(PPCContext& ctx, bool world, PadState& pad) {
    Answers& a = g_answers;
    if (!a.yes) {
        a.yes = button_source(~0u);
        a.no = button_source(0);
        const bool ok = ppc_slot_hook(kAskHeld, rd32(kAskHeld), on_question<false>) && ppc_slot_hook(kAskPressed, rd32(kAskPressed), on_question<true>);
        if (!ok) logf("actions: the game's button questions cannot be answered");
    }
    const double now = play_clock();
    static double option_read = -1;
    if (world && now - option_read > 0.5) {
        option_read = now;
        g_traded = guest_call(ctx, kGameOption, {0}) != 0;
    }

    const uint64_t ours = a.ours;
    const bool live = world && g_play_live && !g_play_talk;
    uint64_t held = live ? pad.acts & ours : 0;
    if (held & one(ACT_SPRINT)) {
        held |= ours & (one(ACT_LOWER_SHIELD) | one(ACT_CANCEL));
        if (pad.acts & one(ACT_CROUCH) && std::hypot(pad.lx, pad.ly) > 0.2f) {
            held &= ~one(ACT_CROUCH);
            if (!(ours & one(ACT_CROUCH))) pad.hold &= ~pad_button_bit(PB_L3);
        }
    }

    static uint64_t last = 0;
    static double press_time = -10;
    const uint64_t fresh = a.live || !live ? held & ~last : 0;
    const bool keep = !a.read && now - press_time < kPressKept;
    if (fresh) press_time = now;
    a.pressed = ((keep ? a.pressed.load() : 0) | fresh) & ours;
    a.held = held;
    a.read = false;
    a.live = live;
    if (play_log() && held != last) logf("actions: ours %llX, held %llX, traded %d", (unsigned long long)ours, (unsigned long long)held, (int)g_traded);
    last = held;

    if (world && ours && (g_play_talk || prompt_a_up()))
        for (int id = 0; id < kActions; id++)
            if (ours & one(id) && same_key_as_talking(id)) { a.talk = now; break; }
}
