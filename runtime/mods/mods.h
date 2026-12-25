#pragma once
#include "core/runtime.h"
#include "menu/ui.h"

bool mod_folder_usable(const fs::path& dir);
bool mod_for_ukmm(const fs::path& dir);
constexpr const char* kUkmmPacked = "This is an unopened UKMM package. Pick it with Add Mod Folder and it is converted.";
fs::path mod_game_file(const std::string& path);
void read_mod_options(const fs::path& dir, ModInfo& m);
int mod_option_chosen(const ModInfo& m, const ModOption& o);
bool mods_add_now(const fs::path& picked, std::string& said, bool may_download);
