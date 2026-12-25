from __future__ import annotations

import gc
import re
from collections import Counter, deque

import recompile as rc


def G(n: int) -> int: return 1 << n
def C(n: int) -> int: return 1 << (32 + n)
CTR = 1 << 64
def F0(n: int) -> int: return 1 << (65 + n)
def F1(n: int) -> int: return 1 << (97 + n)

GPR_NV = sum(G(n) for n in range(14, 32))
FPR_NV = sum(F0(n) | F1(n) for n in range(14, 32))
NV = GPR_NV | FPR_NV
CR_ALL = sum(C(n) for n in range(32))
FPR_ALL = sum(F0(n) | F1(n) for n in range(32))
FPR_VOL = FPR_ALL & ~FPR_NV
PINNED = G(1) | G(2) | G(13)
VOL = sum(G(n) for n in range(32)) & ~GPR_NV & ~PINNED | CR_ALL | CTR | FPR_VOL
RET = G(1) | G(3) | F0(1)
RET_LOW = G(4)
ARGS = G(1) | G(2) | G(13) | sum(G(n) for n in range(3, 11)) | C(6) | sum(F0(n) | F1(n) for n in range(1, 9))

NEXT, JUMP, TABLE, RETURN, CALL, TAIL = range(6)
CHAINED = re.compile(r"\b(F0_\d+) = (F1_\d+) = ")
BARRIER_31 = {597, 725, 533, 661, 144, 512}


def slot_names(m: int) -> str:
    return " ".join(rc._slot(i)[0] for i in range(129) if m >> i & 1)


class Control:
    __slots__ = ("kind", "cond", "target", "callee", "imp")

    def __init__(self, kind, cond=False, target=None, callee=None, imp=None):
        self.kind, self.cond, self.target, self.callee, self.imp = kind, cond, target, callee, imp


