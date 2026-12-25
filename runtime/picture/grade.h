#pragma once
#include <string>
#include <vector>

struct SheikahLut { int n = 0; float lo[3] = {}, hi[3] = { 1, 1, 1 }; std::vector<float> rgb; };
bool sheikah_lut_load(const std::string& id, SheikahLut& l);
