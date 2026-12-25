#pragma once
#include "core/runtime.h"

struct ModPatchResult {
    fs::path pack;
    std::string problem;
    int bytes = 0;
};
std::vector<fs::path> mod_packs_in(const fs::path& patches, const std::string& id, const std::string& name);
bool mod_patch_present(const fs::path& mod);
ModPatchResult mod_patch_build(const fs::path& mod, const std::string& id, const std::string& name);