class Flow:
    def __init__(self, em: "rc.Emitter", funcs: list[tuple[int, int]]):
        self.em = em
        self.prog = em.prog
        self.ana = em.ana
        self.funcs = funcs
        self._info: dict[int, tuple[int, int, int]] = {}
        self.livein: dict[int, int] = {s: 0 for s, _ in funcs}
        self.passed: dict[int, int] = {s: 0 for s, _ in funcs}
        self.extras: dict[int, int] = {s: 0 for s, _ in funcs}
        self.clobber: dict[int, int] = {s: 0 for s, _ in funcs}
        self.saved: dict[int, int] = {}
        self.leaks: set[int] = set()
        self.entry: dict[int, int] = {}
        self.indirect_extras = 0
        self.indirect_hist: Counter = Counter()

    def info(self, ins: int) -> tuple[int, int, int]:
        r = self._info.get(ins)
        if r is None:
            r = self._info[ins] = self._compute_info(ins)
        return r

    def _compute_info(self, ins: int) -> tuple[int, int, int]:
        op, xo = ins >> 26, (ins >> 1) & 0x3FF
        rd, ra, rb = (ins >> 21) & 31, (ins >> 16) & 31, (ins >> 11) & 31
        if op == 31 and xo == 19:
            return 0, G(rd), G(rd)
        if op == 31 and xo == 150:
            cr = C(0) | C(1) | C(2) | C(3)
            return (G(ra) if ra else 0) | G(rb) | G(rd), cr, cr
        if op in (56, 57, 60, 61) or op == 4 and (ins >> 1) & 0x3F in (6, 7, 38, 39):
            store = op >= 60 if op != 4 else (ins >> 1) & 1
            upd = op & 1 if op != 4 else (ins >> 1) & 0x20
            use = G(ra) if ra else 0
            if op == 4:
                use |= G(rb)
            f = F0(rd) | F1(rd)
            if store:
                one = ins >> 15 & 1 if op != 4 else ins >> 10 & 1
                use |= F0(rd) if one else f
            w = (0 if store else f) | (G(ra) if upd else 0)
            return use, w, w
        if op == 19 and xo == 193 and rd == ra == rb:
            return 0, C(rd), C(rd)
        text = self.em._insn(0, ins, 0, 0)
        text = rc._CACHED.sub(lambda m: f"R_{m.group(1)}" if m.group(1) is not None else
                              f"C_{m.group(2)}" if m.group(2) is not None else
                              f"F{m.group(4)}_{m.group(3)}" if m.group(3) is not None else "CTR_",
                              rc._expand_cr(text))
        text = CHAINED.sub(r"\1 = 0; \2 = ", text)
        use, kill = rc._use_kill(text)
        return use, kill, rc._writes_of(text)

    def is_barrier(self, pc: int, ins: int) -> bool:
        if pc in self.em.slots:
            return True
        op = ins >> 26
        if op == 31:
            return (ins >> 1) & 0x3FF in BARRIER_31
        return op == 17 or op == 63 and (ins >> 1) & 0x3FF == 64

    def callee(self, tgt: int) -> tuple[int | None, int | None]:
        imp = self.prog.imports_by_addr.get(tgt)
        if imp is not None:
            return None, imp[0]
        return (tgt if tgt in self.livein else None), None

    def control(self, pc: int, ins: int, start: int, end: int) -> Control | None:
        op = ins >> 26
        if op not in (16, 18, 19):
            return None
        bo = (ins >> 21) & 31
        if op == 19:
            xo = (ins >> 1) & 0x3FF
            cond = bo & 0x14 != 0x14
            if xo == 16:
                return Control(CALL if ins & 1 else RETURN, cond)
            if xo == 528:
                if ins & 1:
                    return Control(CALL, cond)
                if pc in self.ana.jump_tables:
                    return Control(TABLE, cond, [t for t in dict.fromkeys(self.ana.jump_tables[pc]) if start <= t < end])
                return Control(TAIL, cond)
            return Control(RETURN) if xo == 50 else None
        tgt, link, _ = rc.branch_target(pc, ins)
        cond = op == 16 and bo & 0x14 != 0x14
        if op == 18:
            tgt = self.prog.branch_override.get(pc, tgt)
        if link:
            if tgt == pc + 4:
                return None
            return Control(CALL, cond, tgt, *self.callee(tgt))
        if start <= tgt < end:
            return Control(JUMP, cond, [tgt])
        return Control(TAIL, cond, tgt, *self.callee(tgt))

    def save_store(self, ins: int, bases: int = 2) -> int:
        if not bases >> ((ins >> 16) & 31) & 1:
            return 0
        op, rd = ins >> 26, (ins >> 21) & 31
        if op == 36:
            return G(rd) & NV
        if op == 52:
            return F1(rd) & NV
        if op == 47:
            return sum(G(n) for n in range(rd, 32)) & NV
        if op == 54:
            return (F0(rd) | F1(rd)) & NV
        if op == 60:
            return (F0(rd) | F1(rd)) & NV
        return 0

    @staticmethod
    def swap_for_save(ins: int) -> int:
        d = (ins >> 21) & 31
        if ins >> 26 == 4 and (ins >> 1) & 0x3FF == 592 and (ins >> 16) & 31 == d == (ins >> 11) & 31:
            return (F0(d) | F1(d)) & NV
        return 0

    @staticmethod
    def opens_frame(ins: int) -> bool:
        return (ins >> 16) & 0x3FF == 0x21 and (ins >> 26 == 37 or ins >> 26 == 31 and (ins >> 1) & 0x3FF == 183)

    @staticmethod
    def frame_copy(ins: int) -> int:
        if ins >> 26 == 31 and (ins >> 1) & 0x3FF == 444 and (ins >> 21) & 31 == 1 == (ins >> 11) & 31:
            return 1 << ((ins >> 16) & 31)
        if ins >> 26 == 14 and (ins >> 16) & 31 == 1:
            return 1 << ((ins >> 21) & 31)
        return 0

    def save_part(self, ins: int, written: int, bases: int = 2) -> int:
        s = self.swap_for_save(ins)
        if s:
            return 0 if s & written else s
        s = self.save_store(ins, bases)
        return 0 if (s | s >> 32 & FPR_NV) & written else s

    def summarise(self, start: int, end: int):
        code = self.prog.code
        ctl, heads = {}, {start}
        for a in range(start, end, 4):
            c = self.control(a, code[a], start, end)
            if c is not None:
                ctl[a] = c
                heads.add(a + 4)
                if c.kind in (JUMP, TABLE):
                    heads.update(c.target)
        entry = min((a for a in heads if a != start), default=end)
        if not any(self.opens_frame(code[a]) for a in range(start, entry, 4)):
            entry = start
        self.entry[start] = entry
        nodes, index = [], {}
        use = kill = written = saved = every = 0
        barrier = False
        bases = 2
        head = start
        for a in range(start, end, 4):
            ins = code[a]
            if a in heads and a != head:
                nodes.append((head, use, kill, None))
                head, use, kill = a, 0, 0
            if self.is_barrier(a, ins):
                barrier = True
            c = ctl.get(a)
            if c is None:
                u, k, w = self.info(ins)
                if u & NV and a < entry:
                    s = self.save_part(ins, written, bases)
                    if s:
                        if ins >> 26 == 4:
                            continue
                        saved |= s
                        u &= ~(s | s >> 32 & FPR_NV | s << 32 & FPR_NV)
                use |= u & ~kill
                kill |= k
                written |= w
                every |= w
                if bases != 2 and a - start < 256:
                    bases &= ~(w & 0xFFFFFFFF) | 2
                elif a - start >= 256:
                    bases = 2
                if a - start < 32:
                    bases |= self.frame_copy(ins) & 0x1800
                continue
            op = ins >> 26
            bo, bi = (ins >> 21) & 31, (ins >> 16) & 31
            if op != 18:
                if not bo & 4 or op == 19 and (ins >> 1) & 0x3FF == 528:
                    use |= CTR & ~kill
                if not bo & 16:
                    use |= C(bi) & ~kill
                if not bo & 4:
                    kill |= CTR
                    every |= CTR
            nodes.append((head, use, kill, c))
            head, use, kill = a + 4, 0, 0
        if head < end:
            nodes.append((head, use, kill, None))
        last = code[end - 4]
        falls = not rc.is_terminator(last)
        for i, n in enumerate(nodes):
            index[n[0]] = i
        out = []
        for i, (h, u, k, c) in enumerate(nodes):
            nxt = (i + 1,) if i + 1 < len(nodes) else ()
            kind = NEXT if c is None else c.kind
            callee = None if c is None else c.callee
            indirect = c is not None and c.kind in (CALL, TAIL) and c.callee is None
            if kind in (JUMP, TABLE):
                succ = tuple(index[t] for t in c.target) + (nxt if c.cond else ())
            elif kind == CALL:
                succ = nxt
            elif kind in (RETURN, TAIL):
                succ = nxt if c.cond else ()
            else:
                succ = nxt
            out.append([u, k, succ, kind, callee, indirect, bool(c and c.cond)])
        if falls and end in self.livein:
            out.append([0, 0, (), TAIL, end, False, False])
            for n in out[-2:-1]:
                if n[3] in (NEXT, CALL) or n[6]:
                    n[2] = n[2] + (len(out) - 1,)
        return out, written & NV, saved, barrier, every

    def solve(self, f: int, nodes) -> tuple[int, int, list[int]]:
        n = len(nodes)
        live = [0] * n
        soft = [0] * n
        extras = self.extras[f]
        helpers = self.helpers
        livein, passed, may = self.livein, self.passed, self.may
        changed = True
        while changed:
            changed = False
            for i in range(n - 1, -1, -1):
                u, k, succ, kind, callee, indirect, cond = nodes[i]
                h = s = 0
                for j in succ:
                    h |= live[j]
                    s |= soft[j]
                if kind == CALL:
                    if not cond:
                        keep = NV | PINNED if indirect else NV | PINNED | ~may[callee]
                        h &= keep
                        s &= keep
                    if indirect:
                        s |= ARGS
                    else:
                        h |= livein[callee] & (~ARGS if callee in helpers else ~(ARGS | NV))
                        s |= passed[callee] | livein[callee] & ARGS
                elif kind == RETURN:
                    s |= RET | extras
                elif kind == TAIL:
                    if indirect:
                        s |= ARGS
                    else:
                        h |= livein[callee] & ~ARGS
                        s |= passed[callee] | livein[callee] & ARGS
                elif kind == TABLE:
                    s |= ARGS
                h = u | h & ~k
                s &= ~k
                if h != live[i] or s != soft[i]:
                    live[i], soft[i] = h, s
                    changed = True
        return (live[0], soft[0], live, soft) if n else (0, 0, live, soft)

    def run(self):
        gc.disable()
        nodes = {}
        self.written = {}
        may = self.may = {}
        self.barrier = set()
        self.helpers = set()
        callers: dict[int, set[int]] = {}
        total = max(1, len(self.funcs))
        for i, (s, e) in enumerate(self.funcs):
            if not i & 2047:
                self.em.tick(0.6 * i / total)
            nd, w, sv, br, ev = self.summarise(s, e)
            may[s] = ev & VOL
            nodes[s] = nd
            self.written[s], self.saved[s] = w, sv
            if br:
                self.barrier.add(s)
            if e - s <= 160 and all(n[3] not in (CALL, TAIL) for n in nd):
                self.helpers.add(s)
            for n in nd:
                if n[4] is not None:
                    callers.setdefault(n[4], set()).add(s)
        self.nodes = nodes
        self.callers = callers
        order = [s for s, _ in self.funcs]
        for typ, val, _ in self.prog.relocs.values():
            if typ in (rc.rpxmod.R_PPC_ADDR32, rc.rpxmod.R_PPC_ADDR16_LO) and val in self.extras:
                self.extras[val] = G(4)
        changed = True
        while changed:
            changed = False
            for f in order:
                m = may[f]
                for n in nodes[f]:
                    if n[3] in (CALL, TAIL):
                        m |= VOL if n[5] else may[n[4]]
                if m != may[f]:
                    may[f] = m
                    changed = True
        queue, queued = deque(order), set(order)
        self.steps = 0
        while queue:
            f = queue.popleft()
            queued.discard(f)
            self.steps += 1
            if not self.steps & 2047:
                self.em.tick(0.6 + 0.4 * min(1.0, self.steps / (2.0 * total)))
            nd = nodes[f]
            li, pa, live, soft = self.solve(f, nd)
            if li != self.livein[f] or pa != self.passed[f]:
                self.livein[f], self.passed[f] = li, pa
                for c in callers.get(f, ()):
                    if c not in queued:
                        queued.add(c)
                        queue.append(c)
            for u, k, succ, kind, callee, indirect, cond in nd:
                if kind == CALL:
                    ex = 0
                    for j in succ:
                        ex |= live[j] | soft[j] & RET_LOW
                    ex &= VOL & ~RET & (-1 if indirect else may[callee])
                elif kind == TAIL:
                    ex = self.extras[f]
                else:
                    continue
                if not ex:
                    continue
                if indirect:
                    self.indirect_extras |= ex
                    self.indirect_hist[ex] += 1
                elif ex & ~self.extras[callee]:
                    self.extras[callee] |= ex
                    if callee not in queued:
                        queued.add(callee)
                        queue.append(callee)
        changed = True
        while changed:
            changed = False
            for f in order:
                c = self.written[f]
                for n in nodes[f]:
                    if n[4] is not None and (n[3] == TAIL or n[4] in self.helpers):
                        c |= self.clobber[n[4]]
                c &= ~self.saved[f]
                if c != self.clobber[f]:
                    self.clobber[f] = c
                    changed = True
        for f in order:
            if f in self.barrier or self.clobber[f]:
                self.leaks.add(f)
                continue
            for n in nodes[f]:
                if n[4] is not None and (n[3] == TAIL or n[4] in self.helpers) and (self.livein[n[4]] | self.clobber[n[4]]) & NV:
                    self.leaks.add(f)
                    break
        gc.enable()


