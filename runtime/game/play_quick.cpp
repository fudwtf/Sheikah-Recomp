#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "menu/ui.h"
#include "world_data.h"

#include <utility>
#include <string_view>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

using namespace guest;

namespace {
constexpr int kSelector = 45, kHud = 37, kMostSlots = 20;
constexpr uint32_t kEquipped = 0x1CD0, kPicked = 0x1CD4, kCount = 0x1CD8, kItems = 0x1C78, kCells = 0x1CDC, kCategory = 0x1C04, kList = 0x1C68, kInput = 0x1D34, kPhase = 0x1D38;
constexpr uint32_t kFill = 0x02FC8AC4, kMap = 0x02FC8CDC, kShowList = 0x02E71E90, kLabels = 0x02FC8E14;
constexpr uint32_t kSort = 0x02EBAC4C, kDiscard = 0x02EBA4F0, kClean = 0x02EBAB2C, kPageItems = 0x02EB9F58, kCanTake = 0x02EAFEDC;
constexpr uint32_t kTabs = 0x37D08, kWorn = 0x3812C, kActors = 0x1046CA84, kHasTag = 0x0310E844, kNoDrop = 0x4850AF43, kLoading = 0x02EB0F00;
constexpr int kTypes[3] = {0, 3, 1}, kSorts[3] = {0, 2, 1};
constexpr const char* kSlots[3] = {"WeaponPorchStockNum", "ShieldPorchStockNum", "BowPorchStockNum"};

const char* text_at(uint32_t a) { return a > 0x10000000 && a < g_mem2_end ? (const char*)g_mem + a : ""; }

std::mutex g_quick_mtx;
QuickView g_view;

uint32_t g_before = 0, g_hide = 0;
double g_clean_at = 0;

struct Swap {
    enum { Idle, Asked, Open, Take, Drop } phase = Idle;
    int kind = 0;
    bool chest = false;
    uint32_t give = 0;
    int slots = 0, had = 0;
    double since = 0;
} g_swap;

struct Full {
    int kind = -1;
    bool chest = false;
    double at = -10;
};
std::mutex g_full_mtx;
Full g_full;

int kind_of(std::string_view name) {
    static constexpr std::pair<std::string_view, int> starts[] = {{"Sword_", 0}, {"Lsword_", 0}, {"Spear_", 0}, {"Shield_", 1}, {"Bow_", 2}};
    constexpr std::string_view weapon = "Weapon_";
    if (!name.starts_with(weapon)) return -1;
    name.remove_prefix(weapon.size());
    for (const auto& [start, kind] : starts)
        if (name.starts_with(start)) return kind;
    return -1;
}

int owned(int kind) {
    const uint32_t pouch = rd32(kPouch);
    if (!pouch) return 0;
    const uint32_t head = pouch + 0x4C, step = rd32(pouch + 0x58);
    int n = 0, left = 512;
    for (uint32_t node = rd32(pouch + 0x50); node != head && is_heap(node) && left--; node = rd32(node + 4)) {
        const uint32_t item = node - step;
        n += (int)rd32(item + 8) == kTypes[kind] && rd8(item + 0x15);
    }
    return n;
}

bool find_cell(PPCContext& ctx, uint32_t item, int& tab, int& cell) {
    const uint32_t pouch = rd32(kPouch), head = pouch + 0x4C, step = rd32(pouch + 0x58);
    for (tab = 0; tab < 50 && is_heap(rd32(pouch + kTabs + tab * 4)); tab++) {
        const int n = (int)guest_call(ctx, kPageItems, {pouch, (uint32_t)tab, head});
        uint32_t at = rd32(pouch + kTabs + tab * 4);
        for (cell = 0; cell < n && at; cell++) {
            if (at == item) return true;
            const uint32_t node = rd32(at + step + 4);
            at = node && node != head ? node - step : 0;
        }
    }
    return false;
}

bool may_drop(PPCContext& ctx, uint32_t item) {
    if (!is_heap(item) || !rd8(item + 0x15)) return false;
    static constexpr std::string_view bound[] = {"Weapon_Sword_070", "Weapon_Sword_502"};
    if (std::find(std::begin(bound), std::end(bound), text_at(rd32(item + 0x18))) != std::end(bound)) return false;
    static const uint32_t banned = crc32_of("TrashProhibition"), fixed = crc32_of("ChangeEquipProhibition");
    if (flag_bool(ctx, banned) || flag_bool(ctx, fixed)) return false;
    return !guest_call(ctx, kHasTag, {rd32(kActors), rd32(item + 0x18), kNoDrop});
}

void rebuild(PPCContext& ctx, uint32_t s, int pick) {
    const uint32_t kind = rd32(s + kCategory);
    guest_call(ctx, kFill, {s, kind});
    const int n = (int)rd32(s + kCount);
    pick = std::min(pick, n - 1);
    wr32(s + kPicked, (uint32_t)pick);
    guest_call(ctx, kMap, {s});
    uint32_t cell = 0;
    for (uint32_t i = 0; i < 21; i++)
        if (rd32(s + kCells + i * 4) == (uint32_t)pick) { cell = i; break; }
    guest_call(ctx, kShowList, {rd32(s + kList), cell, (uint32_t)(n + 1)});
    guest_call(ctx, kLabels, {s});
}

bool discard(PPCContext& ctx, uint32_t item) {
    const uint32_t pouch = rd32(kPouch);
    int tab, cell;
    bool ok = false;
    guest_call(ctx, kPouchLock, {pouch + 0x10});
    if (find_cell(ctx, item, tab, cell)) {
        const uint32_t worn = pouch + kWorn + rd32(item + 8) * 4, was = rd32(worn);
        wr32(worn, rd8(item + 0x14) ? item : 0);
        guest_call(ctx, kDiscard, {pouch, (uint32_t)tab, (uint32_t)cell, 0});
        wr32(worn, was == item ? 0 : was);
        ok = !rd8(item + 0x15) || !rd8(item + 0x14);
    }
    guest_call(ctx, kPouchUnlock, {pouch + 0x10});
    return ok;
}

void shut(uint32_t s, uint32_t held) {
    wr32(s + kPicked, rd32(s + kEquipped));
    g_hide |= held & (pad_button_bit(PB_UP) | pad_button_bit(PB_DOWN) | pad_button_bit(PB_LEFT) | pad_button_bit(PB_RIGHT) | pad_button_bit(PB_A) | pad_button_bit(PB_B));
}

void slots(PPCContext& ctx, int kind, int n) { flag_set_s32(ctx, crc32_of(kSlots[kind]), n); }

void swap_end(PPCContext& ctx, const char* why) {
    if (g_swap.phase >= Swap::Take) slots(ctx, g_swap.kind, g_swap.slots);
    logf("play: replacement %s", why);
    g_swap = {};
    std::lock_guard lk(g_full_mtx);
    g_full = {};
}

void swap_tick(PPCContext& ctx, PadState& pad, bool world, bool open, uint32_t s, uint32_t pressed) {
    const double now = play_clock();
    const uint32_t ui = rd32(kUi);
    const bool free = world && ui && !(rd32(ui + kUiState) & (kUiBusy | 4));
    if (!world) { if (g_swap.phase != Swap::Idle) swap_end(ctx, "stopped, the world is gone"); return; }
    static double take_at = -10;
    static bool notice = false;
    if (pressed & pad_button_bit(PB_A)) take_at = now;
    const uint32_t hud = now - take_at < 2 ? screen_root(kHud) : 0, info = hud ? find_pane(hud, "Pa_Information_00", 2) : 0, text = info ? find_pane(info, "N_Contents_00", 2) : 0;
    const bool shown = text && rd8(info + kPaneFlags) & 2 && rd8(text + kPaneFlags + 1) > 60, refused = shown && !notice;
    notice = shown;
    if (g_swap.phase == Swap::Idle) {
        Full f;
        {
            std::lock_guard lk(g_full_mtx);
            f = g_full;
        }
        const Settings& set = settings();
        if (f.kind < 0 || !(f.chest ? set.replace_chest : set.replace_ground) || now - f.at > 30) return;
        if (!free || open) return;
        if (f.chest ? now - f.at < 0.25 : now - f.at > 0.3 || now - take_at > 1 || !refused) return;
        take_at = -10;
        g_swap = {Swap::Asked, f.kind, f.chest, 0, 0, 0, now};
        logf("play: no room for kind %d from the %s, choosing what to leave", f.kind, f.chest ? "chest" : "ground");
    }
    if (g_swap.phase == Swap::Asked || g_swap.phase == Swap::Open) {
        pad.hold = pad_button_bit(PB_RIGHT);
        pad.lx = pad.ly = 0;
        if (g_swap.phase == Swap::Asked) {
            if (open && (int)rd32(s + kCategory) == g_swap.kind) { g_swap.phase = Swap::Open; g_swap.since = now; }
            else if (now - g_swap.since > 3) swap_end(ctx, "stopped, the selector did not open");
            return;
        }
        if (!open) { swap_end(ctx, "stopped, the selector closed"); return; }
        if (now - g_swap.since < 0.2) return;
        if (pressed & pad_button_bit(PB_B)) { shut(s, pressed); pad.hold = 0; swap_end(ctx, "cancelled"); return; }
        if (!(pressed & (pad_button_bit(PB_A) | pad_button_bit(PB_X)))) return;
        const int pick = (int)rd32(s + kPicked);
        const uint32_t item = pick >= 0 && pick < 20 ? rd32(s + kItems + pick * 4) : 0;
        if (!may_drop(ctx, item)) { overlay_notify("This one cannot be left behind", 2000); return; }
        g_swap.give = item;
        g_swap.had = owned(g_swap.kind);
        g_swap.slots = flag_s32(ctx, crc32_of(kSlots[g_swap.kind]));
        if (g_swap.had >= kMostSlots) {
            if (!discard(ctx, item)) { shut(s, pressed); pad.hold = 0; swap_end(ctx, "stopped, the old one could not be dropped"); return; }
            guest_call(ctx, kClean, {rd32(kPouch)});
            g_swap.give = 0;
            g_swap.had = owned(g_swap.kind);
        } else slots(ctx, g_swap.kind, g_swap.had + 1);
        shut(s, pressed);
        pad.hold = 0;
        g_swap.phase = Swap::Take;
        g_swap.since = now;
        return;
    }
    if (g_swap.phase == Swap::Take) {
        const double t = now - g_swap.since;
        if (owned(g_swap.kind) > g_swap.had) { g_swap.phase = Swap::Drop; g_swap.since = now; return; }
        if (!open && free && t > (g_swap.give ? 0.35 : 0) && t < 3 && std::fmod(t, 0.6) < 0.1) pad.hold |= pad_button_bit(PB_A);
        if (t > (g_swap.chest ? 20 : 6) && free) swap_end(ctx, "stopped, nothing was picked up");
        return;
    }
    if (free) {
        const bool ok = !g_swap.give || discard(ctx, g_swap.give);
        g_clean_at = now + 0.5;
        swap_end(ctx, ok ? "done" : "kept both, the old one could not be dropped");
    }
}

void on_can_take(PPCContext& ctx) {
    if (g_swap.phase != Swap::Idle) return;
    const char* name = text_at(rd32(ctx.r[4]));
    const int kind = kind_of(name);
    if (play_log() && (uint32_t)ctx.lr - kLoading >= 0x100) logf("play: room for %s asked by %08X, count %u", name, (uint32_t)ctx.lr, ctx.r[5]);
    if (kind < 0 || !ctx.r[5] || (uint32_t)ctx.lr - kLoading < 0x100) return;
    const char* demo = event_name();
    std::lock_guard lk(g_full_mtx);
    g_full = {kind, *demo && strncmp(demo, "Demo002", 7) != 0, play_clock()};
}

void on_category(PPCContext& ctx) {
    if (g_swap.phase == Swap::Asked) ctx.r[3] = (uint32_t)g_swap.kind;
}

struct Hook { uint32_t at; PPCSlotHook fn; uint32_t original = 0; bool on = false; };
Hook g_hooks[] = {{kCanTake, on_can_take}, {0x02FC9130, on_category}};

void set_hook(int i, bool on) {
    Hook& h = g_hooks[i];
    if (h.on == on) return;
    h.on = on;
    if (!h.original) h.original = rd32(h.at);
    if (!ppc_slot_hook(h.at, h.original, on ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
}

void full_check(PPCContext& ctx) {
    static double checked = 0;
    std::lock_guard lk(g_full_mtx);
    if (g_full.kind < 0 || g_full.at == checked) return;
    checked = g_full.at;
    if (owned(g_full.kind) < flag_s32(ctx, crc32_of(kSlots[g_full.kind]))) g_full.kind = -1;
}
}

bool quick_choosing() {
    const uint32_t s = screen(kSelector);
    return s && screen_open(kSelector) && (int)rd32(s + kInput) >= 0 && rd8(s + kPhase) != 1 && rd8(s + kPhase) != 2;
}

void quick_tick(PPCContext& ctx, PadState& pad, bool world) {
    const Settings& set = settings();
    const bool replace = set.replace_chest || set.replace_ground;
    set_hook(0, replace || play_log());
    set_hook(1, replace);
    const uint32_t held = pad.hold, pressed = held & ~g_before;
    g_before = held;
    g_hide &= held;
    pad.hold &= ~g_hide;

    const uint32_t s = screen(kSelector);
    const bool open = world && quick_choosing();
    if (g_clean_at && play_clock() > g_clean_at && world && !open) {
        g_clean_at = 0;
        guest_call(ctx, kClean, {rd32(kPouch)});
    }
    if (replace) full_check(ctx);
    swap_tick(ctx, pad, world, open, s, pressed);

    QuickView v;
    const uint32_t kind = open ? rd32(s + kCategory) : 9;
    if (open && kind < 3 && (set.quick_sort || set.quick_drop || g_swap.phase == Swap::Open)) {
        const int pick = (int)rd32(s + kPicked), n = (int)rd32(s + kCount);
        const uint32_t item = pick >= 0 && pick < n && pick < 20 ? rd32(s + kItems + pick * 4) : 0;
        v.on = true;
        v.swap = g_swap.phase == Swap::Open;
        v.sort = set.quick_sort;
        v.back = set.quick_drop || v.swap;
        v.drop = (set.quick_drop || v.swap) && may_drop(ctx, item);
        const uint32_t x = pad_button_bit(PB_X), y = pad_button_bit(PB_Y), b = pad_button_bit(PB_B);
        if (set.quick_sort) { g_hide |= held & y; pad.hold &= ~y; }
        if (set.quick_drop) { g_hide |= held & (x | b); pad.hold &= ~(x | b); }
        if (!v.swap && set.quick_drop && pressed & b) {
            shut(s, held);
            pad.hold &= ~g_hide;
        } else if (!v.swap && set.quick_drop && pressed & x && v.drop) {
            const bool worn = rd8(item + 0x14);
            const std::string name = text_at(rd32(item + 0x18));
            const bool ok = discard(ctx, item);
            logf("play: quick drop of %s%s%s", name.c_str(), worn ? " in hand" : "", ok ? "" : " failed");
            if (worn) {
                shut(s, held);
                pad.hold &= ~g_hide;
                g_clean_at = play_clock() + 0.5;
            } else if (ok) {
                guest_call(ctx, kClean, {rd32(kPouch)});
                rebuild(ctx, s, pick);
            }
        } else if (set.quick_sort && pressed & y && n > 0) {
            guest_call(ctx, kSort, {rd32(kPouch), (uint32_t)kSorts[kind], 0});
            rebuild(ctx, s, pick);
            const int now = (int)rd32(s + kCount);
            for (int i = 0; item && i < now && i < 20; i++)
                if (rd32(s + kItems + i * 4) == item && i != pick) { rebuild(ctx, s, i); break; }
            logf("play: quick sort of kind %u, %d items", kind, now);
        }
    }
    std::lock_guard lk(g_quick_mtx);
    g_view = v;
}

QuickView play_quick() {
    std::lock_guard lk(g_quick_mtx);
    return g_view;
}

