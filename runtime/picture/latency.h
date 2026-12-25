#pragma once

#include <cstdint>

constexpr int kSheikahReflexBoost = 2;

extern int g_sheikahReflex;

bool sheikah_reflex_offered();
float sheikah_reflex_delay_ms();
bool sheikah_video_memory(float& used_gb, float& budget_gb, float& total_gb);

void sheikah_latency_input();
