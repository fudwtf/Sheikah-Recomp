#pragma once
#include <atomic>
#include <string>

struct ImFont;

extern std::atomic<bool> g_menu_console;
void console_opened();
void console_draw(float alpha, bool open);
void menu_draw(ImFont* brand, float scale);
inline constexpr int kMenuTools = 7;
void menu_opened(int page);
void menu_flush_settings(bool force);

void benchmark_overlay(ImFont* font, float fs);
void benchmark_frame(float ms);
void benchmark_start(int suite);

void bench_page_draw();
