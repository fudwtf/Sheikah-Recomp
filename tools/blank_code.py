#!/usr/bin/env python3
import sys
from pathlib import Path

import recompile

FUNCTION = """
PPC_FUNC(fn_02000000) {
	PPC_ENTRY(0x02000000u)
	memset(ctx.r, 0, ctx.r[3]);
}
"""
TABLE = """
const PPCFuncEntry g_ppc_funcs[] = {{0x02000000u, fn_02000000}};
const uint32_t g_ppc_func_count = 1;
const PPCImportEntry g_ppc_imports[] = {{"", "", 0u, 0}};
const uint32_t g_ppc_import_count = 0;
const uint32_t g_ppc_entry = 0x02000000u;
const char g_ppc_rpx_sha256[] = "";
const uint32_t g_ppc_slot_addrs[] = {0u};
const uint32_t g_ppc_slot_count = 0;
uint8_t g_ppc_slot_on[1];
"""


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: blank_code.py <folder>\nWrites an empty stand-in for the recompiled game, enough to package a release.")
    out = Path(sys.argv[1])
    if (out / "table.cpp").exists():
        sys.exit(f"{out} already has recompiled code")
    out.mkdir(parents=True, exist_ok=True)
    (out / "functions.h").write_text('#pragma once\n#include "ppc_context.h"\n\nPPC_FUNC(fn_02000000);\n', encoding="utf-8")
    (out / "fn_0000.cpp").write_text(recompile.HEADER + FUNCTION, encoding="utf-8")
    (out / "table.cpp").write_text(recompile.HEADER + TABLE, encoding="utf-8")


if __name__ == "__main__":
    main()
