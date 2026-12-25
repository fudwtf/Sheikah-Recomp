#pragma once
#include <atomic>
#include <cstdint>
#include "menu/ui.h"

struct PPCContext;
struct PadState;

enum ActionId : int {
    ACT_INTERACT = 0, ACT_JUMP = 2, ACT_ATTACK = 3, ACT_LOWER_SHIELD = 9, ACT_SPRINT = 12, ACT_GUARD = 13, ACT_CANCEL = 14, ACT_SCOPE = 15,
    ACT_CROUCH = 17, ACT_BOW = 18, ACT_LOCK_ON = 29, ACT_RUNE = 34, ACT_WATER_SPIN = 36, ACT_CYCLE_GO = 38, ACT_CYCLE_STOP = 39
};

extern std::atomic<bool> g_play_live, g_play_talk;
uint64_t actions_custom();
uint32_t actions_buttons(uint32_t raw, uint64_t held);
bool action_held_by_pad(int id, int slot, int& code);
void actions_tick(PPCContext& ctx, bool world, PadState& pad);
int action_prompt(bool pad, int button);
bool action_asked(int id, double seconds);
bool prompt_a_up();
void prompts_tick(bool world);
void hud_positions(int pos[4]);
int prompt_face(bool pad, int button);
int prompt_swapped_letter();

constexpr int kLetterCodes[4] = {0xE08B, 0xE08D, 0xE08E, 0xE08F};
constexpr int kIconIndex(int code) {
    return code < 0xE040 ? -1 : code <= 0xE04C ? code - 0xE040 : code < 0xE050 ? -1 : code <= 0xE05B ? 13 + code - 0xE050
         : code < 0xE05D ? -1 : code <= 0xE067 ? 25 + code - 0xE05D : code < 0xE083 ? -1 : code <= 0xE08F ? 36 + code - 0xE083 : -1;
}