FP_X = {535, 567, 599, 631, 663, 695, 727, 759, 983}
FP_ALL = FPR_ALL
EVERYTHING = (1 << 129) - 1


def fbit(n: int, p: int) -> int: return 1 << (65 + 32 * p + n)


def is_fp(ins: int) -> bool:
    op = ins >> 26
    if 48 <= op <= 57 or op in (59, 60, 61, 63):
        return True
    if op == 4:
        return (ins >> 1) & 0x3FF != 1014
    return op == 31 and (ins >> 1) & 0x3FF in FP_X


def ea_d(ra: int, d: int) -> str:
    if ra == 0:
        return f"0x{d & 0xFFFFFFFF:X}u"
    return f"(R_{ra} + 0x{d & 0xFFFFFFFF:X}u)" if d else f"R_{ra}"


def ea_x(ra: int, rb: int) -> str:
    return f"(R_{ra} + R_{rb})" if ra else f"R_{rb}"


class FloatForm:
    __slots__ = ("k", "md", "ko", "mo")

    def __init__(self, k: int, md: int):
        self.k = self.ko = k
        self.md = self.mo = md

    def d(self, n: int, p: int = 0) -> str:
        return f"(double)S{p}_{n}" if self.k & fbit(n, p) else f"F{p}_{n}"

    def raw(self, n: int, p: int = 0) -> str:
        return f"ppc_widen(S{p}_{n})" if self.k & fbit(n, p) else f"F{p}_{n}"

    def s(self, n: int, p: int = 0) -> str | None:
        b = fbit(n, p)
        if self.k & b:
            return f"S{p}_{n}"
        return None if self.md & b else f"(float)F{p}_{n}"

    def singles(self, *regs) -> list[str] | None:
        out = [self.s(n, p) for n, p in regs]
        return None if None in out else out

    def r25(self, n: int, p: int = 0) -> str:
        if self.k & fbit(n, p):
            return self.d(n, p)
        return f"round25(F{p}_{n})" if self.md & fbit(n, p) else f"F{p}_{n}"

    def set_single(self, n: int, p: int) -> str:
        self.ko |= fbit(n, p)
        self.mo &= ~fbit(n, p)
        return f"S{p}_{n}"

    def set_double(self, n: int, p: int, wide: bool = True) -> str:
        self.ko &= ~fbit(n, p)
        self.mo = self.mo | fbit(n, p) if wide else self.mo & ~fbit(n, p)
        return f"F{p}_{n}"

    def both(self, d: int, e: str) -> str:
        return f"{{ float t0 = {e}; {self.set_single(d, 0)} = t0; {self.set_single(d, 1)} = t0; }}"

    def pair(self, d: int, e0: str, e1: str) -> str:
        return f"{{ float t0 = {e0}, t1 = {e1}; {self.set_single(d, 0)} = t0; {self.set_single(d, 1)} = t1; }}"

    def move(self, moves: list[tuple[int, int, int, int, str]]) -> str:
        decl, sets = [], []
        for i, (d, dp, n, p, fmt) in enumerate(moves):
            b = fbit(n, p)
            if self.k & b:
                decl.append(f"float t{i} = " + fmt.format(f"S{p}_{n}", f="f") + ";")
                sets.append(f"{self.set_single(d, dp)} = t{i};")
            else:
                decl.append(f"double t{i} = " + fmt.format(f"F{p}_{n}", f="") + ";")
                sets.append(f"{self.set_double(d, dp, bool(self.md & b))} = t{i};")
        return "{ " + " ".join(decl + sets) + " }"


