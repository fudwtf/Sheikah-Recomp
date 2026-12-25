#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <cstring>

using namespace guest;

namespace {
constexpr uint32_t kSaves = 0x10467C80, kMode = 0x1046BD2C, kRecord = 0x02E3BAB0, kFreePictures = 0x0303C574;
constexpr uint32_t kRecordSize = 752, kRecords = 0x30, kPlace = 0xC0, kArea = 0x1CC, kTime = 0x2D8, kValid = 0x2E8, kAutomatic = 0x2E9, kHard = 0x2EB;
constexpr uint32_t kDrawRows = 0x2E23, kLoadPictures = 0x2E24, kRowButtons = 0x1B70, kButtonSize = 0x400;
constexpr int kRows = 6, kSpare = 7;

struct Entry {
    uint64_t time = 0;
    int logical = -1, physical = -1, picture = 0;
    SaveSlot save;
};
std::vector<Entry> g_list;
uint32_t g_screen = 0;
int g_first = 0, g_chosen = -1, g_picture_row = -1;
bool g_open = false, g_active = false;

uint32_t record(PPCContext& ctx, int logical) {
    Saved keep(ctx);
    return guest_call(ctx, kRecord, {rd32(kSaves), (uint32_t)logical, 0});
}

int physical_of(uint32_t rec) {
    const uint32_t first = rd32(kSaves) + kRecords;
    return rec >= first ? (int)((rec - first) / kRecordSize) : -1;
}

void build(PPCContext& ctx) {
    g_open = false;
    g_list.clear();
    if (!settings().native_save_history || !rd32(kMode)) return;
    std::vector<Entry> all;
    const std::vector<SaveSlot> slots = saves_slots(false);
    int64_t shift = 0;
    for (int i = 0; i < kRows; i++) {
        const uint32_t rec = record(ctx, i);
        if (!is_heap(rec) || !rd8(rec + kValid)) return;
        Entry e;
        e.time = (uint64_t)rd32(rec + kTime) << 32 | rd32(rec + kTime + 4);
        e.logical = i;
        e.physical = physical_of(rec);
        const auto it = std::find_if(slots.begin(), slots.end(), [&](const SaveSlot& s) { return s.slot == e.physical; });
        if (it == slots.end()) return;
        e.save = *it;
        shift = (int64_t)e.time - e.save.saved;
        if (play_log()) logf("play: Load screen row %d is slot %d, time %llx, saved %llx, place %s", i, e.physical, (unsigned long long)e.time,
                             (unsigned long long)e.save.saved, (const char*)g_mem + rd32(rec + kPlace));
        all.push_back(std::move(e));
    }
    const bool master = all[0].save.master;
    for (const Entry& e : all)
        if (e.save.master != master) return;
    const auto natives = saves_slot_checksums();
    for (SaveSlot& s : saves_checkpoints(false)) {
        if (s.master != master || std::find(natives.begin(), natives.end(), s.id) != natives.end()) continue;
        Entry e;
        e.time = (uint64_t)(s.saved + shift);
        e.picture = saves_picture_number(s.id);
        e.save = std::move(s);
        all.push_back(std::move(e));
    }
    if (all.size() <= kRows) return;
    std::stable_sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.time > b.time; });
    g_list = std::move(all);
    g_active = true;
    logf("saves: %zu saves in the game's Load screen", g_list.size());
}

const Entry* entry(int row) {
    return g_active && row >= 0 && row < kRows && g_first + row < (int)g_list.size() ? &g_list[g_first + row] : nullptr;
}

bool showing() {
    const uint32_t all = rd32(kScreens);
    const int count = is_heap(all) ? std::min<int>(rd32(all + 0x14), 128) : 0;
    for (int i = 0; i < count; i++)
        if (screen(i) == g_screen) return screen_open(i);
    return false;
}

uint32_t spare(int i) {
    static const uint32_t at = sys_alloc(kSpare * kRecordSize);
    return at + i * kRecordSize;
}

