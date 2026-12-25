#!/usr/bin/env python3
from __future__ import annotations

import argparse
import bisect
import hashlib
import os
import re
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rpx as rpxmod
from patch_sites import SITES

EXPECTED_SHA256 = "ba58da5b95ce929e005d058ceb08b9b2788d1ab2bbc8a6c189bbadca0bb34d30"

def s16(v: int) -> int:
    return v - 0x10000 if v & 0x8000 else v

def sext(v: int, bits: int) -> int:
    m = 1 << (bits - 1)
    return (v ^ m) - m

def mask32(mb: int, me: int) -> int:
    if mb <= me:
        m = ((0xFFFFFFFF >> mb) & (0xFFFFFFFF << (31 - me))) & 0xFFFFFFFF
    else:
        m = ((0xFFFFFFFF >> mb) | (0xFFFFFFFF << (31 - me))) & 0xFFFFFFFF
    return m

class Program:

    def __init__(self, rpx: rpxmod.Rpx):
        self.rpx = rpx
        self.code: dict[int, int] = {}
        self.code_ranges: list[tuple[int, int]] = []
        for sec in rpx.code_sections():
            words = struct.unpack(f">{sec.size // 4}I", sec.data[: sec.size // 4 * 4])
            for i, w in enumerate(words):
                self.code[sec.addr + i * 4] = w
            self.code_ranges.append((sec.addr, sec.addr + sec.size // 4 * 4))
        self.imports_by_addr = {imp.addr: (i, imp) for i, imp in enumerate(rpx.imports)}
        self.relocs: dict[int, tuple[int, int, int]] = {}
        syms = rpx.symbols
        for sec in rpx.sections:
            if not (sec.is_alloc and sec.size):
                continue
            for rl in rpx.relocs_for(sec):
                sym = syms[rl.sym]
                if sym.type == rpxmod.STT_SECTION and 0 < sym.shndx < len(rpx.sections):
                    sval = rpx.sections[sym.shndx].addr
                else:
                    sval = sym.value
                self.relocs[rl.offset] = (rl.type, (sval + rl.addend) & 0xFFFFFFFF, rl.sym)
        self.branch_override: dict[int, int] = {}
        for off, (typ, val, _sym) in self.relocs.items():
            word_addr = off & ~3
            if word_addr not in self.code:
                continue
            w = self.code[word_addr]
            if typ == rpxmod.R_PPC_ADDR16_LO:
                w = (w & 0xFFFF0000) | (val & 0xFFFF)
            elif typ == rpxmod.R_PPC_ADDR16_HI:
                w = (w & 0xFFFF0000) | (val >> 16)
            elif typ == rpxmod.R_PPC_ADDR16_HA:
                w = (w & 0xFFFF0000) | (((val + 0x8000) >> 16) & 0xFFFF)
            elif typ == rpxmod.R_PPC_ADDR32:
                w = val
            elif typ == rpxmod.R_PPC_REL24:
                delta = (val - word_addr) & 0xFFFFFFFF
                if delta >= 0x80000000:
                    delta -= 1 << 32
                if -0x2000000 <= delta < 0x2000000 and self.is_code(val):
                    w = (w & 0xFC000003) | (delta & 0x03FFFFFC)
                else:
                    self.branch_override[word_addr] = val
            else:
                continue
            self.code[word_addr] = w

    def is_code(self, addr: int) -> bool:
        return addr in self.code

    def read32(self, addr: int) -> int | None:
        sec = self.rpx.section_for(addr)
        if not sec or not sec.data:
            return None
        off = addr - sec.addr
        if off + 4 > len(sec.data):
            return None
        return struct.unpack_from(">I", sec.data, off)[0]

def branch_target(addr: int, ins: int) -> tuple[int | None, bool, bool]:
    op = ins >> 26
    if op == 18:
        li = sext(ins & 0x03FFFFFC, 26)
        tgt = li if ins & 2 else addr + li
        return tgt & 0xFFFFFFFF, bool(ins & 1), False
    if op == 16:
        bd = sext(ins & 0xFFFC, 16)
        tgt = bd if ins & 2 else addr + bd
        return tgt & 0xFFFFFFFF, bool(ins & 1), True
    return None, False, False

def is_terminator(ins: int) -> bool:
    op = ins >> 26
    if op == 18 and not ins & 1:
        return True
    if op == 19:
        xo = (ins >> 1) & 0x3FF
        bo = (ins >> 21) & 31
        if xo in (16, 528) and (bo & 0x14) == 0x14 and not ins & 1:
            return True
        if xo == 50:
            return True
    return False

def find_jump_table(prog: Program, addr: int, lo: int) -> list[int] | None:
    window = []
    a = addr - 4
    while a >= max(lo, addr - 4 * 24) and a in prog.code:
        window.append(a)
        a -= 4
    table = None
    count = None
    for wa in window[:8]:
        r = prog.relocs.get(wa + 2)
        if r and r[0] == rpxmod.R_PPC_ADDR16_LO and prog.is_code(r[1]) and addr < r[1] <= addr + 64:
            out, t = [], r[1]
            while prog.code.get(t, 0) >> 26 == 18 and not prog.code[t] & 3:
                out.append(t)
                t += 4
            if out:
                return out
    if not any(prog.code[wa] >> 26 == 31 and (prog.code[wa] >> 1) & 0x3FF == 23 for wa in window[:6]):
        return None
    for wa in window:
        r = prog.relocs.get(wa + 2)
        if r and r[0] in (rpxmod.R_PPC_ADDR16_LO,) and table is None:
            table = r[1]
        ins = prog.code[wa]
        if ins >> 26 == 10 and count is None:
            count = (ins & 0xFFFF) + 1
    if table is None or not (prog.rpx.section_for(table)):
        return None
    out = []
    i = 0
    limit = count if count is not None else 4096
    while i < limit:
        r = prog.relocs.get(table + i * 4)
        if not r or r[0] != rpxmod.R_PPC_ADDR32 or not prog.is_code(r[1]):
            break
        out.append(r[1])
        i += 1
    if count is not None and len(out) != count:
        return None if not out else out
    return out or None

class Analysis:
    def __init__(self, prog: Program):
        self.prog = prog
        self.starts: set[int] = set()
        self.jump_tables: dict[int, list[int]] = {}

    def run(self):
        prog = self.prog
        starts = self.starts
        starts.add(prog.rpx.entry)
        for lo, hi in prog.code_ranges:
            starts.add(lo)
        branches = []
        for a, ins in prog.code.items():
            if ins >> 26 not in (16, 18):
                continue
            tgt, link, cond = branch_target(a, ins)
            if tgt is not None and prog.is_code(tgt):
                if link and not cond:
                    starts.add(tgt)
                if not (link and tgt == a + 4):
                    branches.append((a, tgt))
        branches.sort()
        ptr_targets = set()
        for off, (typ, val, _s) in prog.relocs.items():
            if typ in (rpxmod.R_PPC_ADDR32, rpxmod.R_PPC_ADDR16_LO) and prog.is_code(val):
                ptr_targets.add(val)
        jt_entries = set()
        for a, ins in prog.code.items():
            if ins == 0x4E800420:
                tbl = find_jump_table(prog, a, a - 4 * 24)
                if tbl:
                    self.jump_tables[a] = tbl
                    jt_entries.update(tbl)
        for t in ptr_targets - jt_entries:
            starts.add(t)
        for lo, hi in prog.code_ranges:
            a = lo
            while a < hi:
                ins = prog.code[a]
                if is_terminator(ins):
                    n = a + 4
                    while n < hi and prog.code[n] == 0:
                        n += 4
                    if n != a + 4 and n < hi:
                        starts.add(n)
                a += 4
        for _ in range(16):
            ordered = sorted(starts)
            added = 0
            i, s, end = -1, 0, 0
            for a, tgt in branches:
                if a >= end:
                    i = bisect.bisect_right(ordered, a, max(i, 0)) - 1
                    s, end = ordered[i], self.end_of(ordered, i)
                if not (s <= tgt < end) and tgt not in starts:
                    starts.add(tgt)
                    added += 1
            ordered_s = sorted(starts)
            for bctr, tbl in self.jump_tables.items():
                i = bisect.bisect_right(ordered_s, bctr) - 1
                fs = ordered_s[i]
                fe = self.end_of(ordered_s, i)
                for t in tbl:
                    if not (fs <= t < fe) and t not in starts:
                        starts.add(t)
                        bisect.insort(ordered_s, t)
                        added += 1
            if not added:
                break
        self.ordered = sorted(starts)

    def end_of(self, ordered: list[int], i: int) -> int:
        s = ordered[i]
        nxt = ordered[i + 1] if i + 1 < len(ordered) else None
        for lo, hi in self.prog.code_ranges:
            if lo <= s < hi:
                return min(hi, nxt) if nxt is not None else hi
        return s + 4

def fname(a: int) -> str:
    return f"fn_{a:08X}"

CR_BITS = ["lt", "gt", "eq", "so"]

_CACHED = re.compile(r"ctx\.r\[(\d+)\]|ctx\.crb\[(\d+)\]|ctx\.f\[(\d+)\]\.ps([01])|ctx\.ctr\b")
_CR0 = re.compile(r"ctx\.cr0\(\(int32_t\)(ctx\.r\[\d+\])\);")
_CMP = re.compile(r"ctx\.cmp_([su])\((\d+), ([^,;]+), ([^,;]+)\);")
_FCMP = re.compile(r"ctx\.fcmp\((\d+), ([^,;]+), ([^,;]+)\);")
_TOK = r"(?:R_\d+|C_\d+|CTR_|F[01]_\d+)"
_LOCAL = re.compile(rf"\b{_TOK}\b")
_WRITE = re.compile(rf"\b({_TOK})\s*(?:=(?!=)|[-+*/%&|^]=|<<=|>>=|\+\+|--)|(?:\+\+|--)\s*({_TOK})\b")
_ESCAPE = re.compile(r"\b([A-Za-z_]\w*)\(ctx[,)][^;]*;(\s*return;)?|\bPPC_CALL_IC\([^;]*\);(\s*return;)?|\breturn;")
_PSQ = re.compile(r"ppc_psq_(load|store)\(ctx, (.*), (\d+), (\d+), (\d+)\);")
_GOTO = re.compile(r"goto L_([0-9A-F]{8});")
_CLEAN_CALL = re.compile(r"(?:ctx\.lr = 0x[0-9A-F]+u; )?\{ @F@ [^{}]*(?:\{[^{}]*\}[^{}]*)* @L@ \}")
_PURE = {"ppc_sraw", "ppc_fctiw", "ppc_lwarx", "ppc_mfspr"}
_LEFTOVER = ("ctx.r[", "ctx.crb[", "ctx.ctr", "ctx.f[", "ctx.cr0(", "ctx.cr1(", "ctx.cmp_", "ctx.fcmp(",
             "&R_", "&C_", "&CTR_", "&F0_", "&F1_")
_NSLOTS = 129
_ASSIGN = re.compile(rf"\s*({_TOK})\s*=(?!=)(.*)", re.S)
_BRANCHY = re.compile(r"\b(?:if|goto|switch|return)\b|@")


def _tok_bit(t: str) -> int:
    if t == "CTR_":
        return 1 << 64
    if t[0] == "R":
        return 1 << int(t[2:])
    if t[0] == "C":
        return 1 << (32 + int(t[2:]))
    return 1 << ((65 if t[1] == "0" else 97) + int(t[3:]))


def _slot(i: int) -> tuple[str, str, str]:
    if i < 32:
        return f"R_{i}", f"ctx.r[{i}]", "uint32_t"
    if i < 64:
        return f"C_{i - 32}", f"ctx.crb[{i - 32}]", "uint8_t"
    if i == 64:
        return "CTR_", "ctx.ctr", "uint32_t"
    if i < 97:
        return f"F0_{i - 65}", f"ctx.f[{i - 65}].ps0", "double"
    return f"F1_{i - 97}", f"ctx.f[{i - 97}].ps1", "double"


def _mask_of(text: str) -> int:
    m = 0
    for t in _LOCAL.findall(text):
        m |= _tok_bit(t)
    return m


def _writes_of(text: str) -> int:
    m = 0
    for x in _WRITE.finditer(text):
        m |= _tok_bit(x.group(1) or x.group(2))
    return m


def _flush(mask: int) -> str:
    return " ".join(f"{_slot(i)[1]} = {_slot(i)[0]};" for i in range(_NSLOTS) if mask >> i & 1)


def _reload(mask: int) -> str:
    return " ".join(f"{_slot(i)[0]} = {_slot(i)[1]};" for i in range(_NSLOTS) if mask >> i & 1)


def _expand_cr(s: str) -> str:
    def cr0(m):
        r = m.group(1)
        return (f"ctx.crb[0] = (int32_t){r} < 0; ctx.crb[1] = (int32_t){r} > 0; "
                f"ctx.crb[2] = {r} == 0; ctx.crb[3] = ctx.so;")

    def cmp(m):
        t = "int32_t" if m.group(1) == "s" else "uint32_t"
        f = int(m.group(2)) * 4
        return (f"{{ {t} a_ = {m.group(3)}, b_ = {m.group(4)}; ctx.crb[{f}] = a_ < b_; "
                f"ctx.crb[{f + 1}] = a_ > b_; ctx.crb[{f + 2}] = a_ == b_; ctx.crb[{f + 3}] = ctx.so; }}")

    def fcmp(m):
        f = int(m.group(1)) * 4
        return (f"{{ double a_ = {m.group(2)}, b_ = {m.group(3)}; bool un_ = std::isnan(a_) || std::isnan(b_); "
                f"ctx.crb[{f}] = !un_ && a_ < b_; ctx.crb[{f + 1}] = !un_ && a_ > b_; "
                f"ctx.crb[{f + 2}] = !un_ && a_ == b_; ctx.crb[{f + 3}] = un_; "
                f"ctx.fpscr = (ctx.fpscr & ~0xF000u) | ((uint32_t)ctx.crb[{f}] << 15) | "
                f"((uint32_t)ctx.crb[{f + 1}] << 14) | ((uint32_t)ctx.crb[{f + 2}] << 13) | "
                f"((uint32_t)un_ << 12); }}")

    s = _CR0.sub(cr0, s)
    s = _CMP.sub(cmp, s)
    s = _FCMP.sub(fcmp, s)
    return s.replace("ctx.cr1();", "ctx.crb[4] = (ctx.fpscr >> 31) & 1; ctx.crb[5] = (ctx.fpscr >> 30) & 1; "
                                   "ctx.crb[6] = (ctx.fpscr >> 29) & 1; ctx.crb[7] = (ctx.fpscr >> 28) & 1;")


def _localize(s: str) -> str:
    s = _expand_cr(s)
    s = _CACHED.sub(lambda m: f"R_{m.group(1)}" if m.group(1) is not None else
                    f"C_{m.group(2)}" if m.group(2) is not None else
                    f"F{m.group(4)}_{m.group(3)}" if m.group(3) is not None else "CTR_", s)
    for bad in _LEFTOVER:
        if bad in s:
            raise ValueError(f"register cache: unhandled '{bad}' in: {s}")
    if "ctx.set_cr(" in s:
        s = f"@F@ {s} @L@"
    elif "ctx.get_cr()" in s:
        s = f"@F@ {s}"

    def esc(m: re.Match) -> str:
        if m.group(0) == "return;":
            return "{ @F@ return; }"
        ret = m.group(2) or m.group(3)
        call = m.group(0)[:len(m.group(0)) - len(ret)] if ret else m.group(0)
        if m.group(1) in _PURE:
            return call + (" { @F@ return; }" if ret else "")
        if m.group(1) in ("ppc_psq_load", "ppc_psq_store"):
            p = _PSQ.fullmatch(call)
            if not p:
                raise ValueError(f"register cache: unexpected paired-single call: {call}")
            n = p.group(3)
            if p.group(1) == "load":
                call = f"{{ {call} F0_{n} = ctx.f[{n}].ps0; F1_{n} = ctx.f[{n}].ps1; }}"
            else:
                call = f"{{ ctx.f[{n}].ps0 = F0_{n}; ctx.f[{n}].ps1 = F1_{n}; {call} }}"
            return call + (" { @F@ return; }" if ret else "")
        pre = s[:m.start()].rstrip()
        if pre and pre[-1] not in ";{}:)]" and not pre.endswith("else"):
            raise ValueError(f"register cache: call inside an expression: {s}")
        if ret:
            return f"{{ @F@ {call} return; }}"
        return f"{{ @F@ {call} @L@ }}"

    return _ESCAPE.sub(esc, s)


def _use_kill(text: str) -> tuple[int, int]:
    if _BRANCHY.search(text):
        return _mask_of(text), 0
    use = kill = 0
    for stmt in text.replace("{", ";").replace("}", ";").split(";"):
        m = _ASSIGN.fullmatch(stmt)
        if m:
            use |= _mask_of(m.group(2)) & ~kill
            kill |= _mask_of(m.group(1))
        else:
            use |= _mask_of(stmt) & ~kill
    return use, kill


def _regcache(lines: list[tuple[int | None, str]], falls_off: bool) -> list[str]:
    idx = {a: i for i, (a, _) in enumerate(lines) if a is not None}
    n = len(lines)
    texts = [_localize(t) for _, t in lines]
    appear = [_mask_of(t) for t in texts]
    uk = [_use_kill(t) for t in texts]
    writes = [_writes_of(t) for t in texts]
    clean = [bool(_CLEAN_CALL.fullmatch(t)) for t in texts]
    succ = []
    for i, t in enumerate(texts):
        s = {idx[int(g, 16)] for g in _GOTO.findall(t) if int(g, 16) in idx}
        if i + 1 < n:
            s.add(i + 1)
        succ.append(s)
    preds = [[] for _ in range(n)]
    for i, s in enumerate(succ):
        for j in s:
            preds[j].append(i)
    din = [0] * n
    dout = [0] * n
    changed = True
    while changed:
        changed = False
        for i in range(n):
            v = 0
            for p in preds[i]:
                v |= dout[p]
            o = writes[i] if clean[i] else v | writes[i]
            if v != din[i] or o != dout[i]:
                din[i], dout[i] = v, o
                changed = True
    use = [uk[i][0] | (din[i] | writes[i] if "@F@" in t else 0) for i, t in enumerate(texts)]
    exit_use = dout[-1] if n and falls_off else 0
    live = [0] * n
    changed = True
    while changed:
        changed = False
        for i in range(n - 1, -1, -1):
            v = exit_use if i == n - 1 else 0
            for j in succ[i]:
                v |= live[j]
            v = use[i] | (v & ~uk[i][1])
            if v != live[i]:
                live[i] = v
                changed = True
    out = []
    used = 0
    for i, t in enumerate(texts):
        used |= appear[i]
        if "@" in t:
            after = exit_use if i == n - 1 else 0
            for j in succ[i]:
                after |= live[j]
            t = t.replace("@F@", _flush(din[i] | writes[i])).replace("@L@", _reload(after | appear[i]))
        out.append(t)
    tail = _flush(dout[-1]) if n and falls_off else ""
    if tail:
        out.append(tail)
    decl = [f"{_slot(i)[2]} {_slot(i)[0]} = {_slot(i)[1]};" for i in range(_NSLOTS) if used >> i & 1]
    return decl, out


_LEAF_MAX = 12


def leaf_functions(prog: Program, ana: Analysis, funcs: list[tuple[int, int]], slots: dict[int, int]) -> set[int]:
    leaves = set()
    for s, e in funcs:
        if (e - s) // 4 > _LEAF_MAX or e <= s:
            continue
        ok = is_terminator(prog.code.get(e - 4, 0))
        for a in range(s, e, 4):
            if not ok:
                break
            ins = prog.code.get(a)
            if ins is None or a in slots or a in ana.jump_tables:
                ok = False
                break
            op = ins >> 26
            tgt, link, _ = branch_target(a, ins)
            if tgt is not None:
                tgt = prog.branch_override.get(a, tgt) if op == 18 else tgt
                ok = not link and s <= tgt < e
            elif op == 19:
                xo = (ins >> 1) & 0x3FF
                ok = not (xo == 16 and ins & 1) and xo not in (50, 528)
            elif op in (3, 17) or (op == 31 and ((ins >> 1) & 0x3FF) == 4):
                ok = False
        if ok:
            leaves.add(s)
    return leaves


class Emitter:
    def __init__(self, prog: Program, ana: Analysis, slots: dict[int, int] | None = None, regcache: bool = True):
        self.prog = prog
        self.ana = ana
        self.slots = slots or {}
        self.tick = lambda x: None
        self.regcache = regcache
        self.unknown: dict[str, int] = {}
        self.leaves: dict[int, int] = {}
        self._leaf_body: dict[int, list[tuple[int, str, bool]]] = {}
        self._site = 0

    def inline_leaf(self, tgt: int) -> str:
        body = self._leaf_body.get(tgt)
        if body is None:
            s, e = tgt, self.leaves[tgt]
            labels = set()
            for a in range(s, e, 4):
                t, link, _ = branch_target(a, self.prog.code[a])
                if t is not None and s <= t < e and not link:
                    labels.add(t)
            body = [(a, self.insn(a, self.prog.code[a], s, e), a in labels) for a in range(s, e, 4)]
            for _, text, _ in body:
                for m in _ESCAPE.finditer(text):
                    if m.group(0) != "return;" and m.group(1) not in _PURE:
                        body = []
                if "ctx.get_cr()" in text or "ctx.set_cr(" in text:
                    body = []
            self._leaf_body[tgt] = body
        if not body:
            return f"{fname(tgt)}(ctx);"
        self._site += 1
        n = self._site
        parts = []
        for a, text, label in body:
            if label:
                parts.append(f"L_{a:08X}_{n}:;")
            text = re.sub(r"\bgoto L_([0-9A-F]{8});", rf"goto L_\1_{n};", text)
            parts.append(re.sub(r"\breturn;", f"goto LR_{n};", text))
        parts.append(f"LR_{n}:;")
        return f"if (PPC_PATCHED(0x{tgt:08X}u)) [[unlikely]] {{ {fname(tgt)}(ctx); }} else {{ {' '.join(parts)} }}"

    @staticmethod
    def ra0(ra: int) -> str:
        return "0u" if ra == 0 else f"ctx.r[{ra}]"

    def ea_d(self, ra: int, d: int) -> str:
        if ra == 0:
            return f"0x{d & 0xFFFFFFFF:X}u"
        return f"(ctx.r[{ra}] + 0x{d & 0xFFFFFFFF:X}u)" if d else f"ctx.r[{ra}]"

    def ea_x(self, ra: int, rb: int) -> str:
        if ra == 0:
            return f"ctx.r[{rb}]"
        return f"(ctx.r[{ra}] + ctx.r[{rb}])"

    @staticmethod
    def rc(ins: int, reg: str) -> str:
        return f" ctx.cr0((int32_t){reg});" if ins & 1 else ""

    def cond_expr(self, bo: int, bi: int) -> tuple[str, str]:
        pre = ""
        conds = []
        if not bo & 4:
            pre = "ctx.ctr--; "
            conds.append("ctx.ctr == 0" if bo & 2 else "ctx.ctr != 0")
        if not bo & 16:
            conds.append(f"{'' if bo & 8 else '!'}ctx.crb[{bi}]")
        return pre, " && ".join(conds) if conds else "true"

    def call_target(self, tgt: int, pc: int) -> str:
        imp = self.prog.imports_by_addr.get(tgt)
        if imp is not None:
            return f"ppc_call_import(ctx, {imp[0]});"
        if tgt in self.leaves:
            return self.inline_leaf(tgt)
        if tgt in self.ana.starts:
            return f"{fname(tgt)}(ctx);"
        return f"ppc_call_indirect(ctx, 0x{tgt:08X}u);"

    def function(self, start: int, end: int, out: list[str]):
        self._site = 0
        prog = self.prog
        labels = set()
        for a in range(start, end, 4):
            ins = prog.code[a]
            tgt, link, cond = branch_target(a, ins)
            if tgt is not None and start <= tgt < end and not link:
                labels.add(tgt)
            if a in self.ana.jump_tables:
                for t in self.ana.jump_tables[a]:
                    if start <= t < end:
                        labels.add(t)
        out.append(f"PPC_FUNC({fname(start)}) {{")
        out.append(f"\tPPC_ENTRY(0x{start:08X}u)")
        body_lines: list[tuple[int | None, str]] = []
        last_ins = None
        for a in range(start, end, 4):
            ins = prog.code[a]
            last_ins = ins
            body = self.insn(a, ins, start, end)
            if a in self.slots:
                k = self.slots[a]
                body = f"if (g_ppc_slot_on[{k}]) [[unlikely]] ppc_slot_exec(ctx, {k}); else {{ {body} }}"
            body_lines.append((a, body))
        if last_ins is None or not is_terminator(last_ins):
            if end in self.ana.starts and prog.is_code(end):
                body_lines.append((None, f"{fname(end)}(ctx); return;"))
        if self.regcache:
            falls_off = bool(body_lines) and body_lines[-1][0] is not None and not is_terminator(last_ins)
            decl, texts = _regcache(body_lines, falls_off)
            if decl:
                out.append("\t" + " ".join(decl))
        else:
            texts = [t for _, t in body_lines]
        for i, t in enumerate(texts):
            a = body_lines[i][0] if i < len(body_lines) else None
            if a in labels:
                out.append(f"L_{a:08X}:")
            out.append("\t" + t)
        out.append("}")
        out.append("")

    def jump(self, tgt: int, start: int, end: int, pc: int) -> str:
        if start <= tgt < end:
            return f"{{ ppc_reread(); goto L_{tgt:08X}; }}" if tgt <= pc else f"goto L_{tgt:08X};"
        return f"{{ {self.call_target(tgt, pc)} return; }}"

    def insn(self, pc: int, ins: int, start: int, end: int) -> str:
        return self._insn(pc, ins, start, end)

    def _insn(self, pc: int, ins: int, start: int, end: int) -> str:
        op = ins >> 26
        rd = (ins >> 21) & 31
        ra = (ins >> 16) & 31
        rb = (ins >> 11) & 31
        rc_ = (ins >> 6) & 31
        simm = s16(ins & 0xFFFF)
        uimm = ins & 0xFFFF
        R = lambda n: f"ctx.r[{n}]"
        reloc = self.prog.relocs.get(pc)

        if op == 18:
            tgt, link, _ = branch_target(pc, ins)
            tgt = self.prog.branch_override.get(pc, tgt)
            if link:
                if tgt == pc + 4:
                    return f"ctx.lr = 0x{pc + 4:08X}u;"
                return f"ctx.lr = 0x{pc + 4:08X}u; {self.call_target(tgt, pc)}"
            return self.jump(tgt, start, end, pc)
        if op == 16:
            tgt, link, _ = branch_target(pc, ins)
            bo, bi = rd, ra
            pre, cond = self.cond_expr(bo, bi)
            if link:
                if tgt == pc + 4:
                    return f"{pre}ctx.lr = 0x{pc + 4:08X}u;"
                return f"{pre}if ({cond}) {{ ctx.lr = 0x{pc + 4:08X}u; {self.call_target(tgt, pc)} }}"
            return f"{pre}if ({cond}) {self.jump(tgt, start, end, pc)}"
        if op == 19:
            xo = (ins >> 1) & 0x3FF
            if xo == 16:
                bo, bi = rd, ra
                pre, cond = self.cond_expr(bo, bi)
                if ins & 1:
                    body = f"{{ uint32_t t = ctx.lr; ctx.lr = 0x{pc + 4:08X}u; PPC_CALL_IC(t); }}"
                else:
                    body = "return;"
                return f"{pre}if ({cond}) {body}" if cond != "true" else f"{pre}{body}"
            if xo == 528:
                bo, bi = rd, ra
                pre, cond = self.cond_expr(bo, bi)
                if ins & 1:
                    body = f"{{ ctx.lr = 0x{pc + 4:08X}u; PPC_CALL_IC(ctx.ctr); }}"
                elif pc in self.ana.jump_tables:
                    cases = " ".join(
                        f"case 0x{t:08X}u: goto L_{t:08X};"
                        for t in dict.fromkeys(self.ana.jump_tables[pc]) if start <= t < end)
                    body = f"switch (ctx.ctr) {{ {cases} default: PPC_CALL_IC(ctx.ctr); return; }}"
                else:
                    body = "{ PPC_CALL_IC(ctx.ctr); return; }"
                return f"{pre}if ({cond}) {body}" if cond != "true" else f"{pre}{body}"
            if xo == 0:
                d, s = rd >> 2, ra >> 2
                return " ".join(f"ctx.crb[{d*4+i}] = ctx.crb[{s*4+i}];" for i in range(4))
            crops = {257: "{a} & {b}", 129: "{a} & !{b}", 289: "!({a} ^ {b})", 225: "!({a} & {b})",
                     33: "!({a} | {b})", 449: "{a} | {b}", 417: "{a} | !{b}", 193: "{a} ^ {b}"}
            if xo in crops:
                expr = crops[xo].format(a=f"ctx.crb[{ra}]", b=f"ctx.crb[{rb}]")
                return f"ctx.crb[{rd}] = ({expr}) & 1;"
            if xo == 150:
                return ";"
            if xo == 50:
                return "ppc_rfi(ctx); return;"
        if op == 14:
            return f"{R(rd)} = {self.ra0(ra)} + 0x{simm & 0xFFFFFFFF:X}u;"
        if op == 15:
            return f"{R(rd)} = {self.ra0(ra)} + 0x{(uimm << 16) & 0xFFFFFFFF:X}u;"
        if op == 24:
            return f"{R(ra)} = {R(rd)} | 0x{uimm:X}u;" if ins else ";"
        if op == 25:
            return f"{R(ra)} = {R(rd)} | 0x{uimm << 16:X}u;"
        if op == 26:
            return f"{R(ra)} = {R(rd)} ^ 0x{uimm:X}u;"
        if op == 27:
            return f"{R(ra)} = {R(rd)} ^ 0x{uimm << 16:X}u;"
        if op == 28:
            return f"{R(ra)} = {R(rd)} & 0x{uimm:X}u; ctx.cr0((int32_t){R(ra)});"
        if op == 29:
            return f"{R(ra)} = {R(rd)} & 0x{uimm << 16:X}u; ctx.cr0((int32_t){R(ra)});"
        if op == 7:
            return f"{R(rd)} = (uint32_t)((int32_t){R(ra)} * {simm});"
        if op == 8:
            return (f"{{ uint64_t t = (uint64_t)(uint32_t)~{R(ra)} + 0x{simm & 0xFFFFFFFF:X}ull + 1; "
                    f"ctx.ca = (uint8_t)(t >> 32); {R(rd)} = (uint32_t)t; }}")
        if op in (12, 13):
            rcs = f" ctx.cr0((int32_t){R(rd)});" if op == 13 else ""
            return (f"{{ uint64_t t = (uint64_t){R(ra)} + 0x{simm & 0xFFFFFFFF:X}ull; "
                    f"ctx.ca = (uint8_t)(t >> 32); {R(rd)} = (uint32_t)t;{rcs} }}")
        if op == 11:
            return f"ctx.cmp_s({rd >> 2}, (int32_t){R(ra)}, {simm});"
        if op == 10:
            return f"ctx.cmp_u({rd >> 2}, {R(ra)}, 0x{uimm:X}u);"
        if op in (20, 21, 23):
            sh, mb, me = rb, rc_, (ins >> 1) & 31
            m = mask32(mb, me)
            rot = f"rotl32({R(rd)}, {sh})" if op != 23 else f"rotl32({R(rd)}, {R(rb)} & 31)"
            if op == 21 and sh == 0:
                rot = R(rd)
            if op == 20:
                s = f"{R(ra)} = ({rot} & 0x{m:08X}u) | ({R(ra)} & 0x{(~m) & 0xFFFFFFFF:08X}u);"
            else:
                s = f"{R(ra)} = {rot} & 0x{m:08X}u;" if m != 0xFFFFFFFF else f"{R(ra)} = {rot};"
            return s + self.rc(ins, R(ra))
        if op == 17:
            return f"ppc_syscall(ctx, 0x{pc:08X}u);"
        if op in (2, 3):
            if op == 3:
                return f"ppc_tw(ctx, {rd}, {R(ra)}, 0x{simm & 0xFFFFFFFF:X}u, 0x{pc:08X}u);"
            return ";"
        if 32 <= op <= 55:
            return self.loadstore(op, rd, ra, simm)
        if op in (56, 57, 60, 61):
            w = (ins >> 15) & 1
            i = (ins >> 12) & 7
            d = sext(ins & 0xFFF, 12)
            ea = self.ea_d(ra, d)
            if op in (56, 57):
                s = f"ppc_psq_load(ctx, {ea}, {rd}, {w}, {i});"
            else:
                s = f"ppc_psq_store(ctx, {ea}, {rd}, {w}, {i});"
            if op in (57, 61):
                s = f"{{ uint32_t ea = {ea}; {s.replace(ea, 'ea')} {R(ra)} = ea; }}"
            return s
        if op == 31:
            return self.op31(pc, ins, rd, ra, rb)
        if op in (59, 63, 4):
            fn = {59: self.op59, 63: self.op63, 4: self.op4}[op]
            return fn(ins, rd, ra, rb, rc_)
        return self.unk(pc, ins)

    def unk(self, pc: int, ins: int) -> str:
        key = f"op{ins >> 26}/{(ins >> 1) & 0x3FF}"
        self.unknown[key] = self.unknown.get(key, 0) + 1
        return f"ppc_unimplemented(ctx, 0x{pc:08X}u, 0x{ins:08X}u);"

    def loadstore(self, op: int, rd: int, ra: int, d: int) -> str:
        ea = self.ea_d(ra, d)
        upd = op in (33, 35, 37, 39, 41, 43, 45, 49, 51, 53, 55)
        e = "ea" if upd else ea
        R = f"ctx.r[{rd}]"
        body = {
            32: f"{R} = rd32({e});", 33: f"{R} = rd32({e});",
            34: f"{R} = rd8({e});", 35: f"{R} = rd8({e});",
            36: f"wr32({e}, {R});", 37: f"wr32({e}, {R});",
            38: f"wr8({e}, (uint8_t){R});", 39: f"wr8({e}, (uint8_t){R});",
            40: f"{R} = rd16({e});", 41: f"{R} = rd16({e});",
            42: f"{R} = (uint32_t)(int32_t)(int16_t)rd16({e});",
            43: f"{R} = (uint32_t)(int32_t)(int16_t)rd16({e});",
            44: f"wr16({e}, (uint16_t){R});", 45: f"wr16({e}, (uint16_t){R});",
            46: "{ uint32_t ea_ = " + e + "; " + " ".join(
                f"ctx.r[{r}] = rd32(ea_ + {4 * i}u);" for i, r in enumerate(range(rd, 32))) + " }",
            47: "{ uint32_t ea_ = " + e + "; " + " ".join(
                f"wr32(ea_ + {4 * i}u, ctx.r[{r}]);" for i, r in enumerate(range(rd, 32))) + " }",
            48: f"ctx.f[{rd}].ps0 = ctx.f[{rd}].ps1 = rdf32d({e});",
            49: f"ctx.f[{rd}].ps0 = ctx.f[{rd}].ps1 = rdf32d({e});",
            50: f"ctx.f[{rd}].ps0 = rdf64({e});", 51: f"ctx.f[{rd}].ps0 = rdf64({e});",
            52: f"wrf32d({e}, ctx.f[{rd}].ps0);", 53: f"wrf32d({e}, ctx.f[{rd}].ps0);",
            54: f"wrf64({e}, ctx.f[{rd}].ps0);", 55: f"wrf64({e}, ctx.f[{rd}].ps0);",
        }[op]
        if upd:
            return f"{{ uint32_t ea = {ea}; {body} ctx.r[{ra}] = ea; }}"
        return body

    def op31(self, pc: int, ins: int, rd: int, ra: int, rb: int) -> str:
        xo = (ins >> 1) & 0x3FF
        xo9 = xo & 0x1FF
        R = lambda n: f"ctx.r[{n}]"
        rc = self.rc
        D, A, B = R(rd), R(ra), R(rb)
        arith = {
            266: f"{D} = {A} + {B};",
            40: f"{D} = {B} - {A};",
            104: f"{D} = (uint32_t)(-(int32_t){A});",
            235: f"{D} = (uint32_t)((int32_t){A} * (int32_t){B});",
            75: f"{D} = (uint32_t)(((int64_t)(int32_t){A} * (int32_t){B}) >> 32);",
            11: f"{D} = (uint32_t)(((uint64_t){A} * {B}) >> 32);",
            491: f"{D} = ppc_divw({A}, {B});",
            459: f"{D} = {B} ? {A} / {B} : 0u;",
            10: f"{{ uint64_t t = (uint64_t){A} + {B}; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            8: f"{{ uint64_t t = (uint64_t)(uint32_t)~{A} + {B} + 1; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            138: f"{{ uint64_t t = (uint64_t){A} + {B} + ctx.ca; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            136: f"{{ uint64_t t = (uint64_t)(uint32_t)~{A} + {B} + ctx.ca; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            202: f"{{ uint64_t t = (uint64_t){A} + ctx.ca; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            200: f"{{ uint64_t t = (uint64_t)(uint32_t)~{A} + ctx.ca; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            234: f"{{ uint64_t t = (uint64_t){A} + ctx.ca + 0xFFFFFFFFull; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
            232: f"{{ uint64_t t = (uint64_t)(uint32_t)~{A} + ctx.ca + 0xFFFFFFFFull; ctx.ca = (uint8_t)(t >> 32); {D} = (uint32_t)t; }}",
        }
        if xo9 in arith and xo9 not in (11, 75) or xo in (11, 75):
            k = xo if xo in (11, 75) else xo9
            if k in arith:
                return arith[k] + rc(ins, D)
        S = D
        logic = {
            28: f"{A} = {S} & {B};", 60: f"{A} = {S} & ~{B};", 444: f"{A} = {S} | {B};",
            412: f"{A} = {S} | ~{B};", 316: f"{A} = {S} ^ {B};", 124: f"{A} = ~({S} | {B});",
            476: f"{A} = ~({S} & {B});", 284: f"{A} = ~({S} ^ {B});",
            954: f"{A} = (uint32_t)(int32_t)(int8_t){S};", 922: f"{A} = (uint32_t)(int32_t)(int16_t){S};",
            26: f"{A} = {S} ? (uint32_t)__builtin_clz({S}) : 32u;",
            24: f"{A} = ({B} & 0x20) ? 0u : {S} << ({B} & 31);",
            536: f"{A} = ({B} & 0x20) ? 0u : {S} >> ({B} & 31);",
            792: f"{A} = ppc_sraw(ctx, {S}, {B} & 63);",
            824: f"{A} = ppc_sraw(ctx, {S}, {rb});",
        }
        if xo in logic:
            if xo == 444 and rd == rb:
                return f"{A} = {S};" + rc(ins, A)
            return logic[xo] + rc(ins, A)
        if xo == 0:
            return f"ctx.cmp_s({rd >> 2}, (int32_t){A}, (int32_t){B});"
        if xo == 32:
            return f"ctx.cmp_u({rd >> 2}, {A}, {B});"
        ex = self.ea_x(ra, rb)
        loads = {23: "{d} = rd32({e});", 87: "{d} = rd8({e});", 279: "{d} = rd16({e});",
                 343: "{d} = (uint32_t)(int32_t)(int16_t)rd16({e});",
                 534: "{d} = __builtin_bswap32(rd32({e}));",
                 790: "{d} = __builtin_bswap16(rd16({e}));",
                 151: "wr32({e}, {d});", 215: "wr8({e}, (uint8_t){d});",
                 407: "wr16({e}, (uint16_t){d});",
                 662: "wr32({e}, __builtin_bswap32({d}));",
                 918: "wr16({e}, __builtin_bswap16((uint16_t){d}));",
                 535: "ctx.f[{n}].ps0 = ctx.f[{n}].ps1 = rdf32d({e});",
                 599: "ctx.f[{n}].ps0 = rdf64({e});",
                 663: "wrf32d({e}, ctx.f[{n}].ps0);",
                 727: "wrf64({e}, ctx.f[{n}].ps0);",
                 983: "wr32({e}, (uint32_t)f64bits(ctx.f[{n}].ps0));"}
        upd = {55: 23, 119: 87, 311: 279, 375: 343, 183: 151, 247: 215, 439: 407,
               567: 535, 631: 599, 695: 663, 759: 727}
        if xo in loads:
            return loads[xo].format(d=D, e=ex, n=rd)
        if xo in upd:
            body = loads[upd[xo]].format(d=D, e="ea", n=rd)
            return f"{{ uint32_t ea = {ex}; {body} {A} = ea; }}"
        if xo == 20:
            return f"{D} = ppc_lwarx(ctx, {ex});"
        if xo == 150:
            return f"ppc_stwcx(ctx, {ex}, {D});"
        if xo == 339 or xo == 371:
            spr = ((ins >> 16) & 31) | (((ins >> 11) & 31) << 5)
            if spr == 8:
                return f"{D} = ctx.lr;"
            if spr == 9:
                return f"{D} = ctx.ctr;"
            if spr == 1:
                return f"{D} = ctx.get_xer();"
            if 912 <= spr <= 919:
                return f"{D} = ctx.gqr[{spr - 912}];"
            if spr in (268, 269):
                return f"{D} = ppc_mftb({1 if spr == 269 else 0});"
            return f"{D} = ppc_mfspr(ctx, {spr});"
        if xo == 467:
            spr = ((ins >> 16) & 31) | (((ins >> 11) & 31) << 5)
            if spr == 8:
                return f"ctx.lr = {D};"
            if spr == 9:
                return f"ctx.ctr = {D};"
            if spr == 1:
                return f"ctx.set_xer({D});"
            if 912 <= spr <= 919:
                return f"ctx.gqr[{spr - 912}] = {D};"
            return f"ppc_mtspr(ctx, {spr}, {D});"
        if xo == 19:
            return f"{D} = ctx.get_cr();"
        if xo == 144:
            crm = (ins >> 12) & 0xFF
            return f"ctx.set_cr({D}, 0x{crm:02X}u);"
        if xo == 512:
            f = rd >> 2
            return (f"ctx.crb[{f*4}] = ctx.so; ctx.crb[{f*4+1}] = ctx.ov; ctx.crb[{f*4+2}] = ctx.ca; "
                    f"ctx.crb[{f*4+3}] = 0; ctx.so = ctx.ov = ctx.ca = 0;")
        if xo == 83:
            return f"{D} = ctx.msr;"
        if xo == 146:
            return f"ctx.msr = {D};"
        if xo in (598, 854):
            return "ppc_sync();"
        if xo in (54, 86):
            return f"ppc_flush_line({ex});"
        if xo in (246, 278, 470, 982, 566):
            return ";"
        if xo == 1014:
            return f"ppc_dcbz({ex});"
        if xo == 4:
            return f"ppc_tw(ctx, {rd}, {A}, {B}, 0x{pc:08X}u);"
        if xo == 597:
            return f"ppc_lswi(ctx, {rd}, {self.ra0(ra)}, {rb or 32});"
        if xo == 725:
            return f"ppc_stswi(ctx, {rd}, {self.ra0(ra)}, {rb or 32});"
        if xo == 533:
            return f"ppc_lswi(ctx, {rd}, {ex}, ctx.xer_bc & 0x7F);"
        if xo == 661:
            return f"ppc_stswi(ctx, {rd}, {ex}, ctx.xer_bc & 0x7F);"
        if xo == 310:
            return f"{D} = rd32({ex});"
        if xo == 438:
            return f"wr32({ex}, {D});"
        return self.unk(pc, ins)

    def fres(self, ins: int, d: int, expr: str, single: bool) -> str:
        if single:
            s = f"{{ double t = (double)(float)({expr}); ctx.f[{d}].ps0 = ctx.f[{d}].ps1 = t; }}"
        else:
            s = f"ctx.f[{d}].ps0 = {expr};"
        if ins & 1:
            s += " ctx.cr1();"
        return s

    def op59(self, ins: int, d: int, a: int, b: int, c: int) -> str:
        xo = (ins >> 1) & 31
        F = lambda n: f"ctx.f[{n}].ps0"
        if xo == 24:
            s = f"{{ double t = ppc_fres({F(b)}); ctx.f[{d}].ps0 = ctx.f[{d}].ps1 = t; }}"
            return s + (" ctx.cr1();" if ins & 1 else "")
        C = f"round25({F(c)})"
        ex = {18: f"{F(a)} / {F(b)}", 20: f"{F(a)} - {F(b)}", 21: f"{F(a)} + {F(b)}",
              22: f"sqrt({F(b)})", 25: f"{F(a)} * {C}",
              28: f"ppc_fma({F(a)}, {C}, -{F(b)})", 29: f"ppc_fma({F(a)}, {C}, {F(b)})",
              30: f"-ppc_fma({F(a)}, {C}, -{F(b)})", 31: f"-ppc_fma({F(a)}, {C}, {F(b)})"}
        if xo in ex:
            return self.fres(ins, d, ex[xo], True)
        return self.unk(0, ins)

    def op63(self, ins: int, d: int, a: int, b: int, c: int) -> str:
        xo5 = (ins >> 1) & 31
        xo = (ins >> 1) & 0x3FF
        F = lambda n: f"ctx.f[{n}].ps0"
        if xo5 >= 18 and xo5 not in (19, 27):
            ex = {18: f"{F(a)} / {F(b)}", 20: f"{F(a)} - {F(b)}", 21: f"{F(a)} + {F(b)}",
                  22: f"sqrt({F(b)})", 23: f"({F(a)} >= 0.0 ? {F(c)} : {F(b)})",
                  25: f"{F(a)} * {F(c)}", 26: f"ppc_frsqrte({F(b)})", 24: f"ppc_fres({F(b)})",
                  28: f"ppc_fma({F(a)}, {F(c)}, -{F(b)})", 29: f"ppc_fma({F(a)}, {F(c)}, {F(b)})",
                  30: f"-ppc_fma({F(a)}, {F(c)}, -{F(b)})", 31: f"-ppc_fma({F(a)}, {F(c)}, {F(b)})"}
            if xo5 in ex:
                return self.fres(ins, d, ex[xo5], False)
        if xo == 0 or xo == 32:
            return f"ctx.fcmp({d >> 2}, {F(a)}, {F(b)});"
        if xo == 12:
            return self.fres(ins, d, F(b), True)
        if xo in (14, 15):
            return f"ctx.f[{d}].ps0 = ppc_fctiw(ctx, {F(b)}, {1 if xo == 15 else 0});"
        if xo == 40:
            return self.fres(ins, d, f"-{F(b)}", False)
        if xo == 72:
            return self.fres(ins, d, F(b), False)
        if xo == 136:
            return self.fres(ins, d, f"-fabs({F(b)})", False)
        if xo == 264:
            return self.fres(ins, d, f"fabs({F(b)})", False)
        if xo == 583:
            return f"ctx.f[{d}].ps0 = bitsf64((uint64_t)ctx.fpscr);"
        if xo == 711:
            fm = (ins >> 17) & 0xFF
            return f"ctx.set_fpscr((uint32_t)f64bits({F(b)}), 0x{fm:02X}u);"
        if xo == 38:
            return f"ctx.fpscr |= (1u << (31 - {d}));"
        if xo == 70:
            return f"ctx.fpscr &= ~(1u << (31 - {d}));"
        if xo == 134:
            imm = (ins >> 12) & 15
            sh = 28 - 4 * (d >> 2)
            return f"ctx.fpscr = (ctx.fpscr & ~(0xFu << {sh})) | ({imm}u << {sh});"
        if xo == 64:
            return f"ctx.mcrfs({d >> 2}, {a >> 2});"
        return self.unk(0, ins)

    def op4(self, ins: int, d: int, a: int, b: int, c: int) -> str:
        xo6 = (ins >> 1) & 0x3F
        xo5 = (ins >> 1) & 31
        xo = (ins >> 1) & 0x3FF
        if xo6 in (6, 7, 38, 39):
            w = (ins >> 10) & 1
            i = (ins >> 7) & 7
            ex = self.ea_x(a, b)
            fn = "ppc_psq_load" if xo6 in (6, 38) else "ppc_psq_store"
            if xo6 in (38, 39):
                return f"{{ uint32_t ea = {ex}; {fn}(ctx, ea, {d}, {w}, {i}); ctx.r[{a}] = ea; }}"
            return f"{fn}(ctx, {ex}, {d}, {w}, {i});"
        A0, A1 = f"ctx.f[{a}].ps0", f"ctx.f[{a}].ps1"
        B0, B1 = f"ctx.f[{b}].ps0", f"ctx.f[{b}].ps1"
        C0, C1 = f"ctx.f[{c}].ps0", f"ctx.f[{c}].ps1"
        rcs = " ctx.cr1();" if ins & 1 else ""

        def ps(e0: str, e1: str, ftz: bool = False) -> str:
            cv = "ftz_single" if ftz else "(double)(float)"
            return (f"{{ double t0 = {cv}({e0}), t1 = {cv}({e1}); "
                    f"ctx.f[{d}].ps0 = t0; ctx.f[{d}].ps1 = t1;{rcs} }}")

        def scalar(k: str, e0: str, e1: str) -> str:
            return (f"{{ double k_ = round25({k}); double t0 = (double)(float)({e0}), t1 = (double)(float)({e1}); "
                    f"ctx.f[{d}].ps0 = t0; ctx.f[{d}].ps1 = t1;{rcs} }}")

        R0, R1 = f"round25({C0})", f"round25({C1})"
        if xo5 == 12:
            return scalar(C0, f"{A0} * k_", f"{A1} * k_")
        if xo5 == 13:
            return scalar(C1, f"{A0} * k_", f"{A1} * k_")
        if xo5 == 14:
            return scalar(C0, f"{A0} * k_ + {B0}", f"{A1} * k_ + {B1}")
        if xo5 == 15:
            return scalar(C1, f"{A0} * k_ + {B0}", f"{A1} * k_ + {B1}")
        if xo5 == 25:
            return ps(f"{A0} * {R0}", f"{A1} * {R1}", True)
        if xo5 == 29:
            return ps(f"(double)(float)({A0} * {R0}) + {B0}", f"(double)(float)({A1} * {R1}) + {B1}", True)
        aform = {
            10: (f"{A0} + {B1}", C1), 11: (C0, f"{A0} + {B1}"),
            18: (f"{A0} / {B0}", f"{A1} / {B1}"), 20: (f"{A0} - {B0}", f"{A1} - {B1}"),
            21: (f"{A0} + {B0}", f"{A1} + {B1}"),
            23: (f"({A0} >= 0.0 ? {C0} : {B0})", f"({A1} >= 0.0 ? {C1} : {B1})"),
            24: (f"ppc_fres({B0})", f"ppc_fres({B1})"),
            26: (f"ppc_frsqrte({B0})", f"ppc_frsqrte({B1})"),
            28: (f"{A0} * {R0} - {B0}", f"{A1} * {R1} - {B1}"),
            30: (f"-({A0} * {R0} - {B0})", f"-({A1} * {R1} - {B1})"),
            31: (f"-({A0} * {R0} + {B0})", f"-({A1} * {R1} + {B1})"),
        }
        if xo5 in aform:
            return ps(*aform[xo5])
        if xo in (0, 32):
            return f"ctx.fcmp({d >> 2}, {A0}, {B0});"
        if xo in (64, 96):
            return f"ctx.fcmp({d >> 2}, {A1}, {B1});"

        def mv(e0: str, e1: str) -> str:
            return f"{{ double t0 = {e0}, t1 = {e1}; ctx.f[{d}].ps0 = t0; ctx.f[{d}].ps1 = t1;{rcs} }}"
        if xo == 40:
            return mv(f"-{B0}", f"-{B1}")
        if xo == 72:
            return mv(B0, B1)
        if xo == 136:
            return mv(f"-fabs({B0})", f"-fabs({B1})")
        if xo == 264:
            return mv(f"fabs({B0})", f"fabs({B1})")
        if xo == 528:
            return mv(A0, B0)
        if xo == 560:
            return mv(A0, B1)
        if xo == 592:
            return mv(A1, B0)
        if xo == 624:
            return mv(A1, B1)
        if xo == 1014:
            return f"ppc_dcbz({self.ea_x(a, b)});"
        return self.unk(0, ins)

HEADER = """#include "ppc_context.h"
#include "functions.h"
#include <cmath>
"""

def write_if_changed(path: str, text: str):
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == text:
                return
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rpx")
    ap.add_argument("out")
    ap.add_argument("--chunk", type=int, default=24000, help="instructions per generated .cpp file")
    ap.add_argument("--no-hash-check", action="store_true")
    ap.add_argument("--progress", action="store_true", help="print 'progress <0..1>' lines for the builder")
    ap.add_argument("--no-inline", action="store_true", help="call small leaf functions instead of inlining copies")
    ap.add_argument("--no-regcache", action="store_true",
                    help="access guest registers through ctx instead of caching them in locals")
    ap.add_argument("--no-dataflow", action="store_true",
                    help="skip the whole-program register analysis and keep every guest register in memory across calls")
    args = ap.parse_args()

    t0 = time.time()
    with open(args.rpx, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    if digest != EXPECTED_SHA256 and not args.no_hash_check:
        sys.exit(f"error: {args.rpx} is not BotW Wii U v1.5.0 (v208) U-King.rpx\n"
                 f"  sha256 {digest}\n  expected {EXPECTED_SHA256}\n"
                 "  (pass --no-hash-check to try anyway)")

    rpx = rpxmod.load(args.rpx)
    prog = Program(rpx)
    print(f"[recomp] {len(prog.code):,} instructions, {len(prog.relocs):,} relocations, "
          f"{len(rpx.imports)} imports")
    ana = Analysis(prog)
    ana.run()
    if args.progress:
        print("progress 0.0500", flush=True)
    print(f"[recomp] {len(ana.ordered):,} functions, {len(ana.jump_tables):,} jump tables "
          f"({time.time() - t0:.1f}s)")

    os.makedirs(args.out, exist_ok=True)
    sites = [a for a in SITES if prog.is_code(a)]
    slots = {a: i for i, a in enumerate(sites)}
    print(f"[recomp] {len(sites)} patch slots")
    funcs = [(s, ana.end_of(ana.ordered, i)) for i, s in enumerate(ana.ordered) if prog.is_code(s)]
    if args.no_regcache or args.no_dataflow:
        em = Emitter(prog, ana, slots, regcache=not args.no_regcache)
    else:
        import regflow
        em = regflow.FastEmitter(prog, ana, slots, funcs)
        if args.progress:
            em.tick = lambda x: print(f"progress {0.05 + 0.4 * x:.4f}", flush=True)
        t1 = time.time()
        em.analyse()
        print(f"[recomp] register flow: {len(em.flow.leaks):,} functions keep the guest calling convention "
              f"({time.time() - t1:.1f}s)")
        if args.progress:
            print("progress 0.4500", flush=True)
    if not args.no_inline:
        leaves = leaf_functions(prog, ana, funcs, em.slots)
        em.leaves = {s: e for s, e in funcs if s in leaves}
        print(f"[recomp] {len(em.leaves):,} leaf functions inlined at direct call sites")

    for fn in os.listdir(args.out):
        if fn.startswith("fn_") and fn.endswith(".cpp"):
            pass
    written = set()
    chunk: list[str] = []
    chunk_ins = 0
    chunk_no = 0

    def flush():
        nonlocal chunk, chunk_ins, chunk_no
        if not chunk:
            return
        name = f"fn_{chunk_no:04d}.cpp"
        write_if_changed(os.path.join(args.out, name), HEADER + "\n".join(chunk) + "\n")
        written.add(name)
        chunk, chunk_ins = [], 0
        chunk_no += 1

    total_ins = max(1, sum((e - s) // 4 for s, e in funcs))
    done_ins = 0
    for s, e in funcs:
        em.function(s, e, chunk)
        chunk_ins += (e - s) // 4
        if chunk_ins >= args.chunk:
            done_ins += chunk_ins
            flush()
            if args.progress:
                base = 0.05 if args.no_regcache or args.no_dataflow else 0.45
                print(f"progress {base + (1 - base) * done_ins / total_ins:.4f}", flush=True)
    flush()
    for fn in os.listdir(args.out):
        if fn.startswith("fn_") and fn.endswith(".cpp") and fn not in written:
            os.remove(os.path.join(args.out, fn))

    decl = ["#pragma once",
            '#include "ppc_context.h"', ""]
    decl += [f"PPC_FUNC({fname(s)});" for s, _ in funcs]
    write_if_changed(os.path.join(args.out, "functions.h"), "\n".join(decl) + "\n")

    tbl = [HEADER, "const PPCFuncEntry g_ppc_funcs[] = {"]
    tbl += [f"\t{{0x{s:08X}u, {fname(s)}}}," for s, _ in funcs]
    tbl += ["};", f"const uint32_t g_ppc_func_count = {len(funcs)};", ""]
    tbl += ["const PPCImportEntry g_ppc_imports[] = {"]
    tbl += [f'\t{{"{imp.library}", "{imp.name}", 0x{imp.addr:08X}u, {int(imp.is_data)}}},'
            for imp in rpx.imports]
    tbl += ["};", f"const uint32_t g_ppc_import_count = {len(rpx.imports)};",
            f"const uint32_t g_ppc_entry = 0x{rpx.entry:08X}u;",
            f"const char g_ppc_rpx_sha256[] = \"{digest}\";", ""]
    tbl += ["const uint32_t g_ppc_slot_addrs[] = {"]
    tbl += [f"\t0x{a:08X}u," for a in sites] or ["\t0u,"]
    tbl += ["};", f"const uint32_t g_ppc_slot_count = {len(sites)};",
            f"uint8_t g_ppc_slot_on[{max(len(sites), 1)}];", ""]
    write_if_changed(os.path.join(args.out, "table.cpp"), "\n".join(tbl))
    print(f"[recomp] wrote {chunk_no} source files to {args.out} ({time.time() - t0:.1f}s)")
    if em.unknown:
        print("[recomp] unimplemented opcodes (emitted as runtime traps):")
        for k, v in sorted(em.unknown.items(), key=lambda kv: -kv[1])[:40]:
            print(f"    {k:>12}  x{v}")

if __name__ == "__main__":
    main()