def fcmp(crf: int, a: str, b: str, t: str) -> str:
    f = crf * 4
    return (f"{{ {t} a_ = {a}, b_ = {b}; C_{f} = a_ < b_; C_{f + 1} = a_ > b_; C_{f + 2} = a_ == b_; "
            f"C_{f + 3} = __builtin_isunordered(a_, b_); }}")


CR1 = (" C_4 = (ctx.fpscr >> 31) & 1; C_5 = (ctx.fpscr >> 30) & 1;"
       " C_6 = (ctx.fpscr >> 29) & 1; C_7 = (ctx.fpscr >> 28) & 1;")


def float_text(ins: int, k: int, md: int) -> tuple[str, int, int] | None:
    f = FloatForm(k, md)
    t = _float_text(f, ins)
    return None if t is None else (t, f.ko, f.mo)


def _load_single(f: FloatForm, d: int, ea: str) -> str:
    return f"{f.set_single(d, 0)} = {f.set_single(d, 1)} = rdf32({ea});"


def _store_single(f: FloatForm, n: int, p: int, ea: str) -> str:
    b = fbit(n, p)
    if f.k & b:
        return f"wrf32({ea}, S{p}_{n});"
    return f"{'wrf32d' if f.md & b else 'ppc_stfs'}({ea}, F{p}_{n});"


def _psq(f: FloatForm, store: bool, d: int, ea: str, w: int, i: int, ra: int | None) -> str:
    upd = f" R_{ra} = ea_;" if ra is not None else ""
    if store:
        plain = _store_single(f, d, 0, "ea_")
        if not w:
            plain += " " + _store_single(f, d, 1, "ea_ + 4u")
        if i:
            one = "0.0" if w else f.d(d, 1)
            plain = (f"if ((ctx.gqr[{i}] & 7) < 4) [[likely]] {{ {plain} }} "
                     f"else ppc_psq_store_qs(ctx, ea_, {f.d(d, 0)}, {one}, {w}, {i});")
    else:
        s0, s1 = f.set_single(d, 0), f.set_single(d, 1)
        plain = f"{s0} = rdf32(ea_); {s1} = {'1.0f' if w else 'rdf32(ea_ + 4u)'};"
        if i:
            plain = (f"if (((ctx.gqr[{i}] >> 16) & 7) < 4) [[likely]] {{ {plain} }} "
                     f"else {{ float q_[2]; ppc_psq_load_qs(ctx, ea_, q_, {w}, {i}); {s0} = q_[0]; {s1} = q_[1]; }}")
    return f"{{ uint32_t ea_ = {ea}; {plain}{upd} }}"


