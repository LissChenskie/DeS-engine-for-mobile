#!/usr/bin/env python3
"""lift_regs.py: the guest's registers as local variables (the last pass of tools/lift_opt.py).

The lifter keeps every PowerPC register in ppu_context, in memory. The compiler has to store a register before each call
and at each return, since the callee or the caller might read it, and a function stores and reloads r14..r31 as the
PowerPC ABI wants although nobody looks at them. Here the whole program says who reads what:

  merge    A piece of a function the lifter cut off (reached only by PPU_TAIL, from one function) is put back into it, and
           the tail calls between the pieces become gotos: a loop is a loop again, not a chain of calls.
  saves    The prologue's stores of r14..r31 and f14..f31 and v20..v31 to the guest stack go: every caller keeps its own values in locals.
  locals   r0, r3..r12, r14..r31, f0..f31 and the vector registers become locals. Liveness over the whole program (direct calls by name, indirect
           ones as one class) gives, for each call, the registers the callee may read (stored to ctx before it) and those the
           caller reads afterwards (loaded after it); at a return, those some caller reads.

The contract between functions, which everything in the text has to keep:
  - before a call ctx holds the registers of LIVEIN(callee); after it, those of LIVEOUT(callee);
  - ctx->gpr[14..31], fpr[14..31] and vr[20..31] mean nothing after a call: a function that is left as it is (hand-written patches,
    setjmp) keeps them itself (PPU_KEEP_NV).
r1, r2, r13, cr, lr, ctr and xer stay in ctx.
"""
import collections
import re

V_G = [0] + list(range(3, 13))
N_G = list(range(14, 32))


def gb(n):
    return 1 << n


def fb(n):
    return 1 << (32 + n)


def vb(n):
    return 1 << (64 + n)


OFF = {'g': 0, 'f': 32, 'v': 64}
FILE = {'g': 'gpr', 'f': 'fpr', 'v': 'vr'}
TYPE = {'g': 'uint64_t', 'f': 'double', 'v': 'ppu_vl'}


def reg(b):
    return 'gfv'[b >> 5], b & 31


V = sum(gb(n) for n in V_G) | sum(fb(n) for n in range(14)) | sum(vb(n) for n in range(20))
N = sum(gb(n) for n in N_G) | sum(fb(n) for n in range(14, 32)) | sum(vb(n) for n in range(20, 32))
ALL = V | N
ARGS = sum(gb(n) for n in range(3, 13)) | gb(0) | sum(fb(n) for n in range(14)) | sum(vb(n) for n in range(2, 14))
TARGS = ARGS | V        # a jump table's target is a piece of a function: it may read anything
# what the ABI lets a function return in registers, and some more: the most anybody reads after an indirect call
IRET = sum(gb(n) for n in range(3, 7)) | sum(fb(n) for n in range(1, 5)) | vb(2) | vb(3)
BASE_OUT = gb(3) | gb(4) | fb(1) | vb(2)

