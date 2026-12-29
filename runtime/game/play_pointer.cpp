#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <cmath>
#include <cstring>

float scene_shape();

using namespace guest;

namespace {
constexpr uint32_t kFocusTick = 0x03A2E8F4;
PointerInput g_at;
bool g_live = false, g_over = false, g_seen = false;
int g_a = 0, g_b = 0, g_page = 0, g_gap = 0;

struct KeepAll {
    PPCContext& ctx;
    const PPCContext was;
    explicit KeepAll(PPCContext& c) : ctx(c), was(c) {}
    ~KeepAll() { ctx = was; }
};

void on_focus_tick(PPCContext& ctx) {
    if (!g_live || !(g_at.moved || g_at.left)) return;
    const uint32_t control = ctx.r[31], layer = ctx.r[29], now = rd32(control + 0x24);
    if (!is_heap(now)) return;
    const uint32_t owner = rd32(control + 0xC), scr = is_heap(owner) ? rd32(owner + 0x4C) : 0, layers = is_heap(scr) ? rd32(scr + 0x14) : 0;
    if (!is_heap(layers)) return;
    KeepAll keep(ctx);
    ctx.r[1] -= 0x40;
    const uint32_t arg = ctx.r[1] + 0x20, lists = rd32(layers + 0x18), live = rd32(layers + 0x20);
    const int count = (int)rd32(layers + 0x14), end = (int)rd32(layers + 0x1C);
    uint32_t best = 0;
    float area = 1e30f;
    for (int i = 0; is_heap(lists) && live && i < count && i < end && i < 256; i++) {
        if ((int8_t)rd8(live + i) < 0) continue;
        const uint32_t list = rd32(lists + i * 4);
        if (!is_heap(list)) continue;
        const uint32_t step = rd32(list + 0x5C), head = list + 0x50;
        int left = 512;
        for (uint32_t node = rd32(list + 0x54); node != head && is_heap(node) && left--; node = rd32(node + 4)) {
            const uint32_t b = node - step, part = rd32(b + 8), pane = is_heap(part) ? rd32(part + 0x38) : 0;
            if (!is_heap(pane)) continue;
            const float w = std::fabs(rdf32(pane + 0x3C) * rdf32(pane + 0x48)), h = std::fabs(rdf32(pane + 0x40) * rdf32(pane + 0x5C));
            if (std::fabs(g_at.x - rdf32(pane + 0x54)) > w / 2 || std::fabs(g_at.y - rdf32(pane + 0x64)) > h / 2 || w * h >= area) continue;
            wr32(arg, layer);
            if (!guest_call(ctx, rd32(rd32(b + 0x20) + 0x2C), {b, arg})) continue;
            best = b;
            area = w * h;
        }
    }
    g_seen = true;
    g_over |= best != 0;
    if (best && best != now) wr32(control + 0x28, best);
    if (play_log() && best && best != now) logf("play: pointer at %.0f %.0f moves to %s", g_at.x, g_at.y, (const char*)g_mem + rd32(rd32(best + 8) + 0x38) + kPaneName);
}

struct Hook { uint32_t original = 0; bool on = false; } g_hook;
}

void turn_pages(PadState& pad, uint32_t page, float wheel) {
    if (wheel && g_page == 0 && g_gap == 0) g_page = wheel > 0 ? -3 : 3;
    if (g_page) {
        if (page == 1 || screen_open(32) || screen_open(33)) pad.rx = g_page > 0 ? 1.f : -1.f;
        else pad.hold |= pad_button_bit(g_page > 0 ? PB_DOWN : PB_UP);
        g_page += g_page > 0 ? -1 : 1;
        if (!g_page) g_gap = 4;
    } else if (g_gap) g_gap--;
}

void pointer_tick(PadState& pad, bool menu, bool talk) {
    const bool want = settings().menu_mouse && ((menu && !quick_choosing()) || talk);
    if (want != g_hook.on) {
        g_hook.on = want;
        if (!g_hook.original) g_hook.original = rd32(kFocusTick);
        if (!ppc_slot_hook(kFocusTick, g_hook.original, want ? on_focus_tick : nullptr)) logf("play: %08X cannot be hooked", kFocusTick);
    }
    g_pointer_wanted = want;
    g_wheel_in_menu = menu && !quick_choosing();
    const uint32_t ui = rd32(kUi), page = ui && rd32(ui + kUiState) & 4 ? rd32(ui + kUiMenu) : 0;
    const bool map = page && screen_open(42) && screen_open(44);
    PointerInput p = input_pointer();
    const float shape = scene_shape();
    p.x /= std::max(1.0f, shape);
    p.y *= std::min(1.0f, shape);
    if (!want) {
        g_live = false;
        g_a = g_b = 0;
        if (!g_wheel_in_menu) g_page = 0;
        else if (!map) turn_pages(pad, page, p.wheel);
        else if (p.wheel) pad.ry = p.wheel > 0 ? 1.f : -1.f;
        return;
    }
    if (g_live && g_at.left) {
        if (g_over || !g_seen) g_a = 5;
    }
    g_over = g_seen = false;
    g_at = p;
    g_live = p.on;
    if (!p.on) return;

    if (p.right) g_b = 3;
    if (map) {
        const uint32_t root = screen_root(42), at = root ? find_pane(root, "Pa_Cursor_00", 16) : 0;
        if (p.left) g_a = 3;
        if (p.held_moved) {
            pad.lx = std::clamp(-p.dx / 14.0f, -1.f, 1.f);
            pad.ly = std::clamp(-p.dy / 14.0f, -1.f, 1.f);
        } else if (at && p.steer) {
            const float dx = p.x - rdf32(at + 0x54), dy = p.y - rdf32(at + 0x64), d = std::sqrt(dx * dx + dy * dy);
            if (d > 4) {
                const float k = std::min(1.f, 0.2f + d / 160) / d;
                pad.lx = dx * k;
                pad.ly = dy * k;
            }
        }
        if (p.wheel) pad.ry = p.wheel > 0 ? 1.f : -1.f;
    } else turn_pages(pad, page, p.wheel);
    if (g_a && --g_a < 3) pad.hold |= pad_button_bit(PB_A);
    if (g_b) { g_b--; pad.hold |= pad_button_bit(PB_B); }
}
