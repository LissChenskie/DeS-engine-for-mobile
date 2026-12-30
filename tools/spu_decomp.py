#!/usr/bin/env python3
"""spu_decomp.py <lifted spu_recomp.c> <function address>...: the lifted SPU code as short C-like lines, for reading.

An SPU has only 16-byte loads and stores, so a word access is a load, a rotate and a shuffle. Registers are followed as
expressions inside a block and those patterns are folded back: w32(a) reads a word, *w32(a) = v writes one. What is not
recognised is printed as it is. The output is a reading aid for docs/ENGINE2.md, never compiled."""
import re, sys

src = open(sys.argv[1]).read()
FN = {int(m[1], 16): m[2] for m in
      re.finditer(r'\nvoid \w+_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{(.*?)\n\}', src, re.S)}
M = 0xFFFFFFFF
C = lambda v: ('c', v & M)
isc = lambda e: e[0] == 'c'
sgn = lambda v: v - (1 << 32) if v & 0x80000000 else v

def add(a, b):
    if isc(a): a, b = b, a
    if isc(a): return C(a[1] + b[1])
    if isc(b):
        if b[1] == 0: return a
        if a[0] == '+' and isc(a[2]): return add(a[1], C(a[2][1] + b[1]))
        return ('+', a, b)
    if a[0] == '+' and isc(a[2]): return add(add(a[1], b), a[2])
    if b[0] == '+' and isc(b[2]): return add(add(a, b[1]), b[2])
    return ('+',) + tuple(sorted((a, b), key=repr))

def aligned(e):
    """1 when the address is known to be a multiple of 16 (the structures are)."""
    if isc(e): return e[1] % 16 == 0
    if e[0] == '+' : return aligned(e[1]) and aligned(e[2])
    return e[0] in ('r', 'w32', 'q') or (e[0] == '<<' and isc(e[2]) and e[2][1] >= 4) or (e[0] == '&' and isc(e[2]) and e[2][1] % 16 == 0)

def split(e):
    """address -> (aligned base, offset 0..15) or None"""
    b, k = (e[1], e[2][1]) if e[0] == '+' and isc(e[2]) else (C(0), e[1]) if isc(e) else (e, 0)
    if not aligned(b): return None
    return add(b, C(k & ~15 & M)), k & 15

def word(q, k):
    """the word at byte k of quad expression q"""
    k &= 15
    if q[0] == 'Q':
        return ('w32', add(q[1], C(k)))
    if q[0] == 'spl' or (isc(q) and k % 4 == 0): return q if isc(q) else q[1]
    if q[0] == 'ins' and k % 4 == 0:
        _, v, base, at, n = q
        if isc(at) and n == 4: return v if at[1] == k else word(base, k)
    if q[0] == 'rot': return word(q[1], k + q[2])
    if k == 0: return q
    return ('byt', q, C(k))

def pref(e):
    if e[0] in ('Q', 'ins', 'rot'): return word(e, 0)
    return e