FN_RE = re.compile(r'^void (func_[0-9A-F]{8})\(ppu_context\* (?:__restrict )?ctx\) \{\n(.*?)^\}', re.S | re.M)
COMMENT_RE = re.compile(r'/\*.*?\*/')
REG_RE = re.compile(r'ctx->([gfv])p?r\[(\d+)\]')
VDEF_RE = re.compile(r'\b(?:vm_raw_ld16|vmx_\w+|VMX_X_\w+|ppu_l?v\w+_x|memset)\(&ctx->(v)r\[(\d+)\], ')
VANY_RE = re.compile(r'ctx->(v)r\[(\d+)\]')
DEF_RE = re.compile(r'ctx->([gf])pr\[(\d+)\] = (?!=)')
DEFC_RE = re.compile(r'memcpy\(&ctx->([gf])pr\[(\d+)\], ')
HAND = re.compile(r'\b(?:s?_?des|ds|br|ps3_host)_\w+')
UPD_RE = re.compile(r'ctx->([gf])pr\[(\d+)\] (?:[-+|&^*]|<<|>>)=')
LABEL_RE = re.compile(r'^(\w+):\s*;?$')
GOTO_RE = re.compile(r'\bgoto (\w+);')
TAIL_RE = re.compile(r'PPU_TAIL\((func_[0-9A-F]{8})\)')
CALL_RE = re.compile(r'^(?:ctx->lr = 0x[0-9A-Fa-f]+u?; )?(func_[0-9A-F]{8}|ps3_indirect_call(?:_lite)?)\(ctx\);( DRAIN_TRAMPOLINE\(ctx\);)?$')
HLE_RE = re.compile(r'^(?:ctx->lr = 0x[0-9A-Fa-f]+u?; )?(?:lv2_syscall\(ctx\)|ps3_hle_call\([^;]*, ctx\));( DRAIN_TRAMPOLINE\(ctx\);)?$')
BARE_CTX_RE = re.compile(r'\bctx\b(?!->)')
CS_DECL = re.compile(r'^(?:uint64_t|double) (_cs_\w+) = ctx->([gf])pr\[(\d+)\];$')
CS_REST = re.compile(r'^ctx->([gf])pr\[(\d+)\] = (_cs_\w+);$')
STDU = re.compile(r'^vm_write64\(ctx->gpr\[1\] \+ (-0x[0-9A-Fa-f]+|-\d+), ctx->gpr\[1\]\); ctx->gpr\[1\] \+= \1;$')
SAVE_G = re.compile(r'^vm_write64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+), ctx->gpr\[(1[4-9]|2\d|3[01])\]\);$')
SAVE_F = re.compile(r'^\{ uint64_t tmp; memcpy\(&tmp, &ctx->fpr\[(1[4-9]|2\d|3[01])\], 8\); '
                    r'vm_write64\(ctx->gpr\[1\] \+ (-?0x[0-9A-Fa-f]+|-?\d+), tmp\); \}$')
# a store of a callee-saved register to the frame: in a function that is called, of a value of the caller's nobody looks at
SAVE_V = re.compile(r'^\{ uint64_t ea = \(+ctx->gpr\[(?:1\] \+ ctx->gpr\[\d+|\d+\] \+ ctx->gpr\[1)\]\)+ & ~0xFULL; '
                    r'vm_raw_st16\(ea, &ctx->vr\[(2\d|3[01])\]\); \}$')
SPILL = re.compile(r'&ctx->vr\[(?:2\d|3[01])\]\); \}$|vm_write64\(ctx->gpr\[(?:1|11|12)\] \+ (?:-?0x[0-9A-Fa-f]+|-?\d+), (?:ctx->gpr\[(?:1[4-9]|2\d|3[01])\]|tmp)\);')
DECL_OK = re.compile(r'^(?:uint64_t|double) _cs_')
# a line of the lifter's own that only computes
PLAIN_START = re.compile(r'^(?:ctx->|vm_|\{ |PPU_FENCE|PPU_MM_SNAP|VMX_|ppu_|;|/\*|ppc_|vm\w*\(|\(void\)v)')


class Fn(object):
    __slots__ = ('name', 'chunk', 'lines', 'odd', 'blocks', 'mention', 'calls', 'tails', 'size', 'livein', 'liveout', 'snap', 'kept',
                 'icall', 'span', 'members', 'why')


def strip(l):
    return COMMENT_RE.sub('', l).strip() if '/*' in l else l.strip()


def regs(it):
    m = 0
    for k, n in it:
        m |= 1 << (int(n) + OFF[k])
    return m & ALL


def effects(s):
    """(may use, surely defines) of one line."""
    if 'pr[' not in s and '>vr[' not in s:
        return 0, 0
    if '>vr[' in s:
        dv = regs(VDEF_RE.findall(s))
        if dv:
            s = VDEF_RE.sub('(', s)
        elif 'vm_raw_st16(' not in s:   # some other way to touch one: read and written
            dv = regs(VANY_RE.findall(s))
        u, d = effects_gf(s)
        return u, d | dv
    return effects_gf(s)


def effects_gf(s):
    d = regs(DEF_RE.findall(s)) | regs(DEFC_RE.findall(s))
    rest = DEFC_RE.sub('', DEF_RE.sub('', s)) if d else s
    return regs(REG_RE.findall(rest)), d | regs(UPD_RE.findall(s))


