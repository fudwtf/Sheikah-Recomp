#pragma once
#include "core/runtime.h"
#include "menu/ui.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

struct KeyFrame {
    uint32_t buttons = 0;
    uint64_t actions = 0;
    float move_x = 0, move_y = 0, look_x = 0, look_y = 0;
};

void keymouse_open(SDL_Window* window);
void keymouse_event(const SDL_Event& e, bool menu);
void keymouse_focus(bool focused);
void keymouse_update(bool menu, bool live, bool free_camera);
void keymouse_script(int code, float seconds);
void keymouse_push(float x, float y);

bool key_held(int code);
float key_axis(int more, int less);
KeyFrame keymouse_frame();
void keymouse_bow(PadState& pad, bool live);
void keymouse_read();
void keymouse_release_toggle();
bool keymouse_pointing();
void keymouse_tilt(bool held);

void keymouse_tick(PPCContext& ctx, PadState& pad, bool world);
