#include "ppc_context.h"

uint8_t g_ppc_patched[kPPCPatchedSize];

extern "C" {
extern __attribute__((visibility("default"))) const PPCGame sheikah_game;
const PPCGame sheikah_game = {
    kPPCGameLayout, sizeof(PPCContext), g_ppc_funcs, g_ppc_imports, g_ppc_slot_addrs, g_ppc_slot_on, g_ppc_patched, g_ppc_rpx_sha256,
    g_ppc_func_count, g_ppc_import_count, g_ppc_slot_count, g_ppc_entry,
};
}
