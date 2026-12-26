#pragma once
#include "core/bridge.h"
#include "core/runtime.h"
#include <cstdint>
#include <string>

struct ProbeVec { float x = 0, y = 0, z = 0; };

struct ProbeLaunch {
    ProbeVec from, speed, spin;
    float hold = 1, seconds = 8;
};

double probe_clock();
float probe_frame_step();
void probe_frame(PPCContext& ctx);
void probe_out(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

void probe_expect(const std::string& name, const ProbeLaunch& launch);
bool probe_landed(bool late);
void probe_clear();
void probe_watch(const std::string& name, ProbeVec at, float reach);
void probe_trace(int phase);
void probe_shots(const std::string& name);
struct ProbeTally {
    ProbeVec first, last, low, high, before;
    double begun = 0, ended = 0, path = 0, turned = 0, jolt = 0;
    int seen = 0, reversals = 0, kind = 0;
    void add(double now, ProbeVec at, double turn);
};
void probe_census(bool on);
void probe_tally(const std::string& tag, const char* kind, const std::string& name, uint32_t id, const ProbeTally& t);
void probe_kick(ProbeVec link, ProbeVec speed);