def _float_text(f: FloatForm, ins: int) -> str | None:
    op = ins >> 26
    d, a, b, c = (ins >> 21) & 31, (ins >> 16) & 31, (ins >> 11) & 31, (ins >> 6) & 31
    if op in (56, 57, 60, 61):
        return _psq(f, op >= 60, d, ea_d(a, rc.sext(ins & 0xFFF, 12)), (ins >> 15) & 1, (ins >> 12) & 7,
                    a if op & 1 else None)
    if 48 <= op <= 55 or op == 31:
        if op == 31:
            xo = (ins >> 1) & 0x3FF
            if xo == 983:
                return f"wr32({ea_x(a, b)}, (uint32_t)f64bits({f.raw(d)}));"
            kind, upd, ea = (xo - 535) >> 6, xo & 32, ea_x(a, b)
        else:
            kind, upd, ea = (op - 48) >> 1, op & 1, ea_d(a, rc.s16(ins & 0xFFFF))
        e = "ea" if upd else ea
        if kind == 0:
            body = _load_single(f, d, e)
        elif kind == 1:
            body = f"{f.set_double(d, 0)} = rdf64({e});"
        elif kind == 2:
            body = _store_single(f, d, 0, e)
        else:
            body = f"wrf64({e}, {f.raw(d)});"
        return f"{{ uint32_t ea = {ea}; {body} R_{a} = ea; }}" if upd else body
    xo5, xo = (ins >> 1) & 31, (ins >> 1) & 0x3FF
    rcs = CR1 if ins & 1 else ""
    if op == 59:
        if xo5 == 24:
            return f.both(d, f"(float)ppc_fres({f.d(b)})") + rcs
        forms = {18: "{a} / {b}", 20: "{a} - {b}", 21: "{a} + {b}", 22: "{sqrt}({b})", 25: "{a} * {c}",
                 28: "{fma}({a}, {c}, -{b})", 29: "{fma}({a}, {c}, {b})",
                 30: "-{fma}({a}, {c}, -{b})", 31: "-{fma}({a}, {c}, {b})"}
        if xo5 not in forms:
            return None
        e = forms[xo5]
        regs = {"a": a, "b": b, "c": c}
        used = [r for r in "abc" if "{" + r + "}" in e]
        s = f.singles(*[(regs[r], 0) for r in used])
        if s is not None:
            return f.both(d, e.format(sqrt="sqrtf", fma="ppc_fmaf", **dict(zip(used, s)))) + rcs
        w = {r: f.r25(c) if r == "c" else f.d(regs[r]) for r in used}
        return f.both(d, "(float)(" + e.format(sqrt="sqrt", fma="ppc_fma", **w) + ")") + rcs
    if op == 63:
        if xo5 >= 18 and xo5 not in (19, 27):
            if xo5 == 23:
                if f.k & fbit(c, 0) and f.k & fbit(b, 0):
                    return f"{f.set_single(d, 0)} = {f.d(a)} >= 0.0 ? S0_{c} : S0_{b};" + rcs
                wide = bool(f.md & (fbit(c, 0) | fbit(b, 0)))
                e = f"{f.d(a)} >= 0.0 ? {f.raw(c)} : {f.raw(b)}"
                return f"{f.set_double(d, 0, wide)} = {e};" + rcs
            A, B, CC = f.d(a), f.d(b), f.d(c)
            forms = {18: f"{A} / {B}", 20: f"{A} - {B}", 21: f"{A} + {B}", 22: f"sqrt({B})", 25: f"{A} * {CC}",
                     26: f"ppc_frsqrte({B})", 24: f"ppc_fres({B})", 28: f"ppc_fma({A}, {CC}, -{B})",
                     29: f"ppc_fma({A}, {CC}, {B})", 30: f"-ppc_fma({A}, {CC}, -{B})", 31: f"-ppc_fma({A}, {CC}, {B})"}
            if xo5 in forms:
                return f"{f.set_double(d, 0)} = {forms[xo5]};" + rcs
        if xo in (0, 32):
            s = f.singles((a, 0), (b, 0))
            return fcmp(d >> 2, *s, "float") if s else fcmp(d >> 2, f.d(a), f.d(b), "double")
        if xo == 12:
            return f.both(d, f"S0_{b}" if f.k & fbit(b, 0) else f"(float)F0_{b}") + rcs
        if xo in (14, 15):
            e = f"ppc_fctiw(ctx, {f.d(b)}, {1 if xo == 15 else 0})"
            return f"{f.set_double(d, 0)} = {e};"
        fmt = {40: "-{0}", 72: "{0}", 136: "-fabs{f}({0})", 264: "fabs{f}({0})"}.get(xo)
        return None if fmt is None else f.move([(d, 0, b, 0, fmt)]) + rcs
    if xo & 0x3F in (6, 7, 38, 39):
        return _psq(f, bool(xo & 1), d, ea_x(a, b), (ins >> 10) & 1, (ins >> 7) & 7, a if xo & 0x20 else None)

    def lanes(fmt: str, r0: dict, r1: dict, wrap: str = "") -> str:
        out = []
        for regs in (r0, r1):
            s = f.singles(*regs.values())
            if s is not None:
                e = fmt.format(fma="ppc_fmaf", **dict(zip(regs, s)))
            else:
                e = "(float)(" + fmt.format(fma="ppc_fma", **{
                    n: f.r25(*r) if n == "c" else f.d(*r) for n, r in regs.items()}) + ")"
            out.append(f"{wrap}({e})" if wrap else e)
        return f.pair(d, *out) + rcs

    def one(n: int, p: int) -> str:
        return f.s(n, p) or f"(float)F{p}_{n}"

    if xo5 in (12, 13):
        q = (c, xo5 - 12)
        return lanes("{a} * {c}", {"a": (a, 0), "c": q}, {"a": (a, 1), "c": q})
    if xo5 in (14, 15):
        q = (c, xo5 - 14)
        return lanes("{fma}({a}, {c}, {b})", {"a": (a, 0), "c": q, "b": (b, 0)}, {"a": (a, 1), "c": q, "b": (b, 1)})
    abc0, abc1 = {"a": (a, 0), "c": (c, 0), "b": (b, 0)}, {"a": (a, 1), "c": (c, 1), "b": (b, 1)}
    if xo5 == 25:
        abc0.pop("b"), abc1.pop("b")
        return lanes("{a} * {c}", abc0, abc1, "ppc_ftz")
    if xo5 == 29:
        s0, s1 = f.singles(*abc0.values()), f.singles(*abc1.values())
        e = [f"ppc_ftz({s[0]} * {s[1]} + {s[2]})" if s else
             f"ppc_ftz((float)((double)(float)({f.d(a, p)} * {f.r25(c, p)}) + {f.d(b, p)}))"
             for p, s in ((0, s0), (1, s1))]
        return f.pair(d, *e) + rcs
    if xo5 in (28, 30, 31):
        return lanes({28: "{fma}({a}, {c}, -{b})", 30: "-{fma}({a}, {c}, -{b})", 31: "-{fma}({a}, {c}, {b})"}[xo5],
                     abc0, abc1)
    if xo5 == 10:
        s = f.singles((a, 0), (b, 1))
        return f.pair(d, f"{s[0]} + {s[1]}" if s else f"(float)({f.d(a)} + {f.d(b, 1)})", one(c, 1)) + rcs
    if xo5 == 11:
        s = f.singles((a, 0), (b, 1))
        return f.pair(d, one(c, 0), f"{s[0]} + {s[1]}" if s else f"(float)({f.d(a)} + {f.d(b, 1)})") + rcs
    if xo5 in (18, 20, 21):
        o = {18: "/", 20: "-", 21: "+"}[xo5]
        return lanes("{a} " + o + " {b}", {"a": (a, 0), "b": (b, 0)}, {"a": (a, 1), "b": (b, 1)})
    if xo5 == 23:
        return f.pair(d, *[f"{f.d(a, p)} >= 0.0 ? {one(c, p)} : {one(b, p)}" for p in (0, 1)]) + rcs
    if xo5 in (24, 26):
        fn = "ppc_fres" if xo5 == 24 else "ppc_frsqrte"
        return f.pair(d, *[f"(float){fn}({f.d(b, p)})" for p in (0, 1)]) + rcs
    if xo in (0, 32, 64, 96):
        p = xo >> 6
        s = f.singles((a, p), (b, p))
        return fcmp(d >> 2, *s, "float") if s else fcmp(d >> 2, f.d(a, p), f.d(b, p), "double")
    fmt = {40: "-{0}", 72: "{0}", 136: "-fabs{f}({0})", 264: "fabs{f}({0})"}.get(xo)
    if fmt is not None:
        return f.move([(d, 0, b, 0, fmt), (d, 1, b, 1, fmt)]) + rcs
    if xo in (528, 560, 592, 624):
        m = (xo - 528) >> 5
        return f.move([(d, 0, a, m >> 1, "{0}"), (d, 1, b, m & 1, "{0}")]) + rcs
    return None


def bits_of(m: int):
    while m:
        b = m & -m
        yield b.bit_length() - 1
        m ^= b


def flush(mask: int, k: int) -> str:
    out = []
    for i in bits_of(mask):
        name, mem, _ = rc._slot(i)
        out.append(f"{mem} = ppc_widen(S{name[1:]});" if i > 64 and k >> i & 1 else f"{mem} = {name};")
    return " ".join(out)


def reload(mask: int, k: int) -> str:
    out = []
    for i in bits_of(mask):
        name, mem, _ = rc._slot(i)
        out.append(f"S{name[1:]} = (float){mem};" if i > 64 and k >> i & 1 else f"{name} = {mem};")
    return " ".join(out)


def widen(mask: int) -> str:
    return " ".join(f"{rc._slot(i)[0]} = ppc_widen(S{rc._slot(i)[0][1:]});" for i in bits_of(mask))


LOADS_D = frozenset((32, 33, 34, 35, 40, 41, 42, 43, 46, 48, 49, 50, 51, 56, 57))
LOADS_X = frozenset((20, 21, 23, 55, 87, 119, 279, 311, 343, 375, 534, 535, 567, 599, 631, 790))


def load_base(ins: int) -> int | None:
    op, xo = ins >> 26, (ins >> 1) & 0x3FF
    ra = (ins >> 16) & 31
    base = G(ra) if ra else 0
    if op in LOADS_D:
        return base
    if op == 31 and xo in LOADS_X or op == 4 and (ins >> 1) & 0x3F in (6, 38):
        return base | G((ins >> 11) & 31)
    return None


