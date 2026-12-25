#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct ThreadCpu { unsigned long tid; std::string name; double seconds; };

struct LateStats { uint64_t missed, waited, no_shader, built, hidden; double build_ms, wait_ms, longest_ms; };
LateStats late_take();

void latte_grab(const std::string& path);
void bench_note_save(const std::string& rel, bool ok);
void bench_pad(uint32_t& hold, float& lx, float& ly, float& rx, float& ry);
void bench_burst();
void bench_present();
std::vector<ThreadCpu> thread_cpu_list();
void profile_window(bool on);