def classify(lines):
    """Why the function has to stay as it is, or None. `lines`: stripped."""
    for s in lines:
        if not s:
            continue
        if s.count('{') != s.count('}') or 'DS_SETJMP' in s or 'static ' in s or '//' in s:
            return s
        if BARE_CTX_RE.search(s) and not CALL_RE.match(s) and not HLE_RE.match(s):
            return s
        if 'g_trampoline_fn' in s:
            return s
        if HAND.search(s):           # a patch by hand: may use what is defined just above it
            return s
        if 'if (' in s and (DEF_RE.search(s) or DEFC_RE.search(s) or UPD_RE.search(s)
                            or not re.search(r'goto \w+;$|return;$|PPU_TAIL\(\w+\); \}$', s)):
            return s
        if s[0] == '#':
            return s
        if 'PPU_TAIL' in s or 'goto ' in s or 'return' in s or LABEL_RE.match(s):
            if 'return' in s and not re.match(r'^(?:if \(.*\) )?return;$|^switch .*\} return;$', s):
                return s
            continue
        if not PLAIN_START.match(s) and not DECL_OK.match(s) and not CALL_RE.match(s) and not HLE_RE.match(s) \
                and not s.startswith('if ('):
            return s
    return None


def parse_chunk(name, text):
    out = []
    for m in FN_RE.finditer(text):
        f = Fn()
        f.name = m.group(1)
        f.chunk = name
        f.span = (m.start(), m.end())
        f.lines = [strip(l) for l in m.group(2).split('\n')]
        f.lines = [l for l in f.lines if l and l != ';']
        f.why = classify(f.lines)
        f.odd = f.why is not None
        f.members = None
        f.livein = 0
        f.liveout = BASE_OUT
        if not f.odd:
            drop_saves(f)
        summarise(f)
        out.append(f)
    return out


def drop_saves(f):
    """The prologue's register saves: stores of a callee-saved register the function has not written, below the frame it
    has just made (or below r1 before it makes one)."""
    keep = []
    made = False
    touched = 0
    i = 0
    n = len(f.lines)
    while i < n:
        s = f.lines[i]
        if s.endswith(':') or 'goto ' in s or 'PPU_TAIL' in s or 'return' in s or CALL_RE.match(s) or HLE_RE.match(s) \
                or s.startswith('switch'):
            break
        if STDU.match(s):
            made = True
        m = SAVE_G.match(s)
        g = SAVE_F.match(s) if not m else None
        if m or g:
            off = int(m.group(1) if m else g.group(2), 0)
            bit = gb(int(m.group(2))) if m else fb(int(g.group(1)))
            if not (touched & bit) and (made or off < 0):
                i += 1
                continue
        v = SAVE_V.match(s) if made else None
        if v and not touched & vb(int(v.group(1))):
            i += 1
            continue
        u, d = effects(s)
        if not CS_DECL.match(s):
            touched |= d
        keep.append(s)
        i += 1
    f.lines = keep + f.lines[i:]


def summarise(f):
    f.mention = 0
    f.calls = []
    f.tails = []
    f.icall = False
    f.kept = 0
    for s in f.lines:
        if '_cs_' in s:
            m = CS_DECL.match(s)
            if m:
                f.kept |= regs([(m.group(2), m.group(3))]) & N
        if 'pr[' in s or '>vr[' in s:
            f.mention |= regs(REG_RE.findall(s))
        if 'func_' in s:
            if 'PPU_TAIL(' in s:
                f.tails += TAIL_RE.findall(s)
            else:
                f.calls += re.findall(r'\b(func_[0-9A-F]{8})\b', s)
        if 'indirect_call' in s:
            f.icall = True
    f.size = len(f.lines)
    f.blocks = None


MAX_MERGED = 5000


