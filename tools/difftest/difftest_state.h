#pragma once
#include <cstdint>
struct DtState {
    uint32_t r[32];
    uint64_t f0[32], f1[32];
    uint8_t cr[32];
    uint8_t ca, so, ov;
    uint32_t lr, ctr, fpscr, gqr[8], ip;
};
extern "C" void ref_step(DtState* s);