class FastEmitter(rc.Emitter):
    def __init__(self, prog, ana, slots, funcs):
        super().__init__(prog, ana, slots)
        self.funcs = funcs
        self.flow = Flow(self, funcs)
        self._plain: dict[int, str] = {}
        self._float: dict[tuple[int, int, int], tuple[str, int, int] | None] = {}
        self._leaf_info: dict[int, dict | None] = {}
        self._crw = 0

    def analyse(self):
        self.flow.run()

    def rereads(self, start: int, words: list[int], ctl: list[Control | None]) -> set[int]:
        found = set()
        for i, c in enumerate(ctl):
            if c is None or c.kind not in (JUMP, TABLE):
                continue
            back = [t for t in c.target if t <= start + 4 * i]
            if not back:
                continue
            first = (min(back) - start) >> 2
            if any(ctl[j] is not None and ctl[j].kind == CALL for j in range(first, i)):
                found.add(i)
                continue
            varying = 0
            for j in range(first, i):
                if ctl[j] is None:
                    varying |= self.flow.info(words[j])[2]
            for j in range(first, i):
                if ctl[j] is not None:
                    continue
                use, _, w = self.flow.info(words[j])
                base = load_base(words[j])
                if base is not None and not base & varying:
                    found.add(i)
                    break
                if base is not None or use & varying:
                    varying |= w
                else:
                    varying &= ~w
        return found

    def ftext(self, ins: int, k: int, md: int):
        rel = 0
        for s in (21, 16, 11, 6):
            n = (ins >> s) & 31
            rel |= fbit(n, 0) | fbit(n, 1)
        key = (ins, k & rel, md & rel)
        r = self._float.get(key, 0)
        if r == 0:
            r = self._float[key] = float_text(ins, key[1], key[2])
        if r is None:
            return None
        return r[0], k & ~rel | r[1], md & ~rel | r[2]

    def plain(self, pc: int, ins: int, start: int, end: int) -> str:
        op, xo = ins >> 26, (ins >> 1) & 0x3FF
        if op == 31 and xo == 19:
            parts = [f"(uint32_t)C_{i} << {31 - i}" for i in range(32) if self._crw >> (32 + i) & 1]
            return f"R_{(ins >> 21) & 31} = {' | '.join(parts) or '0u'};"
        t = self._plain.get(ins)
        if t is None:
            if op == 31 and xo == 150:
                t = (f"C_2 = ppc_stwcx_ok(ctx, {ea_x((ins >> 16) & 31, (ins >> 11) & 31)}, R_{(ins >> 21) & 31}); "
                     "C_0 = 0; C_1 = 0; C_3 = ctx.so;")
            else:
                t = rc._CACHED.sub(lambda m: f"R_{m.group(1)}" if m.group(1) is not None else
                                   f"C_{m.group(2)}" if m.group(2) is not None else
                                   f"F{m.group(4)}_{m.group(3)}" if m.group(3) is not None else "CTR_",
                                   rc._expand_cr(self._insn(pc, ins, start, end)))
                if op in (3, 16, 17, 18) or "ppc_unimplemented" in t:
                    return t
            self._plain[ins] = t
        return t

    def leaf(self, tgt: int) -> dict | None:
        r = self._leaf_info.get(tgt, 0)
        if r != 0:
            return r
        end = self.leaves[tgt]
        code = self.prog.code
        fl = self.flow
        info = None
        if not (fl.livein[tgt] | fl.clobber[tgt]) & NV and tgt not in fl.barrier:
            ctl = [fl.control(a, code[a], tgt, end) for a in range(tgt, end, 4)]
            straight = all(c is None for c in ctl[:-1]) and ctl[-1] is not None
            writes = 0
            fp_write = False
            for a, c in zip(range(tgt, end, 4), ctl):
                if c is None:
                    w = fl.info(code[a])[2]
                    writes |= w
                    fp_write |= bool(w & FPR_ALL)
                elif not (code[a] >> 21) & 4 and code[a] >> 26 != 18:
                    writes |= CTR
            simple = all((c is None and not (code[a] >> 26 == 31 and (code[a] >> 1) & 0x3FF == 19))
                         or c is not None and c.kind in (JUMP, RETURN)
                         for a, c in zip(range(tgt, end, 4), ctl))
            if simple and (straight or not fp_write):
                info = {"ctl": ctl, "writes": writes, "end": end}
        self._leaf_info[tgt] = info
        return info

    def leaf_flow(self, tgt: int, info: dict, k: int, md: int) -> tuple[list[str], int, int]:
        texts = []
        for a, c in zip(range(tgt, info["end"], 4), info["ctl"]):
            if c is not None:
                texts.append("")
                continue
            ins = self.prog.code[a]
            r = self.ftext(ins, k, md) if is_fp(ins) else None
            if r is None:
                texts.append(self.plain(a, ins, tgt, info["end"]))
            else:
                texts.append(r[0])
                k, md = r[1], r[2]
        return texts, k, md

    def cond(self, ins: int) -> tuple[str, str]:
        pre, c = self.cond_expr((ins >> 21) & 31, (ins >> 16) & 31)
        sub = lambda t: rc._CACHED.sub(lambda m: f"C_{m.group(2)}" if m.group(2) is not None else "CTR_", t)
        return sub(pre), sub(c)

    def function(self, start: int, end: int, out: list[str]):
        code = self.prog.code
        fl = self.flow
        self._site = 0
        n = (end - start) // 4
        if n <= 0:
            return
        words = [code[start + 4 * i] for i in range(n)]
        falls = not rc.is_terminator(words[-1])
        fall_into = falls and end in fl.livein
        leaks = start in fl.leaks
        entry = fl.entry[start]
        ctl: list[Control | None] = [None] * n
        use, kill, wr = [0] * n, [0] * n, [0] * n
        barrier = [False] * n
        skip = [False] * n
        leaf: list[dict | None] = [None] * n
        labels = set()
        written = every = 0
        bases = 2
        mfcr = False
        for i, ins in enumerate(words):
            pc = start + 4 * i
            c = ctl[i] = fl.control(pc, ins, start, end)
            if fl.is_barrier(pc, ins):
                barrier[i] = True
            if c is None:
                u, kl, w = fl.info(ins)
                if u & NV and pc < entry:
                    s = fl.save_part(ins, written, bases)
                    if s and not leaks and not barrier[i] and (ins >> 26 != 47 or (ins >> 21) & 31 >= 14):
                        skip[i] = True
                        continue
                    if s and ins >> 26 == 4:
                        use[i], kill[i], wr[i] = u, kl, w
                        continue
                use[i], kill[i], wr[i] = u, kl, w
                written |= w
                every |= w
                if bases != 2 and i < 64:
                    bases &= ~(w & 0xFFFFFFFF) | 2
                elif i >= 64:
                    bases = 2
                if i < 8:
                    bases |= fl.frame_copy(ins) & 0x1800
                if ins >> 26 == 31 and (ins >> 1) & 0x3FF == 19:
                    mfcr = True
                continue
            op, bo, bi = ins >> 26, (ins >> 21) & 31, (ins >> 16) & 31
            if op != 18:
                if not bo & 4 or op == 19 and (ins >> 1) & 0x3FF == 528:
                    use[i] |= CTR
                if not bo & 16:
                    use[i] |= C(bi)
                if not bo & 4:
                    wr[i] = CTR
                    every |= CTR
            if c.kind in (JUMP, TABLE):
                labels.update(c.target)
            elif c.kind in (CALL, TAIL) and c.callee in self.leaves and not barrier[i]:
                leaf[i] = self.leaf(c.callee)
                if leaf[i]:
                    wr[i] |= leaf[i]["writes"]
                    every |= leaf[i]["writes"]
        self._crw = every & CR_ALL

        succ: list[tuple[int, ...]] = []
        for i, c in enumerate(ctl):
            nxt = (i + 1,) if i + 1 < n else ()
            if c is None or c.kind == CALL:
                s = nxt
            elif c.kind in (JUMP, TABLE):
                s = tuple((t - start) >> 2 for t in c.target)
                if c.cond or barrier[i]:
                    s += tuple(x for x in nxt if x not in s)
            else:
                s = nxt if c.cond or barrier[i] else ()
            succ.append(s)

        need, volatile, keep = [0] * n, [0] * n, [EVERYTHING] * n
        for i, c in enumerate(ctl):
            if c is None or c.kind not in (CALL, TAIL):
                continue
            if c.callee is None:
                need[i], volatile[i] = ARGS, VOL
            else:
                g = c.callee
                direct = c.kind == TAIL or g in fl.helpers
                li = fl.livein[g] | fl.passed[g]
                need[i] = li if direct else li & ~NV
                volatile[i] = VOL & fl.may[g] | (fl.clobber[g] if direct else 0)
            keep[i] = EVERYTHING & ~volatile[i]
        liveout = RET | fl.extras[start] | (NV if leaks else 0)
        fall_need = 0
        if falls:
            fall_need = (fl.livein[end] | fl.passed[end] if fall_into else 0) | liveout

        live = [0] * n
        changed = True
        while changed:
            changed = False
            for i in range(n - 1, -1, -1):
                after = fall_need if falls and i == n - 1 else 0
                for j in succ[i]:
                    after |= live[j]
                c = ctl[i]
                if barrier[i]:
                    v = EVERYTHING
                elif c is None:
                    v = use[i] | after & ~kill[i]
                else:
                    if c.kind == CALL:
                        t = need[i] | (after if c.cond else after & keep[i])
                    elif c.kind == RETURN:
                        t = liveout | after
                    elif c.kind == TAIL:
                        t = need[i] | liveout | after
                    elif c.kind == TABLE:
                        t = ARGS | liveout | after
                    else:
                        t = after
                    v = use[i] | t
                if v != live[i]:
                    live[i] = v
                    changed = True
        live_after = []
        for i in range(n):
            a = fall_need if falls and i == n - 1 else 0
            for j in succ[i]:
                a |= live[j]
            live_after.append(a)

        preds: list[list[int]] = [[] for _ in range(n)]
        for i, s in enumerate(succ):
            for j in s:
                preds[j].append(i)

        din, dout = [0] * n, [0] * n
        changed = True
        while changed:
            changed = False
            for i in range(n):
                v = 0
                for p in preds[i]:
                    v |= dout[p]
                c = ctl[i]
                o = v | wr[i]
                if c is not None and c.kind == CALL and not c.cond and not barrier[i] and not leaf[i]:
                    o &= ~(need[i] | volatile[i])
                if v != din[i] or o != dout[i]:
                    din[i], dout[i] = v, o
                    changed = True

        has_fp = any((w | u) & FPR_ALL for w, u in zip(wr, use))
        kin, kout = [0] * n, [0] * n
        pre = [0] * n
        texts: list[str | None] = [None] * n
        leaf_texts: dict[int, list[str]] = {}
        if has_fp:
            kout = [FPR_ALL] * n
            mdin, mdout = [0] * n, [0] * n
            changed = first = True
            while changed:
                changed = False
                for i in range(n):
                    if i and preds[i]:
                        k, md = FPR_ALL, 0
                        for p in preds[i]:
                            k &= kout[p]
                            md |= mdout[p]
                    else:
                        k = md = 0
                    if i == 0:
                        k = 0
                    if not first and k == kin[i] and md == mdin[i]:
                        continue
                    kin[i], mdin[i] = k, md
                    c = ctl[i]
                    pre[i] = 0
                    if skip[i]:
                        pass
                    elif leaf[i]:
                        if c.cond:
                            pre[i] = k & leaf[i]["writes"]
                            k &= ~pre[i]
                        leaf_texts[i], k2, md2 = self.leaf_flow(c.callee, leaf[i], k, md)
                        if c.cond:
                            md2 |= md
                            conv = k2 & ~k
                            if conv:
                                leaf_texts[i][-1] = widen(conv)
                                k2 &= ~conv
                        k, md = k2, md2
                    elif c is not None:
                        if barrier[i]:
                            pre[i] = k
                            k = 0
                        elif c.kind == CALL:
                            v = volatile[i] & FPR_ALL
                            if c.cond:
                                pre[i] = k & v
                            k &= ~v
                            md &= ~v
                    else:
                        if barrier[i]:
                            pre[i] = k
                            k = 0
                        if is_fp(words[i]):
                            r = self.ftext(words[i], k, md)
                            if r is None:
                                raise ValueError(f"no float form for {words[i]:08X}")
                            texts[i], k, md = r
                    if k != kout[i] or md != mdout[i]:
                        kout[i], mdout[i] = k, md
                        changed = True
                first = False

        def edge(i: int, j: int) -> str:
            m = kout[i] & ~kin[j] & live[j]
            return widen(m) if m else ""

        reread = self.rereads(start, words, ctl)

        def goto(i: int, t: int) -> str:
            conv = edge(i, (t - start) >> 2)
            if i in reread and t <= start + 4 * i:
                conv = f"ppc_reread(); {conv}"
            return f"{{ {conv} goto L_{t:08X}; }}" if conv else f"goto L_{t:08X};"

        def call_expr(c: Control) -> str:
            if c.imp is not None:
                return f"ppc_call_import(ctx, {c.imp});"
            if c.callee is not None:
                return f"{rc.fname(c.callee)}(ctx);"
            if c.target is not None:
                return f"ppc_call_indirect(ctx, 0x{c.target:08X}u);"
            return "PPC_CALL_IC(CTR_);"

        lines = []
        for i, ins in enumerate(words):
            pc = start + 4 * i
            c = ctl[i]
            k = kin[i] & ~pre[i]
            if skip[i]:
                t = ";"
            elif c is None:
                t = texts[i] if texts[i] is not None else self.plain(pc, ins, start, end)
                if barrier[i] and pc not in self.slots:
                    t = f"{flush(din[i], k)} {t} {reload(live_after[i], 0)}"
            else:
                op = ins >> 26
                cpre, cc = self.cond(ins) if op != 18 else ("", "true")
                if c.kind == JUMP:
                    t = goto(i, c.target[0])
                elif c.kind == TABLE:
                    cases = " ".join(f"case 0x{x:08X}u: {goto(i, x)}" for x in c.target)
                    t = (f"switch (CTR_) {{ {cases} default: {flush(din[i] & (ARGS | liveout), k)} "
                         f"PPC_CALL_IC(CTR_); return; }}")
                elif c.kind == RETURN:
                    t = f"{{ {flush((din[i] | wr[i]) & liveout, k)} return; }}"
                elif c.kind == TAIL:
                    t = f"{flush((din[i] | (wr[i] if not leaf[i] else 0)) & (need[i] | liveout), k)}"
                    t = f"{{ {t} {call_expr(c)} return; }}"
                    if leaf[i]:
                        body = self.leaf_body(c.callee, leaf[i], leaf_texts.get(i) or self.leaf_flow(c.callee, leaf[i], 0, 0)[0])
                        t = (f"{{ if (PPC_PATCHED(0x{c.callee:08X}u)) [[unlikely]] {t} {body} "
                             f"{flush((din[i] | wr[i]) & liveout, kout[i])} return; }}")
                else:
                    lr = f"ctx.lr = 0x{pc + 4:08X}u;"
                    ind = c.callee is None and c.imp is None and c.target is None
                    ex = call_expr(c)
                    if ind and (ins >> 1) & 0x3FF == 16:
                        lr, ex = f"uint32_t t_ = ctx.lr; {lr}", "PPC_CALL_IC(t_);"
                    if leaf[i]:
                        back = live_after[i] & VOL
                        out_, in_ = flush(din[i] & (need[i] | back), k), reload(back, kout[i])
                        body = self.leaf_body(c.callee, leaf[i], leaf_texts.get(i) or self.leaf_flow(c.callee, leaf[i], 0, 0)[0])
                        t = (f"{{ {lr} if (PPC_PATCHED(0x{c.callee:08X}u)) [[unlikely]] {{ {out_} {ex} {in_} }} "
                             f"else {{ {body} }} }}")
                    else:
                        t = f"{{ {lr} {flush(din[i] & need[i], k)} {ex} {reload(live_after[i] & volatile[i], 0)} }}"
                if cc != "true":
                    t = f"if ({cc}) {t}"
                if cpre:
                    t = f"{cpre}{t}"
            if pc in self.slots:
                s = self.slots[pc]
                t = (f"if (g_ppc_slot_on[{s}]) [[unlikely]] {{ {flush(din[i], k)} if (ppc_slot_exec(ctx, {s}, ret_)) return; "
                     f"{reload(live_after[i], kout[i])} }} else {{ {t} }}")
            if pre[i]:
                t = f"{widen(pre[i])} {t}"
            if i + 1 < n and (i + 1) in succ[i]:
                conv = edge(i, i + 1)
                if conv:
                    t = f"{t} {conv}"
            lines.append((pc, t))
        if falls:
            m = dout[-1] & fall_need
            lines.append((None, f"{flush(m, kout[-1])} {rc.fname(end) + '(ctx);' if fall_into else ''} return;"))

        body = "\n".join(t for _, t in lines)
        toks = set(re.findall(r"\b(?:R_\d+|C_\d+|CTR_|[FS][01]_\d+)\b", body))
        decl = []
        for tk in sorted(toks):
            if tk[0] == "S":
                decl.append(f"float {tk};")
                continue
            name, mem, ty = rc._slot(rc._tok_bit(tk).bit_length() - 1)
            if live[0] & rc._tok_bit(tk):
                decl.append(f"{ty} {name} = {mem};")
            elif tk[0] == "C" and mfcr:
                decl.append(f"{ty} {name} = 0;")
            else:
                decl.append(f"{ty} {name};")
        out.append(f"PPC_FUNC({rc.fname(start)}) {{")
        out.append(f"\tPPC_ENTRY(0x{start:08X}u)")
        if "ret_" in body:
            decl.insert(0, "const uint32_t ret_ = ctx.lr;")
        if decl:
            out.append("\t" + " ".join(decl))
        for pc, t in lines:
            if pc in labels:
                out.append(f"L_{pc:08X}:")
            if t != ";" or pc in labels:
                out.append("\t" + t)
        out.append("}")
        out.append("")

    def leaf_body(self, tgt: int, info: dict, texts: list[str]) -> str:
        self._site += 1
        s = self._site
        end = info["end"]
        targets = {t for c in info["ctl"] if c is not None and c.kind == JUMP for t in c.target}
        parts = []
        early = False
        for i, (a, c, t) in enumerate(zip(range(tgt, end, 4), info["ctl"], texts)):
            if a in targets:
                parts.append(f"L_{a:08X}_{s}:;")
            if c is not None:
                ins = self.prog.code[a]
                cpre, cc = self.cond(ins) if ins >> 26 != 18 else ("", "true")
                if c.kind == JUMP:
                    g = f"goto L_{c.target[0]:08X}_{s};"
                    if c.target[0] <= a:
                        g = f"{{ ppc_reread(); {g} }}"
                elif i == len(texts) - 1 and cc == "true":
                    g = ""
                else:
                    g = f"goto LR_{s};"
                    early = True
                parts.append(cpre + (f"if ({cc}) {g or ';'}" if cc != "true" else g))
                if t:
                    parts.append(t)
            else:
                parts.append(t)
        if early:
            parts.append(f"LR_{s}:;")
        return " ".join(p for p in parts if p)