def merge(F):
    """Puts the pieces reached only by tail calls from one function back into it. Returns the number of pieces placed."""
    called = set()
    tailed = collections.defaultdict(set)
    for f in F.values():
        for c in f.calls:
            called.add(c)
        for t in f.tails:
            tailed[t].add(f.name)
    root = {}
    # a piece belongs to the function all its tail callers belong to; repeated until nothing changes
    cand = [n for n, f in F.items() if n not in called and n in tailed and not f.odd]
    size = {n: f.size for n, f in F.items()}
    members = collections.defaultdict(list)
    changed = True
    while changed:
        changed = False
        for n in cand:
            if n in root:
                continue
            r = set(root.get(p, p) for p in tailed[n] if p != n)
            if len(r) != 1:
                continue
            r = r.pop()
            if F[r].odd or r == n or r in root:
                continue
            # n may already own pieces of its own: they move along
            add = size[n]
            if size[r] + add > MAX_MERGED or F[r].chunk is None:
                continue
            own = members.pop(n, [])
            root[n] = r
            members[r].append(n)
            for o in own:
                root[o] = r
                members[r].append(o)
            size[r] += add
            changed = True
    for r, ms in members.items():
        F[r].members = ms
    return root


def join(F, f):
    """The text of f with its pieces: labels made unique, tail calls inside become gotos, the pieces' declarations first."""
    names = [f.name] + f.members
    inside = set(names)
    out = []
    for k, n in enumerate(names):
        tag = n[5:]
        body = F[n].lines
        out.append('_E_%s:' % tag)
        for s in body:
            if s == 'PPU_MM_SNAP':
                continue
            m = LABEL_RE.match(s)
            if m:
                out.append('%s_%s:' % (m.group(1), tag))
                continue
            if 'goto ' in s:
                s = GOTO_RE.sub(lambda g: 'goto %s_%s;' % (g.group(1), tag), s)
            if '_cs_' in s:
                s = re.sub(r'\b_cs_(\w+)', lambda g: '_cs_%s_%s' % (g.group(1), tag), s)
            if 'PPU_TAIL(' in s:
                s = TAIL_RE.sub(lambda g: ('goto _E_%s' % g.group(1)[5:]) if g.group(1) in inside else g.group(0), s)
            out.append(s)
    return out


# ---- control flow -------------------------------------------------------------------------------------------------------
RET, TAIL, ITAIL, CALL, ICALL, HLE = range(6)


def build(lines, entry=False):
    """Blocks: [events, successors (block numbers), terminators]. An event is (use, def) or (kind, callee, line number)."""
    lab = {}
    starts = [0]
    for i, s in enumerate(lines):
        if s.endswith(':') and LABEL_RE.match(s):
            lab[s[:-1]] = i
            if i:
                starts.append(i)
        elif ('goto ' in s or 'PPU_TAIL' in s or 'return' in s) and i + 1 < len(lines):
            starts.append(i + 1)
    starts = sorted(set(starts))
    num = {}
    k = -1
    ss = set(starts)
    for i in range(len(lines)):
        if i in ss:
            k += 1
        num[i] = k
    blocks = []
    for bi, a in enumerate(starts):
        b = starts[bi + 1] if bi + 1 < len(starts) else len(lines)
        ev = []
        use = de = 0
        succ = []
        fall = True
        for i in range(a, b):
            s = lines[i]
            c = CALL_RE.match(s) if '(ctx)' in s else None
            if c or ('ctx)' in s and HLE_RE.match(s)):
                if use or de:
                    ev.append((use, de))
                    use = de = 0
                if not c:
                    ev.append((HLE, None, i))
                elif c.group(1).startswith('func_'):
                    ev.append((CALL, c.group(1), i))
                else:
                    ev.append((ICALL, None, i))
                continue
            m = CS_DECL.match(s) if '_cs_' in s else None
            if m or ('_cs_' in s and CS_REST.match(s)):
                if use or de:
                    ev.append((use, de))
                    use = de = 0
                if m:
                    ev.append(('save', m.group(1), regs([(m.group(2), m.group(3))])))
                else:
                    r = CS_REST.match(s)
                    ev.append(('rest', r.group(3), regs([(r.group(1), r.group(2))])))
                continue
            u, d = effects(s)
            if entry and u & N and SPILL.search(s):
                u &= ~N
            use |= u & ~de
            de |= d
            cond = s.startswith('if')
            tl = TAIL_RE.findall(s) if 'PPU_TAIL(' in s else ()
            gt = GOTO_RE.findall(s) if 'goto ' in s else ()
            it = 'PPU_TAIL_ICALL' in s
            rt = 'return;' in s and not it
            if tl or gt or it or rt:
                if use or de:
                    ev.append((use, de))
                    use = de = 0
                for g in gt:
                    succ.append(num[lab[g]])
                for t in tl:
                    ev.append((TAIL, t, i))
                if it:
                    ev.append((ITAIL, None, i))
                if rt:
                    ev.append((RET, None, i))
                fall = cond
        if use or de:
            ev.append((use, de))
        if fall:
            if bi + 1 < len(starts):
                succ.append(bi + 1)
            else:
                ev.append((RET, None, -1))
        blocks.append((ev, succ))
    return blocks


