#pragma once
#include "core/runtime.h"
#include <cstdint>
#include <cstring>

namespace guest {
constexpr uint32_t kPlayerInfo = 0x10463F38, kFlagManager = 0x1046D5B0, kStageName = 0x1054F638;
constexpr uint32_t kActorMatrix = 0x1F8, kActorVtable = 0xE8;
constexpr uint32_t kVtMaxLife = 0xF4, kVtSetMatrix = 0x2AC, kVtLife = 0x2BC;
constexpr uint32_t kFastTravel = 0x02DE0328, kFastTravelFade = 0x034DE260, kFader = 0x1046FEFC, kTextTable = 0x10263910;
constexpr uint32_t kFlagRupees = 0x23149BF8;
constexpr uint32_t kPouch = 0x10469978, kGiveItem = 0x02B769C4, kTakeItem = 0x02EB6258;
constexpr uint32_t kScreens = 0x1047E650, kUi = 0x1046BDD8, kUiMenu = 0x40804, kUiState = 0x40814, kUiEvent = 0x800, kUiBusy = 0xFFF800, kTextState = 0x1E8;
constexpr uint32_t kPaneParent = 0xC, kPaneChildren = 0x14, kPaneMove = 0x1C, kPaneScale = 0x34, kPaneSize = 0x3C, kPaneFlags = 0x44, kPaneAlpha = 0x45, kPaneName = 0x80, kMapPane = 0x3444;
constexpr uint32_t kEvents = 0x1046D3AC, kEventLatest = 0x94, kEventName = 0x24;
constexpr uint32_t kPouchLock = 0x030BB668, kPouchUnlock = 0x030BB69C, kPutOn = 0x02EB5BBC, kMenuModel = 0x02FF1BF4, kMenuCell = 0x02FE3238, kDoll = 0x10467BFC, kDollBusy = 0x148;

struct Saved {
    PPCContext& ctx;
    const PPCContext was;
    explicit Saved(PPCContext& c) : ctx(c), was(c) {}
    ~Saved() {
        memcpy(ctx.r, was.r, sizeof ctx.r);
        memcpy(ctx.f, was.f, sizeof ctx.f);
        memcpy(ctx.crb, was.crb, sizeof ctx.crb);
        ctx.lr = was.lr;
        ctx.ctr = was.ctr;
    }
};

inline uint32_t player() {
    const uint32_t info = rd32(kPlayerInfo);
    return info ? rd32(info + 0x30) : 0;
}
const char* stage_name();
const char* event_name();
bool stage_is_field();
uint32_t screen(int id);
bool screen_open(int id);
bool is_heap(uint32_t p);
bool pane_is(uint32_t pane, const char* name);
uint32_t find_pane(uint32_t pane, const char* name, int depth);
uint32_t screen_root(int id);

bool flag_bool(PPCContext& ctx, uint32_t crc);
int flag_s32(PPCContext& ctx, uint32_t crc);
int flag_stored(PPCContext& ctx, uint32_t crc, bool number);
void flag_set_s32(PPCContext& ctx, uint32_t crc, int value);
void flag_set_bool(PPCContext& ctx, uint32_t crc, bool value);
}

void platform_take_photo();

void extra_tick();
void extra_set_hour(float hour);
float extra_hour();
void extra_blood_moon(PPCContext& ctx);
double play_clock();
void options_tick(PPCContext& ctx, bool world);
bool hud_tick(bool world, int life);
void hud_layout(uint32_t layout);
bool quick_choosing();
void quick_tick(PPCContext& ctx, PadState& pad, bool world);
void pointer_tick(PadState& pad, bool menu, bool talk);
void menus_tick(PPCContext& ctx, PadState& pad, bool world, bool hud);
void sensor_tick(PPCContext& ctx, bool world);
void device_layout(uint32_t layout);
bool saves_scroll(PPCContext& ctx, uint32_t control, uint32_t way);
bool saves_tick();
