#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "menu/ui.h"
#include "world_data.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

using namespace guest;

namespace {
constexpr uint32_t kCrouchIdle = 0x101E0C6C;
bool g_hud = false;

const char* text_at(uint32_t a) { return a > 0x10000000 && a < g_mem2_end ? (const char*)g_mem + a : ""; }

void on_layout(PPCContext& ctx) {
    if (g_hud) hud_layout(ctx.r[3]);
    device_layout(ctx.r[3]);
}
void on_map_rate(PPCContext& ctx) { ctx.r[3] = 1; }

void on_link_state(PPCContext& ctx) {
    static bool crouched = false, back = false;
    const char* name = text_at(ctx.r[4]);
    if (play_log()) logf("play: Link does %s", name);
    if (!strcmp(name, "カメラ")) { back = crouched; return; }
    if (back && !strcmp(name, "待機") && settings().keep_crouch) {
        ctx.r[4] = kCrouchIdle;
        name = text_at(kCrouchIdle);
        logf("play: crouched again after the camera");
    }
    back = false;
    crouched = !strncmp(name, "しゃがみ", 12);
}

bool centre(uint32_t button, float& x, float& y) {
    const uint32_t owner = rd32(button + 8), pane = is_heap(owner) ? rd32(owner + 0x38) : 0;
    if (!is_heap(pane)) return false;
    x = rdf32(pane + 0x54);
    y = rdf32(pane + 0x64);
    return true;
}

void on_focus_search(PPCContext& ctx) {
    const uint32_t control = ctx.r[25], way = ctx.r[26], layer = ctx.r[24], now = rd32(control + 0x24);
    float cx, cy;
    if (ctx.r[29]) return;
    {
        Saved keep(ctx);
        if (saves_scroll(ctx, control, way)) return;
    }
    if (!settings().menu_wrap || way > 3 || !is_heap(now) || !centre(now, cx, cy)) return;
    const uint32_t owner = rd32(control + 0xC), screen = is_heap(owner) ? rd32(owner + 0x4C) : 0, layers = is_heap(screen) ? rd32(screen + 0x14) : 0;
    if (!is_heap(layers)) return;
    uint32_t best = 0;
    float top = -1e30f;
    {
        Saved keep(ctx);
        const int count = (int)rd32(layers + 0x14), end = (int)rd32(layers + 0x1C);
        const uint32_t lists = rd32(layers + 0x18), live = rd32(layers + 0x20), arg = keep.was.r[1] + 0x18;
        for (int i = 0; is_heap(lists) && live && i < count && i < end && i < 256; i++) {
            if ((int8_t)rd8(live + i) < 0) continue;
            const uint32_t list = rd32(lists + i * 4);
            if (!is_heap(list)) continue;
            const uint32_t step = rd32(list + 0x5C), head = list + 0x50;
            int left = 512;
            for (uint32_t node = rd32(list + 0x54); node != head && is_heap(node) && left--; node = rd32(node + 4)) {
                const uint32_t b = node - step;
                float x, y;
                if (b == now || !centre(b, x, y)) continue;
                wr32(arg, layer);
                if (!guest_call(ctx, rd32(rd32(b + 0x20) + 0x2C), {b, arg})) continue;
                const float dx = std::fabs(x - cx), dy = std::fabs(y - cy), along = way < 2 ? dy : dx, across = way < 2 ? dx : dy;
                if (along > across && along - 3 * across > top) { top = along - 3 * across; best = b; }
            }
        }
    }
    ctx.r[29] = best;
}

struct Hook { uint32_t at; PPCSlotHook fn; uint32_t original = 0; bool on = false; };
enum { kLayout, kMapRate, kFocus, kStateA, kStateB };
Hook g_hooks[] = {{0x03A30F3C, on_layout}, {0x02ED5624, on_map_rate}, {0x03A2E718, on_focus_search}, {0x02D0C484, on_link_state}, {0x02D0A544, on_link_state}};

void set_hook(int i, bool on) {
    Hook& h = g_hooks[i];
    if (h.on == on) return;
    h.on = on;
    if (!h.original) h.original = rd32(h.at);
    if (!ppc_slot_hook(h.at, h.original, on ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
}

constexpr uint32_t kPouchTabs = 0x37D08, kPicked = 0x1B80, kPickedCell = 0x1B84;
std::mutex g_label_mtx;
std::vector<ItemLabel> g_labels;
std::atomic<bool> g_wear_prompt{false};

int full_life(uint32_t item) {
    static std::unordered_map<std::string, int> lives;
    const WorldData* w = world_data();
    if (lives.empty() && w)
        for (auto& i : w->items)
            if (i.life > 0) lives[i.actor] = i.life;
    const auto it = lives.find(text_at(rd32(item + 0x18)));
    if (it == lives.end()) return 0;
    return it->second + (rd32(item + 0x6C) & 2 ? (int)rd32(item + 0x64) : 0);
}

void labels_tick(bool world) {
    std::vector<ItemLabel> found;
    const uint32_t ui = rd32(kUi), pouch = rd32(kPouch), menu = screen(46);
    static uint32_t tab_before = 0;
    static double since = 0;
    static bool pressed = false, hidden = false;
    const bool press = input_durability_pressed();
    const uint32_t root = world && settings().show_durability && screen_open(46) ? screen_root(46) : 0, page = root ? find_pane(root, "N_Slide_01", 2) : 0;
    const bool inventory = page && std::fabs(rdf32(page + kPaneMove)) < 1;
    if (press && !pressed && inventory) hidden = !hidden;
    pressed = press;
    const bool open = inventory && pouch && menu && ui && rd32(ui + kUiState) & 4 && rd32(ui + kUiMenu) == 1;
    g_wear_prompt = open && !play_quick().on;
    if (open && !hidden) {
        const uint32_t picked = rd32(menu + kPicked), cell = rd32(menu + kPickedCell), slot = cell >= 9 ? (cell - 9) % 20 : 0;
        const uint32_t head = pouch + 0x4C, step = rd32(pouch + 0x58);
        uint32_t tab = 0, tabs[50], n = 0;
        for (; n < 50 && is_heap(tabs[n] = rd32(pouch + kPouchTabs + n * 4)); n++) {}
        uint32_t at = is_heap(picked) ? picked : 0;
        for (uint32_t i = 0; at && i <= slot; i++) {
            if (std::find(tabs, tabs + n, at) != tabs + n) { tab = at; break; }
            const uint32_t node = rd32(at + step);
            at = node && node != head ? node - step : 0;
        }
        if (tab != tab_before) { tab_before = tab; since = play_clock(); }
        if (tab && play_clock() - since > 0.3) {
            at = tab;
            for (int i = 0; i < 20 && at; i++) {
                const uint32_t type = rd32(at + 8);
                if (type > 3 || (i && std::find(tabs, tabs + n, at) != tabs + n)) break;
                if (const int full = type != 2 && rd8(at + 0x15) ? full_life(at) : 0; full > 0)
                    found.push_back({-476.0f + 98 * (i % 5) + 6, 97.0f - 98 * (i / 5) + 34, (int)rd32(at + 0x10), full});
                const uint32_t node = rd32(at + step + 4);
                at = node && node != head ? node - step : 0;
            }
        }
    } else tab_before = 0;
    std::lock_guard lk(g_label_mtx);
    g_labels.swap(found);
}

void continue_tick(PadState& pad, bool world) {
    static bool armed = settings().auto_continue;
    static double next = 0;
    static int press = 0;
    if (!armed) return;
    if (world || pad.hold) { armed = false; logf("play: start at Continue is done%s", world ? "" : ", a button was pressed"); return; }
    const double now = play_clock();
    if (now >= next + 0.12) { next = now + 1.0; press++; }
    else if (now >= next) pad.hold |= pad_button_bit(press % 5 == 4 ? PB_B : PB_A);
}
}

void menus_tick(PPCContext& ctx, PadState& pad, bool world, bool hud) {
    const Settings& s = settings();
    g_hud = hud;
    set_hook(kLayout, hud || !s.button_icons || s.button_icons > 1);
    set_hook(kMapRate, s.map_rate);
    set_hook(kFocus, saves_tick() || s.menu_wrap);
    set_hook(kStateA, s.keep_crouch || play_log());
    set_hook(kStateB, s.keep_crouch || play_log());
    continue_tick(pad, world);
    labels_tick(world);
    quick_tick(ctx, pad, world);
}

std::vector<ItemLabel> play_item_labels() {
    std::lock_guard lk(g_label_mtx);
    return g_labels;
}

bool play_durability_prompt() { return g_wear_prompt; }