def live(f, F, iout, note=None, record=None):
    """Backward liveness of one function under the present LIVEIN/LIVEOUT. note(callee or None, mask): what a call's
    caller reads afterwards. record: line number -> registers live after the call there."""
    B = f.blocks
    nb = len(B)
    inn = [0] * nb
    cs_live = set()
    preds = [[] for _ in range(nb)]
    for i, (_, su) in enumerate(B):
        for s in su:
            preds[s].append(i)
    out = f.liveout | (iout if True else 0)
    again = True
    while again:
        again = False
        work = list(range(nb))
        inq = [True] * nb
        while work:
            i = work.pop()
            inq[i] = False
            ev, su = B[i]
            l = 0
            for s in su:
                l |= inn[s]
            for e in reversed(ev):
                k = e[0]
                if len(e) == 2:
                    l = (l & ~e[1]) | e[0]
                elif k == 'rest':
                    if l & e[2]:
                        if e[1] not in cs_live:
                            cs_live.add(e[1])
                            again = True
                    l &= ~e[2]
                elif k == 'save':
                    if e[1] in cs_live:
                        l |= e[2]
                elif k == CALL:
                    if note:
                        note(e[1], l & V)
                    if record is not None:
                        record[e[2]] = l
                    l = (l & N) | F[e[1]].livein if e[1] in F else (l & N) | ARGS
                elif k == ICALL:
                    if note:
                        note(None, l & V)
                    if record is not None:
                        record[e[2]] = l & (N | IRET)
                    l = (l & N) | ARGS
                elif k == HLE:
                    if record is not None:
                        record[e[2]] = l
                    l |= ARGS
                elif k == TAIL:
                    if note:
                        note(e[1], out)
                    l |= F[e[1]].livein if e[1] in F else ARGS
                elif k == ITAIL:
                    if note:
                        note(None, out)
                    l |= TARGS | out
                else:
                    l |= out
            if l != inn[i]:
                inn[i] |= l
                for p in preds[i]:
                    if not inq[p]:
                        inq[p] = True
                        work.append(p)
    return inn[0]


def solve(F, order):
    """LIVEIN and LIVEOUT of every function, to a fixed point."""
    users = collections.defaultdict(set)
    for f in order:
        for c in f.calls:
            users[c].add(f.name)
        for t in f.tails:
            users[t].add(f.name)
    iout = [BASE_OUT]
    called = set(c for f in order for c in f.calls)
    byname = {f.name: f for f in order}
    work = collections.deque(f.name for f in order)
    inq = set(work)
    steps = 0

    def push(n):
        if n not in inq and n in byname:
            inq.add(n)
            work.append(n)

    while work:
        n = work.popleft()
        inq.discard(n)
        f = byname[n]
        steps += 1

        def note(callee, mask):
            if callee is None:
                mask &= IRET
                if mask & ~iout[0]:
                    iout[0] |= mask
                    for x in byname:
                        push(x)
            else:
                g = byname.get(callee)
                if g is not None and mask & ~g.liveout:
                    g.liveout |= mask
                    push(callee)
        if f.odd:
            # left as it is: reads whatever it names, and passes on whatever its callees read
            # A function that is called finds nothing in r14..r31 but what it puts on its stack; a piece finds its owner's.
            li = (f.mention & (V if f.name in called else ALL)) | (f.liveout & V) | iout[0]
            for c in f.calls + f.tails:
                g = byname.get(c)
                li |= g.livein if g is not None else ARGS
                note(c, (f.mention & V) | f.liveout)
            if f.icall:
                li |= ARGS
        else:
            li = live(f, byname, iout[0], note)
            if n in called:              # what it keeps for its caller it does not take from it
                li &= ~f.kept
        if li & ~f.livein:
            f.livein |= li
            for u in users[n]:
                push(u)
    return iout[0], steps


