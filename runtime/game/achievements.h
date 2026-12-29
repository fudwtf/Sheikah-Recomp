#pragma once
#include <string>

struct PPCContext;

bool launcher_line_open();
void launcher_line_send(std::string line);

void achievements_save_loaded();
void achievements_cheated();
void achievements_tick(PPCContext& ctx, bool world, bool in_control, float seconds);
