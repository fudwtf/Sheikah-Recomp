#include "menu/ui.h"

#include <algorithm>
#include <mutex>

static std::mutex g_mutex;
static std::vector<std::string> g_cards;

double card_rank(const std::string& name, int kind, unsigned long long memory) {
    std::lock_guard l(g_mutex);
    if (std::find(g_cards.begin(), g_cards.end(), name) == g_cards.end()) g_cards.push_back(name);
    constexpr int kIntegrated = 1, kDedicated = 2, kVirtual = 3;
    const int group = name == settings().graphics_card ? 4 : kind == kDedicated ? 3 : kind == kIntegrated ? 2 : kind == kVirtual ? 1 : 0;
    return group * 1e6 + (double)(memory >> 20);
}

std::vector<std::string> cards_found() {
    std::lock_guard l(g_mutex);
    return g_cards;
}