# ---- output ----------------------------------------------------------------------------------------------------------------
def bits(m):
    while m:
        b = m & -m
        yield b.bit_length() - 1
        m ^= b


def store(m):
    return ''.join('PPU_VST(%d, v%d); ' % (n, n) if k == 'v' else 'ctx->%s[%d] = %s%d; ' % (FILE[k], n, k, n) for k, n in map(reg, bits(m)))


def load(m):
    return ''.join('v%d = PPU_VLD(%d); ' % (n, n) if k == 'v' else '%s%d = ctx->%s[%d]; ' % (k, n, FILE[k], n) for k, n in map(reg, bits(m)))


def local(s):
    return REG_RE.sub(lambda m: ('%s%s' % m.groups()) if (1 << (int(m.group(2)) + OFF[m.group(1)])) & ALL
                      else m.group(0), s)


def emit(f, F, iout):
    lines = f.lines
    B = f.blocks
    rec = {}
    entry = live(f, F, iout, record=rec)
    out = f.liveout | iout
    # registers that need a local: those named, and callee-saved ones that live across a call
    T = f.mention
    for l in rec.values():
        T |= l & N
    # forward: which locals ctx does not hold
    nb = len(B)
    din = [None] * nb
    din[0] = 0
    work = [0]

    def step(ev, d, plan=None):
        for e in ev:
            k = e[0]
            if len(e) == 2:
                d |= e[1]
                # a register written on one side of a condition is in `use` only: see effects()
            elif k == 'rest':
                d |= e[2]
            elif k == 'save':
                pass
            elif k in (CALL, ICALL, HLE):
                need = F[e[1]].livein if k == CALL and e[1] in F else ARGS
                after = rec[e[2]] & T
                if k == HLE:
                    need |= after & V
                if plan is not None:
                    plan[e[2]] = (d & need, after & V)
                d = (d & ~V) | (N & T if k != HLE else d & N)
            elif plan is not None:
                if k == TAIL:
                    plan.setdefault(e[2], {})[e[1]] = d & (F[e[1]].livein if e[1] in F else ARGS)
                elif k == ITAIL:
                    plan.setdefault(e[2], {})['i'] = d & (TARGS | N | out)
                else:
                    plan.setdefault(e[2], {})['r'] = d & out
        return d

    while work:
        i = work.pop()
        d = step(B[i][0], din[i])
        for s in B[i][1]:
            n = d if din[s] is None else din[s] | d
            if n != din[s]:
                din[s] = n
                work.append(s)
    plan = {}
    for i in range(nb):
        if din[i] is not None:
            step(B[i][0], din[i], plan)
    o = []
    snap = any(s == 'PPU_MM_SNAP' for s in lines) or f.snap
    head = []
    if snap:
        head.append('    PPU_MM_SNAP')
    ld = entry & T
    for b in bits(T):
        k, n = reg(b)
        src = ('PPU_VLD(%d)' % n if k == 'v' else 'ctx->%s[%d]' % (FILE[k], n)) if ld >> b & 1 else '0' if k != 'v' else '{}'
        head.append('    %s %s%d = %s; (void)%s%d;' % (TYPE[k], k, n, src, k, n))
    seen = set()
    for s in lines:
        m = CS_DECL.match(s) if '_cs_' in s else None
        if m and m.group(1) not in seen:
            seen.add(m.group(1))
            head.append('    %s %s = 0;' % ('uint64_t' if m.group(2) == 'g' else 'double', m.group(1)))
    for i, s in enumerate(lines):
        if s == 'PPU_MM_SNAP':
            continue
        if s.endswith(':') and LABEL_RE.match(s):
            o.append(s + ' ;')
            continue
        m = CS_DECL.match(s) if '_cs_' in s else None
        if m:
            o.append('        ' + local('%s = ctx->%spr[%s];' % (m.group(1), m.group(2), m.group(3))))
            continue
        p = plan.get(i)
        if p is None:
            o.append('        ' + local(s))
            continue
        if isinstance(p, tuple):
            st, ls = p
            j = s.rfind('func_') if 'func_' in s else -1
            c = CALL_RE.match(s)
            at = c.start(1) if c else (s.find('lv2_syscall') if 'lv2_syscall' in s else s.find('ps3_hle_call'))
            o.append('        ' + s[:at] + store(st) + s[at:] + ' ' + load(ls))
            continue
        t = local(s)
        for k, m in p.items():
            fl = store(m)
            if not fl:
                continue
            if k == 'r':
                a, _, z = t.rpartition('return;')
                t = a + '{ ' + fl + 'return; }' + z
            elif k == 'i':
                t = re.sub(r'(PPU_TAIL_ICALL\(\w+\);)', lambda g: '{ ' + fl + g.group(1) + ' }', t, count=1)
            else:
                t = t.replace('PPU_TAIL(%s);' % k, '{ ' + fl + 'PPU_TAIL(%s); }' % k)
        o.append('        ' + t)
    p = plan.get(-1)
    if p and p.get('r'):
        o.append('        ' + store(p['r']))
    return 'void %s(ppu_context* __restrict ctx) {\n%s\n}' % (f.name, '\n'.join(head + o))