uint32_t shown(PPCContext& ctx, const Entry& e, uint32_t native, int buffer) {
    if (e.logical >= 0) return record(ctx, e.logical);
    const uint32_t to = spare(buffer);
    memcpy(g_mem + to, g_mem + native, kRecordSize);
    auto put = [&](uint32_t at, const std::string& key) {
        const uint32_t chars = to + at + 12;
        wr32(to + at, chars);
        memset(g_mem + chars, 0, 0x100);
        memcpy(g_mem + chars, key.c_str(), std::min<size_t>(key.size(), 0xFF));
    };
    put(kPlace, e.save.place_key);
    put(kArea, e.save.region_key);
    wr32(to + kTime, (uint32_t)(e.time >> 32));
    wr32(to + kTime + 4, (uint32_t)e.time);
    wr8(to + kValid, 1);
    wr8(to + kAutomatic, e.save.automatic);
    wr8(to + kHard, e.save.master);
    return to;
}

void on_open(PPCContext& ctx) {
    g_screen = ctx.r[3];
    g_first = 0;
    g_chosen = g_picture_row = -1;
    g_active = false;
    g_open = true;
}

void ready(PPCContext& ctx) {
    if (g_open) build(ctx);
}

void on_row(PPCContext& ctx) {
    ready(ctx);
    const int row = (int)ctx.r[29];
    if (const Entry* e = entry(row)) ctx.r[3] = shown(ctx, *e, ctx.r[3], row);
}

void on_confirm(PPCContext& ctx) {
    if (g_active && g_chosen >= 0 && g_chosen < (int)g_list.size()) ctx.r[3] = shown(ctx, g_list[g_chosen], ctx.r[3], kRows);
}

void on_press(PPCContext& ctx) {
    const uint32_t id = rd32(ctx.r[4] + 0x28);
    if (!g_active || ctx.r[28] != g_screen) return;
    if (id >= 0x62 && id < 0x62 + kRows) g_chosen = g_first + (int)id - 0x62;
    else if (id == 0x60) g_chosen = -1;
    else if (id == 0x61 && g_chosen >= 0 && g_chosen < (int)g_list.size()) {
        const Entry& e = g_list[g_chosen];
        const int row = (int)rd32(0x1046BD24);
        if (e.logical < 0) saves_load_instead(e.save.id, -1);
        else if (e.logical != row) saves_load_instead("", e.physical);
        logf("saves: Load screen starts %s", e.logical < 0 ? e.save.id.c_str() : ("slot " + std::to_string(e.physical)).c_str());
    }
}

void on_picture_row(PPCContext& ctx) {
    ready(ctx);
    g_picture_row = (int)ctx.r[29];
}

void on_picture_name(PPCContext& ctx) {
    const Entry* e = entry(g_picture_row);
    g_picture_row = -1;
    if (e) ctx.r[5] = e->logical < 0 ? e->picture : e->physical;
}

struct Hook { uint32_t at; PPCSlotHook fn; uint32_t original = 0; };
Hook g_hooks[] = {{0x0303A81C, on_open}, {0x0303A2CC, on_row}, {0x0303C6B4, on_confirm}, {0x0303C918, on_press}, {0x0303B5F4, on_picture_row}, {0x02E40DD0, on_picture_name}};
}

bool saves_scroll(PPCContext& ctx, uint32_t control, uint32_t way) {
    if (!g_active || way > 1 || !is_heap(g_screen)) return false;
    const uint32_t row = rd32(g_screen + kRowButtons + (way == 0 ? 0 : kRows - 1) * 4), on = rd32(control + 0x24);
    if (!is_heap(row) || on < row || on >= row + kButtonSize || !showing() || (way == 0 ? g_first == 0 : g_first >= (int)g_list.size() - kRows)) return false;
    g_first += way == 0 ? -1 : 1;
    guest_call(ctx, kFreePictures, {g_screen});
    wr8(g_screen + kDrawRows, 1);
    wr8(g_screen + kLoadPictures, 1);
    return true;
}

bool saves_tick() {
    static bool on = false;
    const bool want = settings().native_save_history;
    if (on != want) {
        on = want;
        if (!want) g_active = g_open = false;
        for (Hook& h : g_hooks) {
            if (!h.original) h.original = rd32(h.at);
            if (!ppc_slot_hook(h.at, h.original, want ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
        }
    }
    return want;
}