def op(name, a):
    p = [pref(x) if not isinstance(x, int) else x for x in a]
    if name in ('il', 'ila'): return C(a[0])
    if name == 'ilhu': return C(a[0] << 16)
    if name == 'iohl': return C(p[0][1] | a[1]) if isc(p[0]) else ('|', p[0], C(a[1]))
    if name == 'a': return add(p[0], p[1])
    if name == 'ai': return add(p[0], C(a[1]))
    if name == 'sf': return C(p[1][1] - p[0][1]) if isc(p[0]) and isc(p[1]) else ('-', p[1], p[0])
    if name == 'sfi': return ('-', C(a[1]), p[0]) if not isc(p[0]) else C(a[1] - p[0][1])
    if name in ('ori', 'xori') and a[1] == 0: return a[0]
    if name == 'or' and a[0] == a[1]: return a[0]
    B = {'andi': '&', 'ori': '|', 'xori': '^', 'and': '&', 'or': '|', 'xor': '^', 'shli': '<<', 'shl': '<<', 'ceqi': '==', 'ceq': '==',
         'cgti': '>', 'cgt': '>', 'clgti': '>u', 'clgt': '>u', 'mpyi': '*', 'mpyui': '*', 'mpyu': '*'}
    if name in B:
        x, y = p[0], (C(a[1]) if isinstance(a[1], int) else p[1]); o = B[name]
        if isc(x) and isc(y):
            f = {'&': lambda: x[1] & y[1], '|': lambda: x[1] | y[1], '^': lambda: x[1] ^ y[1], '<<': lambda: x[1] << y[1] if y[1] < 32 else 0}
            if o in f: return C(f[o]())
        if o == '^' and isc(y) and y[1] == M: return ('~', x)
        return (o, x, y)
    if name == 'rotmi': return ('>>u', p[0], C(-a[1] & 63))
    if name == 'rotmai': return ('>>', p[0], C(-a[1] & 63))
    if name == 'andc': return ('&~', p[0], p[1])
    if name in ('rotqbyi', 'shlqbyi'):
        k = a[1] & 31
        if k == 0: return a[0]
        q = a[0]
        if q[0] == 'rot': return ('rot', q[1], (q[2] + k) & 15)
        return ('rot', q, k & 15)
    if name == 'rotqby':
        q, s = a[0], p[1]
        if q[0] == 'Q':
            if s == q[2]: return ('w32', s)
            sp, sq = split(s), split(q[2])
            if sp and sq and sp[0] == sq[0]: return ('w32', s)
            if isc(s): return ('rot', q, s[1] & 15)
            if sp: return ('rot', q, sp[1])
        return ('rotqby', q, s)
    if name in ('cwd', 'chd', 'cbd', 'cdd'): return ('mask', add(p[0], C(a[1])), {'cwd': 4, 'chd': 2, 'cbd': 1, 'cdd': 8}[name])
    if name in ('cwx', 'chx', 'cbx', 'cdx'): return ('mask', add(p[0], p[1]), {'cwx': 4, 'chx': 2, 'cbx': 1, 'cdx': 8}[name])
    if name == 'shufb' and a[2][0] == 'mask':
        at, n = a[2][1], a[2][2]; sp = split(at)
        return ('ins', p[0] if n == 4 else a[0], a[1], C(sp[1]) if sp else at, n)
    if name == 'selb': return ('sel', p[2], a[1], a[0])
    if name == 'fsmbi': return C(M if a[0] == 0xFFFF else 0) if a[0] in (0, 0xFFFF) else ('fsmbi', C(a[0]))
    return (name,) + tuple(C(x) if isinstance(x, int) else x for x in a)

def show(e, d=0):
    t = e[0]
    if t == 'c': return hex(e[1]) if 9 < e[1] < 0xFFFF0000 else str(sgn(e[1]))
    if t == 'r': return e[1]
    if t == 'Q': return 'q128(%s)' % show(e[2])
    if t == 'w32': return 'w32(%s)' % show(e[1])
    if t == 'rot': return '%s<<<%d' % (show(e[1]), e[2])
    if t == 'ins': return 'ins%d(%s @%s in %s)' % (e[4], show(e[1]), show(e[3]), show(e[2]))
    if t == 'sel': return '(%s ? %s : %s)' % (show(e[1]), show(e[2]), show(e[3]))
    if t == '~': return '~' + show(e[1])
    if t == 'mask': return 'mask(%s)' % show(e[1])
    if len(e) == 3 and not t[0].isalpha(): return '(%s %s %s)' % (show(e[1]), t, show(e[2]))
    return '%s(%s)' % (t, ', '.join(show(x) if isinstance(x, tuple) else str(x) for x in e[1:]))

