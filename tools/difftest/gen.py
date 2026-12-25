import os
import random
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import recompile as rc
import regflow as rf
import rpx as rpxmod

D_MEM = set(range(32, 56)) | {56, 57, 60, 61}
X_MEM = {23, 55, 87, 119, 279, 311, 343, 375, 151, 183, 215, 247, 407, 439,
         534, 662, 790, 918, 535, 567, 599, 631, 663, 695, 727, 759, 983,
         1014, 20, 150}
SKIP31 = {339, 371, 467, 4, 597, 725, 533, 661, 83, 146, 19, 144, 512, 310, 438,
          54, 86, 246, 278, 470, 982, 598, 854, 566, 20, 150}
SKIP63 = {583, 711, 38, 70, 134, 64}

def form_key(ins):
    op = ins >> 26
    if op == 31 or op == 63 or op == 19:
        return (op, (ins >> 1) & 0x3FF, ins & 1)
    if op == 59:
        return (op, (ins >> 1) & 31, ins & 1)
    if op == 4:
        xo = (ins >> 1) & 0x3FF
        if ((ins >> 1) & 0x3F) in (6, 7, 38, 39):
            return (op, "psqx", (ins >> 1) & 0x3F)
        if ((ins >> 1) & 31) >= 10:
            return (op, "a", (ins >> 1) & 31, ins & 1)
        return (op, xo, ins & 1)
    return (op,)

def wanted(ins):
    op = ins >> 26
    rd, ra, rb = (ins >> 21) & 31, (ins >> 16) & 31, (ins >> 11) & 31
    if op in (16, 18, 17, 2, 3, 0, 1, 5, 6, 9, 22, 30, 58, 62) or op > 63:
        return None
    if op == 19:
        xo = (ins >> 1) & 0x3FF
        if xo not in (0, 33, 129, 193, 225, 257, 289, 417, 449):
            return None
        return (0, 0, 0)
    if op == 31:
        xo = (ins >> 1) & 0x3FF
        if xo in SKIP31:
            return None
        if xo in X_MEM:
            if ra == 0 or rb == ra or (xo in (1014,) and False):
                return None
            return (1, ra, rb)
        return (0, 0, 0)
    if op == 63 and ((ins >> 1) & 0x3FF) in SKIP63:
        return None
    if op == 4 and ((ins >> 1) & 0x3F) in (6, 7, 38, 39):
        if ra == 0 or rb == ra:
            return None
        return (1, ra, rb)
    if op == 4 and ((ins >> 1) & 0x3FF) == 1014:
        if ra == 0 or rb == ra:
            return None
        return (1, ra, rb)
    if op in D_MEM or op in (46, 47):
        if ra == 0:
            return None
        if op in (46, 47) and ra >= rd:
            return None
        if op in (33, 35, 41, 43, 49, 51, 37, 39, 45, 47, 53, 55, 57, 61) and ra == rd and op not in (37, 39, 45, 53, 55, 61):
            return None
        return (2, ra, 0)
    return (0, 0, 0)

def fast_case(em, pc, ins, k, md):
    ko = 0
    if rf.is_fp(ins):
        body, ko, _ = rf.float_text(ins, k, md)
    else:
        body = em.plain(pc, ins, pc, pc + 4)
    toks = sorted(set(re.findall(r"\b(?:R_\d+|C_\d+|CTR_|[FS][01]_\d+)\b", body)))
    decl, seen, tail = [], set(), []
    for t in toks:
        name = "F" + t[1:] if t[0] == "S" else t
        bit = rc._tok_bit(name)
        _, mem, ty = rc._slot(bit.bit_length() - 1)
        decl.append(f"float {t} = (float){mem};" if t[0] == "S" else f"{ty} {t} = {mem};")
        if name in seen:
            continue
        seen.add(name)
        if ko & bit and "S" + name[1:] in toks:
            tail.append(f"{mem} = ppc_widen(S{name[1:]});")
        elif name in toks:
            tail.append(f"{mem} = {name};")
    return " ".join(decl + [body] + tail)

def main():
    path = sys.argv[1]
    per = int(sys.argv[2]) if len(sys.argv) > 2 and sys.argv[2].isdigit() else 48
    regcache = "--no-regcache" not in sys.argv
    fast = "--old" not in sys.argv
    out_dir = os.path.dirname(os.path.abspath(__file__))
    rpx = rpxmod.load(path)
    prog = rc.Program(rpx)
    ana = rc.Analysis(prog)
    ana.run()
    em = rf.FastEmitter(prog, ana, {}, []) if fast else rc.Emitter(prog, ana)
    rnd = random.Random(1234)
    buckets = {}
    seen = set()
    for s, e in [(s, ana.end_of(ana.ordered, i)) for i, s in enumerate(ana.ordered) if prog.is_code(s)]:
        for pc in range(s, e, 4):
            ins = prog.code.get(pc) if isinstance(prog.code, dict) else None
            if ins is None:
                try:
                    ins = prog.word(pc)
                except Exception:
                    continue
            if ins in seen or pc in prog.relocs or pc + 2 in prog.relocs:
                continue
            seen.add(ins)
            w = wanted(ins)
            if w is None:
                continue
            k = form_key(ins)
            b = buckets.setdefault(k, [])
            if len(b) < per:
                b.append((ins, pc, s, e, w))
            else:
                j = rnd.randrange(len(b) * 4)
                if j < len(b):
                    b[j] = (ins, pc, s, e, w)
    cases = [c for k in sorted(buckets, key=str) for c in buckets[k]]
    lines = ['#include "ppc_context.h"',
             '#include <cmath>', 'struct DtCase { uint32_t ins; uint8_t mem, ra, rb; void (*fn)(PPCContext&); };', '']
    n = 0
    done = []
    for ins, pc, s, e, w in cases if fast else []:
        if "ppc_unimplemented" in em.insn(pc, ins, s, e):
            continue
        op = ins >> 26
        variants = [(0, 0, 0)]
        if rf.is_fp(ins):
            exact = op in (4, 59)
            variants = [(0, 0 if exact else rf.FPR_ALL, 0), (rf.FPR_ALL, 0, 4), (0, 0, 4)]
        for k, md, flag in variants:
            lines.append(f"static void c{n}(PPCContext& ctx) {{ {fast_case(em, pc, ins, k, md)} }}")
            done.append((ins, (w[0] | flag, w[1], w[2])))
            n += 1
    if fast:
        cases = done
    for ins, pc, s, e, w in [] if fast else cases:
        try:
            body = em.insn(pc, ins, s, e)
        except Exception:
            continue
        if "goto" in body or "return" in body or "ppc_unimplemented" in body or "fn_" in body:
            continue
        if regcache:
            decl, texts = rc._regcache([(pc, body)], True)
            body = " ".join(decl + texts)
        lines.append(f"static void c{n}(PPCContext& ctx) {{ {body} }}")
        cases[n] = (ins, w)
        n += 1
    lines.append("extern const DtCase g_dt_cases[] = {")
    for i in range(n):
        ins, (m, ra, rb) = cases[i]
        lines.append(f"\t{{0x{ins:08X}u, {m}, {ra}, {rb}, c{i}}},")
    lines += ["};", f"extern const uint32_t g_dt_count = {n};", ""]
    with open(os.path.join(out_dir, "cases.cpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"difftest: {n} cases from {len(buckets)} instruction forms")

if __name__ == "__main__":
    main()