KEEP = '''
/* A vector register as a local: a NEON value. A union of words is taken apart into two 64-bit halves by the compiler. */
#ifdef __aarch64__
#include <arm_neon.h>
typedef uint8x16_t ppu_vl;
#define PPU_VLD(n) vld1q_u8(ctx->vr[n].b)
#define PPU_VST(n, v) vst1q_u8(ctx->vr[n].b, (v))
#else
typedef ppu_vr ppu_vl;
#define PPU_VLD(n) ctx->vr[n]
#define PPU_VST(n, v) (ctx->vr[n] = (v))
#endif
/* lift_regs.py: ctx->gpr[14..31] and fpr[14..31] mean nothing after a call into the lifted code. Code that works on ctx itself
 * keeps them over its calls. */
#if defined(__cplusplus) && !defined(PPU_KEEP_NV)
#include <string.h>
struct ppu_keep_nv {
    ppu_context* c; uint64_t g[18]; double f[18]; ppu_vr v[12];
    explicit ppu_keep_nv(ppu_context* x) : c(x) { memcpy(g, &x->gpr[14], sizeof g); memcpy(f, &x->fpr[14], sizeof f); memcpy(v, &x->vr[20], sizeof v); }
    ~ppu_keep_nv() { memcpy(&c->gpr[14], g, sizeof g); memcpy(&c->fpr[14], f, sizeof f); memcpy(&c->vr[20], v, sizeof v); }
};
#define PPU_KEEP_NV(ctx, ...) do { ppu_keep_nv _keep(ctx); __VA_ARGS__; } while (0)
#endif
'''
ODD_CALL = re.compile(r'(?<![\w(])((?:func_[0-9A-F]{8}|ps3_indirect_call(?:_lite)?|lv2_syscall)\(ctx\)|ps3_hle_call\([^;{}]*?, ctx\));'
                      r'( DRAIN_TRAMPOLINE\(ctx\);)?')


def keep_odd(text):
    return ODD_CALL.sub(lambda m: 'PPU_KEEP_NV(ctx, %s;%s);' % (m.group(1), m.group(2) or ''), text)


