#pragma once
#include <string>
#include <utility>
#include <vector>

struct PPCContext;
struct PadState;

typedef std::vector<std::pair<std::string, std::string>> DevFields;

void dev_look(bool use_yaw, float yaw, bool use_pitch, float pitch);
void dev_look_stop();
DevFields dev_look_state();

bool dev_fly();
void dev_fly_set(bool on);
void dev_fly_level(bool level);
void dev_fly_speed(float speed);
void dev_fly_wheel(float notches);
DevFields dev_fly_state();

bool dev_press(const std::string& button, int frames);
void dev_release(const std::string& button);
void dev_stick(bool right, float x, float y, int frames);
DevFields dev_input_state();

bool dev_chest(PPCContext& ctx, uint32_t link, const std::string& actor);
void dev_input_tick(PadState& pad, bool world);
void dev_tour_tick(PadState& pad, bool world);
bool dev_fly_tick(PPCContext& ctx, uint32_t link, float dt);
void dev_look_tick(PadState& pad, bool world, float dt);
void dev_actor_move(PPCContext& ctx, uint32_t link, float x, float y, float z);