def block(a, out, entry):
    R = {}
    get = lambda n: R.setdefault(n, ('r', ('arg%d' % (n - 2) if entry and 3 <= n <= 9 else 'sp' if n == 1 else 'r%d' % n)))
    names = [0]
    def name(e):
        """long expressions get a name, so that lines stay short"""
        s = show(e)
        if len(s) < 60: return e
        names[0] += 1; n = 't%d' % names[0]; out.append('  %s = %s' % (n, s)); return ('r', n)
    lab = []
    for l in FN[a].split('\n'):
        l = l.strip().rstrip(';')
        l = re.sub(r'ctx->gpr\[(\d+)\](\._u32\[0\])?', r'R\1', l)
        if not l or l.startswith('/*') or l.startswith('loc_'): continue
        def val(x):
            x = x.strip()
            m = re.fullmatch(r'R(\d+)', x)
            if m: return get(int(m[1]))
            return int(x, 0)
        def addr(x):
            e = C(0)
            for part in x.split(' + '):
                v = val(part); e = add(e, C(v) if isinstance(v, int) else pref(v))
            return e
        m = re.fullmatch(r'R(\d+) = spu_ls_read128\(ctx, (.*)\)', l)
        if m:
            e = addr(m[2]); sp = split(e); R[int(m[1])] = ('Q', sp[0] if sp else ('&', e, C(~15)), e); continue
        m = re.fullmatch(r'spu_ls_write128\(ctx, (.*), R(\d+)\)', l)
        if m:
            e, v = addr(m[1]), get(int(m[2]))
            if show(e).startswith('(sp'): continue                      # saved registers
            sp = split(e)
            todo = v
            parts = []
            while todo[0] == 'ins': parts.append(todo); todo = todo[2]
            if parts and todo[0] == 'Q':
                for p in reversed(parts):
                    at = add(sp[0], p[3]) if isc(p[3]) and sp else p[3]
                    out.append('  *w%d(%s) = %s' % (p[4] * 8, show(at), show(p[1])))
            else: out.append('  *q128(%s) = %s' % (show(e), show(v)))
            continue
        m = re.match(r'R0 = spu_link\((0x[0-9A-F]+)\);.*?spu_func_([0-9A-F]{8})\(ctx\)', l)
        if m:
            out.append('  call_%X(%s)' % (int(m[2], 16), ', '.join(show(get(n)) for n in (3, 4, 5))))
            keep = {n: v for n, v in R.items() if n >= 80 or n == 1}; R.clear(); R.update(keep); R[3] = ('r', 'ret'); continue
        m = re.fullmatch(r'if \((.*)\) \{ (?:SPU_DIRECT\(ctx, (0x[0-9A-F]+),.*|(SPU_RET).*|goto loc_([0-9A-F]+);?.*)\}?', l) or \
            re.fullmatch(r'if \((.*)\) goto loc_([0-9A-F]+)()()', l)
        if m:
            c = re.sub(r'R(\d+)', lambda k: show(pref(get(int(k[1])))), m[1])
            to = m[2] or m[4] or m[3]; out.append('  if (%s) goto %s' % (c, 'return' if m[3] else 'L_%X' % int(to, 16)))
            if not m[3]: lab.append(int(to, 16))
            continue
        m = re.match(r'\{? ?SPU_DIRECT\(ctx, (0x[0-9A-F]+)', l)
        if m:
            live = ['r%d=%s' % (n, show(v)) for n, v in sorted(R.items()) if n >= 2 and v[0] != 'mask' and v != ('r', 'r%d' % n)]
            out.append('  goto L_%X' % int(m[1], 16)); lab.append(int(m[1], 16)); FLOW[a] = live; continue
        if l.startswith('SPU_RET'): out.append('  return %s' % show(get(3))); continue
        m = re.fullmatch(r'R(\d+) = spu_(\w+)\((.*)\)', l)
        if m:
            try: args = [val(x) for x in m[3].split(', ')]
            except ValueError: R[int(m[1])] = ('r', l.split(' = ', 1)[1]); continue
            try: R[int(m[1])] = op(m[2], args)
            except Exception as x: R[int(m[1])] = ('r', '?%s' % m[2])
            if len(show(R[int(m[1])])) > 90: R[int(m[1])] = name(R[int(m[1])])
            continue
        out.append('  ' + l[:110])
    return lab

FLOW = {}
STOP = {0x4808, 0x4804, 0x4618}      # back to the queue
for arg in sys.argv[2:]:
    if arg.startswith('-'): continue
    first = int(arg, 16); seen, todo = set(), [first]
    while todo:
        a = todo.pop(0)
        if a in seen or a not in FN or (a in STOP and a != first): continue
        seen.add(a); out = []
        todo += [x for x in block(a, out, a == first) if x not in seen]
        print('L_%X:' % a)
        for l in out: print(l)
        if '-v' in sys.argv and FLOW.get(a): print('    ; ' + '; '.join(FLOW[a]))