CHECK = '''
extern "C" int ps3_fncheck_want(unsigned* n, unsigned* c);
extern "C" void ps3_fncheck(const char*, void (*)(void*), void (*)(void*), void*, size_t (*)(void*, uint8_t*), uint8_t*, size_t, uint32_t, uint32_t);
static size_t ppu_check_state(void* p, uint8_t* o)
{
    ppu_context* c = (ppu_context*)p;
    memcpy(o, &c->gpr[1], 24); memcpy(o + 24, &c->fpr[1], 8);
    return %s;
}
'''


def check(F, f, texts, iout):
    """Both versions of f and the choice between them (runtime/diag/fn_check.c)."""
    names = [f.name] + (f.members or [])
    out = []
    for n in names:
        out.append('void %s__o(ppu_context* __restrict ctx);' % n)
    for n in names:
        t = keep_odd(texts[n])
        t = re.sub(r'^void %s\(' % n, 'void %s__o(' % n, t)
        out.append(re.sub(r'PPU_TAIL\((func_\w+)\)', lambda m: 'PPU_TAIL(%s__o)' % m.group(1) if m.group(1) in names else m.group(0), t))
    out.append(re.sub(r'^void %s\(' % f.name, 'void %s__n(' % f.name, emit(f, F, iout)))
    # r3 / f1 only if some caller reads them
    n = 32 if (f.liveout | iout) & fb(1) else 24
    ret = '24' if n == 24 else '32'
    out.append(CHECK.replace('ppu_check_state', 'chk_' + f.name) % ret)
    out.append('void %s(ppu_context* __restrict ctx) {\n    static unsigned n, c;\n'
               '    if (__builtin_expect(ps3_fncheck_want(&n, &c), 0))\n'
               '        ps3_fncheck("%s", (void (*)(void*))%s__o, (void (*)(void*))%s__n, ctx, chk_%s, 0, 0,\n'
               '                    (uint32_t)ctx->gpr[1] - 0x10000u, (uint32_t)ctx->gpr[1]);\n'
               '    PPU_TAIL(%s__n);\n}' % ((f.name,) * 6))
    return '\n'.join(out)


def run(chunks, log=print, checks=()):
    """chunks: {file name: text}. Returns the same with the functions rewritten."""
    F = {}
    per = {}
    for name in sorted(chunks):
        fs = parse_chunk(name, chunks[name])
        per[name] = fs
        for f in fs:
            F[f.name] = f
    odd = [f for f in F.values() if f.odd]
    root = merge(F)
    whole = {}
    for f in F.values():
        f.snap = False
    for f in list(F.values()):
        if f.members:
            g = Fn()
            g.name, g.chunk, g.odd, g.why, g.span = f.name, f.chunk, False, None, f.span
            g.members = f.members
            g.lines = join(F, f)
            g.snap = any('PPU_MM_SNAP' in F[n].lines for n in [f.name] + f.members)
            whole[f.name] = g
    for n, g in whole.items():
        g.livein, g.liveout = 0, BASE_OUT
        summarise(g)
        g.calls = [c for c in g.calls]
        F[n] = g
    order = list(F.values())
    checks = set(checks)
    texts = {f.name: chunks[n][f.span[0]:f.span[1]] for n, fs in per.items() for f in fs} if checks else {}
    called = set(c for f in order for c in f.calls)
    for f in order:
        if not f.odd:
            f.blocks = build(f.lines, f.name in called)
    iout, steps = solve(F, order)
    res = {}
    for name, fs in per.items():
        text = chunks[name]
        parts = []
        at = 0
        for f in fs:
            a, b = f.span
            parts.append(keep_odd(text[at:a]))
            g = F[f.name]
            parts.append((keep_odd(text[a:b]) if g.mention & N else text[a:b]) if g.odd else check(F, g, texts, iout) if g.name in checks else emit(g, F, iout))
            at = b
        parts.append(keep_odd(text[at:]))
        res[name] = ''.join(parts)
    nv = [f for f in order if f.livein & N]
    log('lift_opt: regs: %d functions, %d left as they are, %d pieces put back into %d functions, %d steps; read after an '
        'indirect call: %s; %d functions take a callee-saved register from their caller'
        % (len(order), len(odd), len(root), len(whole), steps,
           ' '.join('%s%d' % reg(b) for b in bits(iout)), len(nv)))
    return res, F, odd
