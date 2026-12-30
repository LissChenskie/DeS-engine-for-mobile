#!/usr/bin/env python3
"""spu_regs.py <SPU_DIR> <dst>: the second half of the ahead-of-time SPU -> ARM64 compiler.

The lifter turns an SPU image into one C function per basic block, with the 128 registers in spu_context: every instruction
loads its operands from memory and stores its result, and every branch is a call. This writes a copy of the images in which
each entry of a program (a function somebody calls, a loop's head) also exists as part of a region: all the blocks its
branches reach, in one C function, branches as gotos, registers as local variables, which the compiler keeps in NEON registers.

What the rest of the runtime sees does not change:
  - Wherever the code leaves the region or hands ctx to the runtime (a call, a DMA command, a channel that can block, a stop,
    an indirect branch) the registers written so far are stored to ctx first and ctx->pc is the block's.
  - The lifted block functions stay, under their names with __b: they run when the region may not (diagnostics on, the first
    transfer of a run, a target with the stack-reset hint), and for blocks that are no entry.
  - Registers go to ctx only as far as somebody can read them there: calls between functions of an image that are understood
    to their end pass what the callee reads and take back what it writes (class Image), and a return leaves out what none of
    the places it can return to reads. Channel commands take no registers. Whatever is not known counts as reading everything.
  - At a loop's back edge a pending interrupt is looked at as SPU_DIRECT does.
A line of a form not listed here works on ctx itself, between a store of everything written and a load of what is read later.
"""
import collections
import glob
import multiprocessing
import os
import re
import shutil
import sys

FN = re.compile(r'^void ((\w+_spu_func_)([0-9A-F]{8}))\(spu_context\* ctx\) \{\n(.*?)^\}', re.S | re.M)
CM = re.compile(r'/\*.*?\*/')
R = re.compile(r'ctx->gpr\[(\d+)\]')
SET = re.compile(r'^ctx->gpr\[(\d+)\] = (spu_\w+\([^{}]*\));$')
LSW = re.compile(r'^spu_ls_write128\(ctx, ([^{}]*)\);$')
DIR = re.compile(r'^(?:if \(([^{}]*)\) )?\{ SPU_DIRECT\(ctx, (0x[0-9A-Fa-f]+), (\w+)\); \}$')
LDIR = re.compile(r'^(ctx->gpr\[\d+\] = spu_link\(0x[0-9A-Fa-f]+\);) (\{ SPU_DIRECT\(ctx, 0x[0-9A-Fa-f]+, \w+\); \})$')
QUIET = re.compile(r'^spu_wrch\(ctx, (MFC_LSA|MFC_EAL|MFC_EAH|MFC_Size|MFC_TagID), (ctx->gpr\[\d+\])\);$')
DCALL = re.compile(r'^ctx->gpr\[(\d+)\] = spu_link\((0x[0-9A-Fa-f]+)\); \{ int32_t _si = \(int32_t\)ctx->image_id; ctx->host_depth\+\+; '
                   r'(\w+_spu_func_[0-9A-F]{8})\(ctx\); spu_drain_call\(ctx, (0x[0-9A-Fa-f]+)\); ctx->host_depth--; '
                   r'spu_img_restore\(ctx, _si\); \}$')
STOPS = re.compile(r'stop_code = (0x[0-9A-Fa-f]+)u;')
CALLF = re.compile(r'ctx->host_depth\+\+; (\w+_spu_func_[0-9A-F]{8})\(ctx\);')
LAB = re.compile(r'^(loc_\w+):\s*;?$')
GOTO = re.compile(r'^(?:if \(([^{}]*)\) )?goto (loc_\w+);$')
BARE = re.compile(r'\bctx\b(?!->gpr\[)')
MAXL = 12000
BI = re.compile(r'^ctx->pc = ctx->gpr\[(\d+)\]\._u32\[0\]; g_spu_trampoline_fn = spu_indirect_branch; return;$')
CHECK = bool(os.environ.get('SPU_CHECK'))     # keep DES_FNCHECK's hooks

PRE = '''
/* ---- tools/spu_regs.py -------------------------------------------------------------------------------------------- */
#ifndef SPU_REGION_H
#define SPU_REGION_H
extern unsigned g_spu_stack_reset_count;
typedef struct { const uint32_t* pcs; unsigned n; unsigned gen; int bad; } spu_region_info;
/* May the region run in place of its block functions? As SPU_DIRECT decides for one branch. */
static __attribute__((noinline, cold)) void spu_region_look(spu_region_info* i, unsigned gen)
{
    int bad = 0;
    for (unsigned k = 0; k < i->n; k++) bad |= g_spu_stack_reset_hint[(i->pcs[k] >> 2) & 1023u];
    __atomic_store_n(&i->bad, bad, __ATOMIC_RELAXED);
    __atomic_store_n(&i->gen, gen + 1u, __ATOMIC_RELEASE);
}
/* DES_FNCHECK: the region against its block functions, to the return of the call (runtime/diag/fn_check.c). */
int ps3_fncheck_want(unsigned* n, unsigned* c);
void ps3_fncheck(const char*, void (*)(void*), void (*)(void*), void*, size_t (*)(void*, uint8_t*), uint8_t*, size_t, uint32_t, uint32_t);
#define SPU_REGION_STATE(X, LO, HI)    /* the registers somebody can read after the return */                            \
    static size_t X##_st(void* p, uint8_t* o) { spu_context* c = (spu_context*)p; for (int i = 0; i < 128; i++)          \
        if ((i < 64 ? (LO) >> i : (HI) >> (i - 64)) & 1) memcpy(o + 16 * i, &c->gpr[i], 16); else memset(o + 16 * i, 0, 16); return 2048; }
#define SPU_REGION_CHECK(ctx, X, R, K, CALLED)                                                                          \
    static void X##_co(void* p) { spu_context* c = (spu_context*)p; const uint32_t r = c->gpr[0]._u32[0];               \
        g_spu_direct = 0; X##__b(c); if (CALLED) spu_drain_call(c, r); }                                                \
    static void X##_cn(void* p) { spu_context* c = (spu_context*)p; const uint32_t r = c->gpr[0]._u32[0];               \
        (void)R(c, K); if (CALLED) spu_drain_call(c, r); }
static inline int spu_region_ok(spu_context* ctx, spu_region_info* i)
{
    const unsigned gen = __atomic_load_n(&g_spu_stack_reset_count, __ATOMIC_ACQUIRE);
    if (__builtin_expect(__atomic_load_n(&i->gen, __ATOMIC_ACQUIRE) != gen + 1u, 0)) spu_region_look(i, gen);
    return __builtin_expect(g_spu_direct > 0 && ctx->steps && !i->bad &&
                            !(ctx->int_enable && (ctx->event_status & ctx->event_mask)), 1);
}
/* A return the caller can go on after: 1. 0: something is left for its spu_drain_call to do. */
#define SPU_R_RET(ctx, n) do { (ctx)->pc = (ctx)->gpr[n]._u32[0]; if (__builtin_expect((ctx)->host_depth != 0, 1)) return 1;   \
        g_spu_trampoline_fn = spu_indirect_branch; return 0; } while (0)
/* The barrier: a loop may wait for something another thread writes to the local store. */
#define SPU_R_INT(ctx) ({ __asm__ volatile("" ::: "memory"); __builtin_expect((ctx)->int_enable && ((ctx)->event_status & (ctx)->event_mask), 0); })
/* A register of a region is a NEON vector; the helpers take and return the union, so SPU_V / SPU_U stand between them. (With
 * the union itself as the local, clang keeps it as two 64-bit halves in general registers.) */
typedef uint32x4_t spu_v;
static inline __attribute__((always_inline)) spu_v SPU_V(u128 a) { return vld1q_u32(a._u32); }
static inline __attribute__((always_inline)) u128 SPU_U(spu_v a) { u128 r; vst1q_u32(r._u32, a); return r; }
#define SPU_L0(a) vgetq_lane_u32((a), 0)
#define SPU_R_RD(a) spu_r_rd(_ls, (a))
#define SPU_R_WR(a, v) spu_r_wr(_ls, (a), (v))
static inline __attribute__((always_inline)) spu_v spu_r_rd(const uint8_t* ls, uint32_t a)
{
    return vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(ls + (a & (SPU_LS_MASK & ~0xFu)))));
}
static inline __attribute__((always_inline)) void spu_r_wr(uint8_t* ls, uint32_t a, spu_v v)
{
    vst1q_u8(ls + (a & (SPU_LS_MASK & ~0xFu)), vrev32q_u8(vreinterpretq_u8_u32(v)));
}
/* A word of the local store on its own. The SPU has whole quadwords only: it loads one and turns it by the address, and stores by
 * putting the word into the quadword it loaded. a: the quadword's address, n: the one with the place in it. */
static inline __attribute__((always_inline)) spu_v spu_r_rw(const uint8_t* ls, uint32_t a, uint32_t n)
{
    const uint8_t* const q = ls + (a & (SPU_LS_MASK & ~0xFu));
    n &= 15u;
    if (__builtin_expect(n > 12u, 0)) {      /* across the end: the quadword goes round */
        const uint8_t b[4] = { q[n], q[(n + 1u) & 15u], q[(n + 2u) & 15u], q[(n + 3u) & 15u] };
        uint32_t w; memcpy(&w, b, 4);
        return vdupq_n_u32(__builtin_bswap32(w));
    }
    return vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vld1q_dup_u32((const uint32_t*)(const void*)(q + n)))));
}
static inline __attribute__((always_inline)) void spu_r_wd(uint8_t* ls, uint32_t a, uint32_t n, spu_v v)
{
    const uint64_t x = (uint64_t)vgetq_lane_u32(v, 0) << 32 | vgetq_lane_u32(v, 1), b = __builtin_bswap64(x);
    memcpy(ls + (a & (SPU_LS_MASK & ~0xFu)) + (n & 8u), &b, 8);
}
static inline __attribute__((always_inline)) void spu_r_ww(uint8_t* ls, uint32_t a, uint32_t n, uint32_t v)
{
    v = __builtin_bswap32(v); memcpy(ls + (a & (SPU_LS_MASK & ~0xFu)) + (n & 12u), &v, 4);
}
static inline __attribute__((always_inline)) void spu_r_wh(uint8_t* ls, uint32_t a, uint32_t n, uint32_t v)
{
    const uint16_t h = __builtin_bswap16((uint16_t)v); memcpy(ls + (a & (SPU_LS_MASK & ~0xFu)) + (n & 14u), &h, 2);
}
static inline __attribute__((always_inline)) void spu_r_wb(uint8_t* ls, uint32_t a, uint32_t n, uint32_t v)
{
    ls[(a & (SPU_LS_MASK & ~0xFu)) + (n & 15u)] = (uint8_t)v;
}
/* The commonest instructions on the vectors themselves: the same operations as in spu_helpers.h. */
#define SPU_I(x) vreinterpretq_s32_u32(x)
#define SPU_S(x) vreinterpretq_u32_s32(x)
#define SPU_X static inline __attribute__((always_inline)) spu_v
SPU_X spu_x_a(spu_v a, spu_v b) { return vaddq_u32(a, b); }
SPU_X spu_x_sf(spu_v a, spu_v b) { return vsubq_u32(b, a); }
SPU_X spu_x_and(spu_v a, spu_v b) { return vandq_u32(a, b); }
SPU_X spu_x_or(spu_v a, spu_v b) { return vorrq_u32(a, b); }
SPU_X spu_x_xor(spu_v a, spu_v b) { return veorq_u32(a, b); }
SPU_X spu_x_andc(spu_v a, spu_v b) { return vbicq_u32(a, b); }
SPU_X spu_x_selb(spu_v a, spu_v b, spu_v c) { return vbslq_u32(c, b, a); }
SPU_X spu_x_ceq(spu_v a, spu_v b) { return vceqq_u32(a, b); }
SPU_X spu_x_cgt(spu_v a, spu_v b) { return vcgtq_s32(SPU_I(a), SPU_I(b)); }
SPU_X spu_x_clgt(spu_v a, spu_v b) { return vcgtq_u32(a, b); }
SPU_X spu_x_nor(spu_v a, spu_v b) { return vmvnq_u32(vorrq_u32(a, b)); }
#define SPU_B(x) vreinterpretq_u8_u32(x)
#define SPU_WD(x) vreinterpretq_u32_u8(x)
#define SPU_H(x) vreinterpretq_s16_u32(x)
SPU_X spu_x_ai(spu_v a, int32_t i) { return vaddq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_sfi(spu_v a, int32_t i) { return vsubq_u32(vdupq_n_u32((uint32_t)i), a); }
SPU_X spu_x_ori(spu_v a, int32_t i) { return vorrq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_andi(spu_v a, int32_t i) { return vandq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_xori(spu_v a, int32_t i) { return veorq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_ceqi(spu_v a, int32_t i) { return vceqq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_cgti(spu_v a, int32_t i) { return vcgtq_s32(SPU_I(a), vdupq_n_s32(i)); }
SPU_X spu_x_clgti(spu_v a, int32_t i) { return vcgtq_u32(a, vdupq_n_u32((uint32_t)i)); }
SPU_X spu_x_ceqbi(spu_v a, int32_t i) { return SPU_WD(vceqq_u8(SPU_B(a), vdupq_n_u8((uint8_t)i))); }
SPU_X spu_x_xsbh(spu_v a) { return vreinterpretq_u32_s16(vshrq_n_s16(vshlq_n_s16(SPU_H(a), 8), 8)); }
SPU_X spu_x_xshw(spu_v a) { return SPU_S(vshrq_n_s32(vshlq_n_s32(SPU_I(a), 16), 16)); }
/* SPU byte P of a register is host byte P ^ 3, and a selector byte sits where its result goes: the index needs one xor and
 * no register has to be turned round. The two constants a selector can ask for (0xC0.. -> FF, 0xE0.. -> 80) come from a
 * table of its three top bits; an index with bit 7 set gives 0 by itself. */
SPU_X spu_x_shufb(spu_v a, spu_v b, spu_v c)
{
    static const uint8_t k[16] = { 0, 0, 0, 0, 0, 0, 0xFF, 0x80 };
    const uint8x16x2_t t = { { SPU_B(a), SPU_B(b) } };
    const uint8x16_t C = SPU_B(c);
    return SPU_WD(vorrq_u8(vqtbl2q_u8(t, veorq_u8(vandq_u8(C, vdupq_n_u8(0x9F)), vdupq_n_u8(3))),
                           vqtbl1q_u8(vld1q_u8(k), vshrq_n_u8(C, 5))));
}
SPU_X spu_x_rotqby(spu_v a, uint32_t n)
{
    static const uint8_t k[16] = { 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12 };
    const uint8x16_t i = vandq_u8(vaddq_u8(vld1q_u8(k), vdupq_n_u8((uint8_t)n)), vdupq_n_u8(15));
    return SPU_WD(vqtbl1q_u8(SPU_B(a), veorq_u8(i, vdupq_n_u8(3))));
}
#ifdef SPU_FLOAT_NATIVE
#define SPU_F(x) vreinterpretq_f32_u32(x)
#define SPU_FU(x) vreinterpretq_u32_f32(x)
SPU_X spu_x_fa(spu_v a, spu_v b) { return SPU_FU(vaddq_f32(SPU_F(a), SPU_F(b))); }
SPU_X spu_x_fs(spu_v a, spu_v b) { return SPU_FU(vsubq_f32(SPU_F(a), SPU_F(b))); }
SPU_X spu_x_fm(spu_v a, spu_v b) { return SPU_FU(vfmaq_f32(vdupq_n_f32(0.0f), SPU_F(a), SPU_F(b))); }
SPU_X spu_x_fma(spu_v a, spu_v b, spu_v c) { return SPU_FU(vfmaq_f32(SPU_F(c), SPU_F(a), SPU_F(b))); }
SPU_X spu_x_fms(spu_v a, spu_v b, spu_v c) { return SPU_FU(vfmaq_f32(vnegq_f32(SPU_F(c)), SPU_F(a), SPU_F(b))); }
SPU_X spu_x_fnms(spu_v a, spu_v b, spu_v c) { return SPU_FU(vfmsq_f32(SPU_F(c), SPU_F(a), SPU_F(b))); }
#else
#define spu_x_fa(a, b) SPU_V(spu_fa(SPU_U(a), SPU_U(b)))
#define spu_x_fs(a, b) SPU_V(spu_fs(SPU_U(a), SPU_U(b)))
#define spu_x_fm(a, b) SPU_V(spu_fm(SPU_U(a), SPU_U(b)))
#define spu_x_fma(a, b, c) SPU_V(spu_fma(SPU_U(a), SPU_U(b), SPU_U(c)))
#define spu_x_fms(a, b, c) SPU_V(spu_fms(SPU_U(a), SPU_U(b), SPU_U(c)))
#define spu_x_fnms(a, b, c) SPU_V(spu_fnms(SPU_U(a), SPU_U(b), SPU_U(c)))
#endif
#endif
'''


def strip(l):
    return CM.sub('', l).strip() if '/*' in l else l.strip()


def m_of(s):
    m = 0
    for n in R.findall(s):
        m |= 1 << int(n)
    return m


def bits(m):
    while m:
        b = m & -m
        yield b.bit_length() - 1
        m ^= b


LANE = re.compile(r'ctx->gpr\[(\d+)\]\._(\w+)\[')
XOPS = 'a sf and or xor andc selb ceq cgt clgt nor shufb fa fs fm fma fms fnms xsbh xshw'.split()
XIMM = 'ai sfi ori andi xori ceqi cgti clgti ceqbi'.split()
IMM = re.compile(r'^spu_(\w+)\((?:ctx->gpr\[(\d+)\], )?(-?\d+|-?0x[0-9A-Fa-f]+)u?\)$')
RQBY = re.compile(r'^spu_rotqby\(ctx->gpr\[(\d+)\], ctx->gpr\[(\d+)\]\)$')
XOP = re.compile(r'^spu_(%s)\(((?:ctx->gpr\[\d+\](?:, )?)+)\)$' % '|'.join(XOPS))


def loc(s):
    """An expression whose registers go to code that takes the union."""
    s = re.sub(r'ctx->gpr\[(\d+)\]\._u32\[0\]', r'SPU_L0(r\1)', s)
    s = LANE.sub(r'SPU_U(r\1)._\2[', s)
    return R.sub(r'SPU_U(r\1)', s)


def words(w):
    return '(spu_v){ %s }' % ', '.join('0x%08Xu' % (x & 0xFFFFFFFF) for x in w)


def perm(a, src):
    """SPU byte i of the result is byte src[i] of a, or 0 where src[i] is None."""
    h = [0] * 16
    for i, p in enumerate(src):
        h[i ^ 3] = 16 if p is None else p ^ 3
    return ('SPU_WD(__builtin_shufflevector(SPU_B(r%s), vdupq_n_u8(0), %s))' % (a, ', '.join(map(str, h))))


def imm(op, a, v):
    if a is None:
        w = {'il': v, 'ila': v & 0x3FFFF, 'ilhu': (v & 0xFFFF) << 16}.get(op)
        if w is not None:
            return 'vdupq_n_u32(0x%Xu)' % (w & 0xFFFFFFFF)
        if op == 'fsmbi':
            b = [255 if v >> (15 - i) & 1 else 0 for i in range(16)]
            return words([b[i] << 24 | b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3] for i in (0, 4, 8, 12)])
        return None
    if op == 'ori' and v == 0:
        return 'r' + a
    if op in XIMM:
        return 'spu_x_%s(r%s, %d)' % (op, a, v)
    if op == 'iohl':
        return 'spu_x_ori(r%s, %d)' % (a, v & 0xFFFF)
    if op == 'rotqbyi':
        return perm(a, [(i + v) & 15 for i in range(16)])
    if op == 'shlqbyi':
        v &= 31
        return perm(a, [i + v if i + v < 16 else None for i in range(16)])
    if op in ('shli', 'rotmi', 'rotmai'):
        n = v & 63 if op == 'shli' else -v & 63
        if n == 0:
            return 'r' + a
        if op == 'rotmai':
            return 'SPU_S(vshrq_n_s32(SPU_I(r%s), %d))' % (a, min(n, 31))
        if n > 31:
            return 'vdupq_n_u32(0)'
        return '%s(r%s, %d)' % ('vshlq_n_u32' if op == 'shli' else 'vshrq_n_u32', a, n)
    return None


def vec(s):
    """An expression whose value goes to a register."""
    if s.startswith('SPU_R_RD('):
        return loc(s)
    m = XOP.match(s)
    if m:
        return 'spu_x_%s(%s)' % (m.group(1), R.sub(r'r\1', m.group(2)))
    m = RQBY.match(s)
    if m:
        return 'spu_x_rotqby(r%s, SPU_L0(r%s))' % m.groups()
    m = IMM.match(s)
    if m:
        t = imm(m.group(1), m.group(2), int(m.group(3), 0))
        if t:
            return t
    m = R.fullmatch(s)
    return 'r' + m.group(1) if m else 'SPU_V(%s)' % loc(s)


def save(m):
    return ''.join('vst1q_u32(ctx->gpr[%d]._u32, r%d); ' % (b, b) for b in bits(m))


def load(m):
    return ''.join('r%d = vld1q_u32(ctx->gpr[%d]._u32); ' % (b, b) for b in bits(m))


def ls_args(a):
    """'addr, value' split at the comma outside parentheses."""
    d = 0
    for i, c in enumerate(a):
        if c in '([':
            d += 1
        elif c in ')]':
            d -= 1
        elif c == ',' and d == 0:
            return a[:i].strip(), a[i + 1:].strip()
    return None


# an operation: (kind, ...):  S set, W store, Q quiet channel, J branch, G goto label, L label, X left alone, C cold exit
def parse(name, body):
    ops = []
    for raw in body.split('\n'):
        s = strip(raw)
        if not s or s == ';':
            continue
        m = LDIR.match(s)
        for s in ([m.group(1), m.group(2)] if m else [s]):
            if s.count('{') != s.count('}') or s[0] in '#*}' or 'static ' in s or '//' in s:
                return None
            m = SET.match(s)
            if m:
                e = m.group(2)
                if e.startswith('spu_ls_read128(ctx, ') and not BARE.search(e[20:]):
                    ops.append(('S', int(m.group(1)), 'SPU_R_RD(' + e[20:]))
                    continue
                if not BARE.search(e):
                    ops.append(('S', int(m.group(1)), e))
                    continue
                if re.match(r'spu_rdch\(ctx, \w+\)$|spu_pref_u32\(spu_rchcnt\(ctx, \w+\)\)$', e):
                    ops.append(('X', s, 0, 1 << int(m.group(1)), 'rd'))
                    continue
                return None
            m = LSW.match(s)
            if m and not BARE.search(m.group(1)):
                a = ls_args(m.group(1))
                if not a:
                    return None
                ops.append(('W', a[0], a[1]))
                continue
            m = DIR.match(s)
            if m:
                ops.append(('J', m.group(1), int(m.group(2), 16), m.group(3)))
                continue
            m = QUIET.match(s)
            if m:
                ops.append(('Q', s))
                continue
            m = LAB.match(s)
            if m:
                ops.append(('L', m.group(1)))
                continue
            m = GOTO.match(s)
            if m:
                if re.search(r'\(ctx\s*[,)]', m.group(1) or ''):
                    return None         # a helper written by hand works on ctx's registers, not on a region's
                ops.append(('G', m.group(1), m.group(2)))
                continue
            if s.startswith('spu_unsupported(') or s == 'spu_arch_fence();':
                ops.append(('P', s))
                continue
            if s.startswith('spu_wrch(ctx, '):
                ops.append(('X', s, m_of(s), 0, 'wr'))
                continue
            m = re.match(r'^if \((.*?)\) \{ (.*) \}$', s)
            if m and 'return;' in m.group(2) or (m and 'SPU_RET' in m.group(2)):
                ops.append(('C', m.group(1), m.group(2)))
                continue
            if s.startswith('if ('):
                return None
            if re.search(r'\bif \(.*\breturn;$', s) and not s.startswith('if ('):
                # an operation that may end the program and may go on: a stop that waits for an event (0x110)
                ops.append(('X', s, 0, (1 << 128) - 1, 'call'))
                continue
            if re.search(r'\breturn;$', s) or re.match(r'^\{? ?SPU_RET(_REG)?\(ctx(, \d+)?\); ?\}?$', s):
                ops.append(('E', s))
                continue
            m = DCALL.match(s)
            if m and m.group(2) == m.group(4):
                ops.append(('X', s, 0, (1 << 128) - 1, 'dcall', int(m.group(1)), int(m.group(2), 16), m.group(3)))
                continue
            if CALLF.search(s) or 'spu_indirect_branch(ctx); spu_drain_call(' in s:
                ops.append(('X', s, 0, (1 << 128) - 1, 'call'))
                continue
            return None
    return ops


FULL = (1 << 128) - 1


# Compiled programs keep to the SPU calling convention where a function is reached through a register or returns out of the
# image: results and arguments from r3 up (none here needs more than 32), r80-r127 preserved, the rest scratch. The SPURS
# kernel and the policy modules are written by hand and get no such assumption.
ABI = (1 << 35) - 1 | ((1 << 48) - 1) << 80
COMPILED = set('%04d' % i for i in range(1, 12))


LASTING = (0x003, 0x100, 0x110, 0x111, 0x120)       # stops lv2 answers and the program goes on after
WAITS = ('spu_rdch_lr_wait', 'spu_getllar_poll_wait', 'spu_rdch_dispq_wait')     # take ctx and read no register


def by_hand(body, text, args=(), seen=None):
    """The registers a block written by hand (or a helper it calls) names, or FULL. args: the numbers in the helper's call."""
    seen = set() if seen is None else seen
    m = 0
    al = re.findall(r'\*\s*(?:const\s+)?(\w+) = ctx->gpr;', body)
    if re.search(r'\bgpr\b(?!\[)(?!;)', body):
        return FULL
    for x in re.findall(r'\b(?:%s)\[([^\]]*)\]' % '|'.join(['gpr'] + al), body):
        if x.isdigit():
            m |= 1 << int(x)
        elif re.match(r'^\d+ \+ \w$', x):       # a row of four or fewer in a small loop
            m |= 255 << int(x.split()[0])
        elif x.isidentifier() and args:
            m |= sum(1 << a for a in set(args) if a < 128)
        else:
            return FULL
    for f, rest in set(re.findall(r'\b(\w+)\([^()]*?\bctx\s*(?=[,)])([^()]*)', body)):
        if f in seen or f in WAITS or f.endswith('_check') or f in ('memcpy', 'if', 'while') or f.startswith('SPU_') or '_spu_func_' in f or \
                re.match(r'spu_(ls_|wrch|rdch|rchcnt|drain_call|img_restore|stop$|halt$|arch)', f):
            continue
        d = re.search(r'^\w[^\n;=]*\b%s\([^;{]*\)\s*\{.*?^\}' % f, text, re.S | re.M)
        if not d:
            return FULL
        seen.add(f)
        m |= by_hand(d.group(0)[d.group(0).index('{'):], text, [int(a) for a in re.findall(r'\b\d+\b', rest)], seen)
    return m


# lane 0 of the result comes from lane 0 of the operands alone
LANEWISE = re.compile(r'^spu_(?:a|ai|ah|ahi|sf|sfi|sfh|sfhi|and|andi|andc|andbi|andhi|or|ori|orc|orbi|orhi|xor|xori|xorbi|xorhi|nor|nand|eqv|selb'
                      r'|ceq|ceqi|ceqb|ceqbi|ceqh|ceqhi|cgt|cgti|cgtb|cgtbi|cgth|cgthi|clgt|clgti|clgtb|clgtbi|clgth|clgthi'
                      r'|shl|shli|shlh|shlhi|rot|roti|roth|rothi|rotm|rotmi|rothm|rothmi|rotma|rotmai|rotmah|rotmahi'
                      r'|mpy|mpyu|mpyi|mpyui|mpyh|mpyhh|mpyhhu|mpys|mpya|xsbh|xshw|clz|cntb|cg|bg|addx|sfx|cgx|bgx'
                      r'|fa|fs|fm|fma|fms|fnms|fceq|fcgt|fcmeq|fcmgt|cflts|cfltu|csflt|cuflt|frest|frsqest|fi)\(')
# only lane 0 of the operand (of the second one, for those that turn a quadword) counts
ONE0 = re.compile(r'^spu_(?:cwd|cbd|chd|cdd|cwx|cbx|chx|cdx|fsm|fsmh|fsmb)\(')
TURN0 = re.compile(r'^spu_(?:rotqby|rotqbi|rotqbybi|shlqby|shlqbi|shlqbybi|rotqmby|rotqmbi|rotqmbybi)\(ctx->gpr\[(\d+)\], ctx->gpr\[\d+\]\)$')


def m_wide(e, wanted=True):
    """The registers of which an expression reads more than lane 0. wanted: is more than lane 0 of its result?"""
    e = re.sub(r'ctx->gpr\[\d+\]\._u32\[0\]', '0', e)
    if ONE0.match(e) or not wanted and LANEWISE.match(e):
        return 0
    m = TURN0.match(e)
    return 1 << int(m.group(1)) if m else m_of(e)


class Image(object):
    """What each function of an image reads and writes, and which registers are read after a return."""
    def __init__(self, F, called, first, raw, tag, text):
        self.F = F
        self.hand = {n: by_hand(raw[n], text) for n in F if F[n][1] is None}
        self.abi = ABI if tag in COMPILED else FULL
        self.jump = FULL        # what a jump through a register may lead to
        self.succ = {}
        self.raw = raw
        for n, (pc, ops) in F.items():
            self.succ[n] = [o[3] for o in ops if o[0] == 'J'] if ops is not None else re.findall(r'SPU_DIRECT\(ctx, 0x[0-9A-Fa-f]+, (\w+)\)', raw[n])
        self.calls = {n: [o for o in ops or () if o[0] == 'X' and o[4] == 'dcall'] for n, (pc, ops) in F.items()}
        roots = [n for n in F if n in called or n in first]
        self.body = {}
        for f in roots:
            seen = {f}
            st = [f]
            while st:
                for t in self.succ[st.pop()]:
                    if t not in seen:
                        seen.add(t)
                        if t in F:
                            st.append(t)
            self.body[f] = seen
        # data the lifter took for code: nobody calls or jumps to it by name, and it runs into words that are no instruction
        # or into a stop with a number no program uses
        def junk(b):
            for o in F[b][1] or ():
                if o[0] == 'P' and 'unsupported' in o[1]:
                    return True
                m = STOPS.search(o[1]) if o[0] == 'E' else None
                if m and 0x200 <= int(m.group(1), 16) < 0x3FF0:
                    return True
            return False
        bad = set(b for b in F if junk(b))
        self.junk = set(f for f in roots if f not in called and self.body[f] & bad) if tag in COMPILED else set()
        self.wild = set(n for n in F if self.unknown(n))
        # a function is known when all its code, and that of everything it calls, is
        self.known = set(f for f in roots if not any(b not in F or b in self.wild for b in self.body[f]))
        while True:
            bad = [f for f in self.known if any(c[7] not in self.known for b in self.body[f] for c in self.calls[b])]
            if not bad:
                break
            self.known.difference_update(bad)
        self.out = {f: 0 for f in self.known}
        self.inn = {f: 0 for f in roots}     # of the others too: a call reads no more than this, whatever else it does
        ch = True
        while ch:
            ch = False
            for f in self.known:
                m = 0
                for b in self.body[f]:
                    m |= self.hand.get(b, 0)
                    for o in F[b][1] or ():
                        if o[0] == 'S':
                            m |= 1 << o[1]
                        elif o[0] == 'X':
                            m |= (1 << o[5] | self.out[o[7]]) if o[4] == 'dcall' else o[3]
                if m != self.out[f]:
                    self.out[f] = m
                    ch = True
        # which registers the places a function returns to can read
        owners = collections.defaultdict(set)
        for f in roots:
            for b in self.body[f]:
                owners[b].add(f)
        jumped = set(t for ts in self.succ.values() for t in ts)
        self.ret = {f: 0 for f in roots}
        for f in roots:
            if f not in called or f in jumped and f not in called:
                self.ret[f] = self.abi
        # A call or a jump through a register may go to any function: its return is then to there.
        indirect = [n for n, (pc, ops) in F.items() if any(
            o[0] in 'EC' and 'spu_indirect_branch' in o[-1] or o[0] == 'X' and o[4] == 'call' for o in ops or ())]
        if tag in COMPILED:     # a table of a switch holds blocks of the image, which are the ones nobody jumps to or calls by name
            self.jump = self.abi
        while True:
            ch = True
            while ch:
                ch = False
                for f in sorted(roots):
                    li = self.flow([b for b in self.body[f] if b in F], lambda b: 0)
                    if li[f] & ~self.inn[f]:
                        self.inn[f] |= li[f]
                        ch = True
            exitl = lambda b: FULL if not owners[b] else self.union(self.ret[f] for f in owners[b])     # noqa: E731
            self.live = self.flow(F, exitl)
            new = {f: 0 for f in roots}
            anyw = 0
            for b, (pc, ops) in F.items():
                if ops is None:         # written by hand: what it calls or goes on to may be read by it
                    for m in CALLF.finditer(raw[b]):
                        if m.group(1) in new:
                            new[m.group(1)] = FULL
                    if 'spu_indirect_branch' in raw[b]:
                        anyw = FULL
                    continue
                l = self.end(b, exitl)
                for i in range(len(ops) - 1, -1, -1):
                    o = ops[i]
                    l = self.after(b, i, l, exitl)
                    if o[0] == 'X' and o[4] == 'dcall' and o[7] in new:
                        new[o[7]] |= l
                    elif o[0] == 'X' and o[4] == 'call':
                        anyw |= l
                    l = self.step(b, o, l, exitl)
            for b in indirect:
                anyw |= exitl(b)
            ch = False
            if self.jump != FULL:
                j = self.jump | self.union(self.live[f] for f in roots if f not in self.junk)
                ch = j != self.jump
                self.jump = j
            for f in roots:
                v = self.ret[f] | new[f] | (anyw if self.taken(f) else 0)
                if v != self.ret[f]:
                    self.ret[f] = v
                    ch = True
            if not ch:
                break
        self.exitl = exitl

    @staticmethod
    def union(ms):
        m = 0
        for x in ms:
            m |= x
        return m

    def taken(self, f):
        return True         # any function's address may be in a table

    def unknown(self, n):
        ops = self.F[n][1]
        if ops is None:
            return self.hand[n] == FULL or bool(CALLF.search(self.raw[n])) or 'spu_indirect_branch' in self.raw[n]
        for o in ops:
            if o[0] == 'X' and o[4] == 'call' or o[0] in 'EC' and 'spu_indirect_branch' in o[-1]:
                return True
            if o[0] == 'E':
                m = STOPS.search(o[1])
                if m and int(m.group(1), 16) in LASTING:
                    return True
        return False

    def end(self, b, exitl):
        """Live where the block's text ends: a plain return."""
        return exitl(b)

    def after(self, b, i, l, exitl):
        return l

    def step(self, b, o, l, exitl):
        k = o[0]
        if k == 'S':
            return l & ~(1 << o[1]) | m_of(o[2])
        if k == 'W':
            return l | m_of(o[1]) | m_of(o[2])
        if k == 'Q':
            return l | m_of(o[1])
        if k == 'X':
            if o[4] == 'dcall':
                return (l & ~(1 << o[5])) | (self.inn[o[7]] & ~(1 << o[5]) if o[7] in self.inn else FULL)
            if o[4] == 'call':
                return l | self.abi
            return l & ~o[3] | o[2]
        if k == 'E':
            if 'SPU_RET' in o[1]:
                m = re.search(r'SPU_RET_REG\(ctx, (\d+)\)', o[1])
                return exitl(b) | 1 << (int(m.group(1)) if m else 0)
            if 'spu_indirect_branch' in o[1]:
                return self.abi if re.search(r'ctx->pc = 0x', o[1]) else self.jump | m_of(o[1])
            if o[1].startswith('spu_halt('):
                return 0
            m = STOPS.search(o[1])
            if m and self.abi != FULL and int(m.group(1), 16) not in LASTING:
                return m_of('ctx->gpr[3]')      # the end of the program
            return exitl(b) if o[1] == 'return;' else FULL
        if k == 'C':
            e = self.jump | m_of(o[2]) if 'indirect' in o[2] else exitl(b) | 1 | m_of(o[2]) if 'SPU_RET' in o[2] else 0
            return l | m_of(o[1]) | e
        if k == 'J':
            t = self.cur.get(o[3], FULL) if o[3] in self.F else FULL
            return (l if o[1] else 0) | m_of(o[1] or '') | t
        return l

    def block(self, b, exitl):
        ops = self.F[b][1]
        if ops is None:
            return self.hand[b] | exitl(b) | self.union(self.cur.get(t, FULL) for t in self.succ[b])
        lab = {}
        l0 = None
        while True:
            l = self.end(b, exitl)
            old = dict(lab)
            for o in reversed(ops):
                if o[0] == 'L':
                    lab[o[1]] = l
                elif o[0] == 'G':
                    l = (l if o[1] else 0) | m_of(o[1] or '') | lab.get(o[2], 0)
                else:
                    l = self.step(b, o, l, exitl)
            if lab == old:
                return l
            l0 = l
        return l0

    def flow(self, blocks, exitl):
        self.cur = {b: 0 for b in blocks}
        pred = collections.defaultdict(list)
        for b in blocks:
            for t in self.succ.get(b, ()):
                pred[t].append(b)
        work = sorted(blocks)
        inq = set(work)
        while work:
            b = work.pop()
            inq.discard(b)
            v = self.cur[b] | self.block(b, exitl)
            if v != self.cur[b]:
                self.cur[b] = v
                for q in pred[b]:
                    if q in self.cur and q not in inq:
                        inq.add(q)
                        work.append(q)
        return dict(self.cur)


class Region(object):
    """The blocks reached from an entry by branches, and by the switches among them (cases: blocks only a table leads to)."""
    def __init__(self, F, entry, cases=(), body=None):
        self.inside = {entry}
        self.size = len(F[entry][1])
        self.cases = []
        order = [entry]
        todo = 0

        def add(n):
            k = len(F[n][1])
            if n in self.inside or self.size + k > MAXL:
                return n in self.inside
            self.size += k
            self.inside.add(n)
            order.append(n)
            return True
        while True:
            while todo < len(order):
                for o in F[order[todo]][1]:
                    if o[0] == 'J' and o[3] in F and F[o[3]][1] is not None:
                        add(o[3])
                todo += 1
            if not any(o[0] in 'EC' and BI.match(o[-1]) for n in self.inside for o in F[n][1]):
                break
            lo, hi = min(F[n][0] for n in self.inside), max(F[n][0] for n in self.inside)
            new = [c for c in cases if c not in self.inside and (lo < F[c][0] < hi or body[c] & self.inside)]
            new = [c for c in new if add(c)]
            self.cases += new
            if not new:
                break
        self.names = sorted(self.inside, key=lambda n: F[n][0])
        self.entry = entry


def out0(t):
    """Leaving other than by a return: the caller has to look where to."""
    return re.sub(r'\breturn;', 'return 0;', t)


RDQ = re.compile(r'^SPU_R_RD\((.*)\)$')
TURN = re.compile(r'^spu_rotqby\(ctx->gpr\[(\d+)\], ctx->gpr\[(\d+)\]\)$')
PUT = re.compile(r'^spu_shufb\(ctx->gpr\[(\d+)\], ctx->gpr\[(\d+)\], ctx->gpr\[(\d+)\]\)$')
PLACE = re.compile(r'^spu_c([wbhd])d\(ctx->gpr\[(\d+)\], (-?\w+)\)$')
WHOLE = re.compile(r'^ctx->gpr\[(\d+)\]$')


def one_word(code, dirty, need, sync, use, de, succ, pred, liveo, had=None, gone=()):
    """Loads and stores of one word that need not go through its quadword.
    {index of a rotqby: (quadword's address, turn)}, {index of a store: (size, place, register with the value)}"""
    had = had or {}         # the stores found by the first round, and the shufbs only they needed
    N = len(code)
    wide = [0] * N          # after the operation: registers of which more than lane 0 is read later
    work = [i for i in range(N) if dirty[i] is not None]
    inq = bytearray(N)
    for w in work:
        inq[w] = 1
    winp = [0] * N
    while work:
        i = work.pop()
        inq[i] = 0
        l = 0
        for t in succ[i]:
            l |= winp[t]
        wide[i] = l
        o = code[i][1]
        k = o[0]
        if i in gone or i in had:
            u = 1 << int(had[i][2]) if i in had and had[i][0] == 'd' else 0
        elif k == 'S':
            u = m_wide(o[2], bool(l & de[i]))
        elif k == 'W':
            u = m_wide(o[1]) | m_wide(o[2])
        elif k in 'GJ':
            u = m_wide(o[1] or '')
        elif k == 'C':
            u = m_wide(o[1]) | (use[i] & ~m_of(o[1]))
        else:
            u = use[i]
        l = (l & ~de[i]) | u
        if sync[i]:
            l |= dirty[i] & need[i]
        if l != winp[i]:
            winp[i] = l
            for p in pred[i]:
                if not inq[p]:
                    inq[p] = 1
                    work.append(p)
    res = {}
    put = set()
    ver = {}                # register -> index of its last write in this stretch
    mem = 0
    read = {}               # register -> (address, versions, mem) of the quadword it holds
    made = {}               # register -> what a shufb or a cwd put into it

    def at(e):
        return e, tuple((x, ver.get(x, -1)) for x in re.findall(r'gpr\[(\d+)\]', e))
    for i in range(N):
        if dirty[i] is None:
            continue
        o = code[i][1]
        k = o[0]
        if k in 'BLEX':
            ver, read, made = {}, {}, {}
            mem += 1
            if k in 'BL':
                continue
        if k == 'S':
            d = str(o[1])
            m = TURN.match(o[2])
            if m and not wide[i] & de[i] and liveo[i] & de[i]:
                q = read.get(m.group(1))
                if q and q[2] == mem and at(q[0]) == q[:2] and not m_of(q[0]) & de[i]:
                    res[i] = (q[0], 'ctx->gpr[%s]._u32[0]' % m.group(2))
            new = None
            m = PUT.match(o[2])
            if m:
                q, c = read.get(m.group(2)), made.get(m.group(3))
                if q and c and c[0] == 'c' and q[2] == mem:
                    new = ('p', q, c, m.group(1), ver.get(m.group(1), -1), i)
            m = PLACE.match(o[2])
            if m:
                new = ('c', m.group(1), 'ctx->gpr[%s]._u32[0] + %s' % (m.group(2), m.group(3)))
                new += at(new[2])
            m = RDQ.match(o[2])
            rd = at(m.group(1)) + (mem,) if m else None
            ver[d] = i
            read.pop(d, None)
            made.pop(d, None)
            if rd and 'gpr[%s]' % d not in rd[0]:
                read[d] = rd
            if new and (new[0] == 'p' or 'gpr[%s]' % d not in new[2]):
                made[d] = new
        elif k == 'W':
            m = WHOLE.match(o[2])
            p = made.get(m.group(1)) if m else None
            if p and p[0] == 'p' and p[1][2] == mem and at(o[1]) == p[1][:2] and at(p[2][2]) == p[2][3:] and \
                    ver.get(p[3], -1) == p[4] and not liveo[i] >> int(m.group(1)) & 1:
                res[i] = (p[2][1], p[2][2], p[3])
                if not any(use[j] >> int(m.group(1)) & 1 or sync[j] for j in range(p[5] + 1, i)):
                    put.add(p[5])
            mem += 1
            # what was read from another quadword would still be right, but nothing says which one this was
    if not had and res:
        first = {i: x for i, x in res.items() if code[i][1][0] == 'W'}
        if put:
            return one_word(code, dirty, need, sync, use, de, succ, pred, liveo, first, put)
    return res


def emit(F, rg, entries, sym, im, rsym):
    switch = [e for e in rg.cases]
    """The region's C function. entries: names of blocks it can be entered at."""
    code = []           # (name, op)
    start = {}
    for n in rg.names:
        start[n] = len(code)
        code.append((n, ('B', n)))
        for o in F[n][1]:
            code.append((n, o))
        code.append((n, ('E', 'return;')))
    N = len(code)
    lab = {(n, o[1]): i for i, (n, o) in enumerate(code) if o[0] == 'L'}
    succ = [()] * N
    use = [0] * N
    de = [0] * N
    sync = [0] * N      # 1: written registers go to ctx before it; 2: only on the way out of the region
    need = [FULL] * N   # which of them
    kept = [0] * N      # 1: the others stay in the locals
    for i, (n, o) in enumerate(code):
        k = o[0]
        nx = (i + 1,) if i + 1 < N else ()
        if k == 'S':
            use[i], de[i], succ[i] = m_of(o[2]), 1 << o[1], nx
        elif k == 'W':
            use[i], succ[i] = m_of(o[1]) | m_of(o[2]), nx
        elif k == 'Q':
            use[i], succ[i] = m_of(o[1]), nx
        elif k in 'BLP':
            succ[i] = nx
        elif k == 'X':
            use[i], succ[i], de[i] = o[2], nx, o[3]
            if o[4] in ('call', 'dcall'):
                sync[i] = 1
            if o[4] == 'dcall' and o[7] in im.known:
                de[i] = im.out[o[7]] | 1 << o[5]
                need[i] = im.inn[o[7]] | im.out[o[7]]
                kept[i] = 1
        elif k == 'E':
            sync[i] = 1
            need[i] = im.step(n, o, 0, im.exitl)
            if BI.match(o[1]):
                use[i], succ[i], sync[i] = m_of(o[1]), tuple(start[c] for c in switch), 2
        elif k == 'C':
            use[i], sync[i], succ[i] = m_of(o[1]), 2, nx
            if BI.match(o[2]):
                use[i] |= m_of(o[2])
                succ[i] += tuple(start[c] for c in switch)
            need[i] = im.exitl(n) | 1 | m_of(o[2]) if 'SPU_RET' in o[2] else im.jump | m_of(o[2]) if 'indirect' in o[2] else FULL
        elif k == 'G':
            use[i] = m_of(o[1] or '')
            succ[i] = (lab[(n, o[2])],) + (nx if o[1] else ())
        elif k == 'J':
            use[i] = m_of(o[1] or '')
            t = (start[o[3]],) if o[3] in rg.inside else ()
            # out of the region, or a back edge that may have to leave for an interrupt
            if not t or F[o[3]][0] <= F[n][0]:
                sync[i] = 2
                need[i] = im.live[o[3]] if o[3] in F else FULL
            succ[i] = t + (nx if o[1] else ())
    # forward: registers whose value in ctx is old
    dirty = [None] * N
    work = [start[e] for e in entries]
    for w in work:
        dirty[w] = 0
    while work:
        i = work.pop()
        d = dirty[i]
        if sync[i] == 1:
            d = d & ~need[i] & ~de[i] if kept[i] else 0
        k = code[i][1][0]
        if k == 'S' or k == 'X' and code[i][1][4] == 'rd':
            d |= de[i]
        for s in succ[i]:
            v = d if dirty[s] is None else dirty[s] | d
            if v != dirty[s]:
                dirty[s] = v
                work.append(s)
    pred = [[] for _ in range(N)]
    for i in range(N):
        if dirty[i] is not None:
            for s in succ[i]:
                pred[s].append(i)
    livei = [0] * N
    liveo = [0] * N
    work = [i for i in range(N) if dirty[i] is not None]
    inq = bytearray(N)
    for w in work:
        inq[w] = 1
    while work:
        i = work.pop()
        inq[i] = 0
        l = 0
        for s in succ[i]:
            l |= livei[s]
        liveo[i] = l
        l = (l & ~de[i]) | use[i]
        if sync[i]:
            l |= dirty[i] & need[i]
        if l != livei[i]:
            livei[i] = l
            for p in pred[i]:
                if not inq[p]:
                    inq[p] = 1
                    work.append(p)
    word = one_word(code, dirty, need, sync, use, de, succ, pred, liveo)
    used = 0
    out = []
    targets = set()
    outs = {}
    rets = {}
    def cases(m):
        if not switch:
            return ''
        return 'switch (SPU_L0(r%s) & SPU_LS_MASK) { %s } ' % (m.group(1), ' '.join('case 0x%X: goto B_%08X;' % (F[c][0], F[c][0]) for c in switch))
    for i, (n, o) in enumerate(code):
        if dirty[i] is None:
            continue
        k = o[0]
        d = dirty[i] & need[i]
        used |= livei[i] | de[i] if k != 'X' else livei[i] | liveo[i]
        if k == 'B':
            targets.add(F[n][0])
            out.append('B_%08X: ;' % F[n][0])
        elif k == 'L':
            out.append('%s_%08X: ;' % (o[1], F[n][0]))
        elif k == 'P':
            out.append('    ' + o[1])
        elif k == 'S':
            if i in word:
                out.append('    r%d = spu_r_rw(_ls, %s, %s);' % (o[1], loc(word[i][0]), loc(word[i][1])))
            elif liveo[i] & de[i]:
                out.append('    r%d = %s;' % (o[1], vec(o[2])))
        elif k == 'W':
            if i in word:
                f, at, v = word[i]
                v = 'r%s' % v if f == 'd' else 'SPU_L0(r%s)' % v
                out.append('    spu_r_w%s(_ls, %s, %s, %s);' % (f, loc(o[1]), loc(at), v))
            else:
                out.append('    SPU_R_WR(%s, %s);' % (loc(o[1]), vec(o[2])))
        elif k == 'Q':
            out.append('    ' + loc(o[1]))
        elif k == 'X':
            pc = 'ctx->pc = 0x%Xu; ' % F[n][0]
            if o[4] == 'wr':
                out.append('    %s%s' % (pc, loc(o[1])))
            elif o[4] == 'rd':
                m = re.match(r'ctx->gpr\[(\d+)\] = (.*);$', o[1])
                out.append('    %sr%s = SPU_V(%s);' % (pc, m.group(1), m.group(2)))
            elif o[4] == 'dcall' and o[7] in rsym and not CHECK:
                y, e = rsym[o[7]]
                back = load(liveo[i] & de[i])
                out.append('    %s%sctx->gpr[%d] = spu_link(0x%Xu); { const int32_t _si = (int32_t)ctx->image_id; ctx->host_depth++; '
                           'if (__builtin_expect(!spu_region_ok(ctx, &%s_i), 0)) { %s__b(ctx); spu_drain_call(ctx, 0x%Xu); spu_img_restore(ctx, _si); } '
                           'else if (__builtin_expect(!%s(ctx, %d) || ((ctx->pc ^ 0x%Xu) & SPU_LS_MASK), 0)) { spu_drain_call(ctx, 0x%Xu); spu_img_restore(ctx, _si); } '
                           'ctx->host_depth--; } %s' % (save(d), pc, o[5], o[6], y, o[7], o[6], y, e, o[6], o[6], back))
            else:
                out.append('    %s%s%s %s' % (save(d), pc, out0(o[1]), load(liveo[i] & de[i])))
        elif k == 'E':
            m = re.match(r'^\{? ?SPU_RET(?:_REG)?\(ctx(?:, (\d+))?\);', o[1])
            if m:
                key = (d, m.group(1) or '0')
                out.append('    goto %s;' % rets.setdefault(key, 'RET_%d' % len(rets)))
            else:
                pc = '' if o[1] == 'return;' else 'ctx->pc = 0x%Xu; ' % F[n][0]
                b = BI.match(o[1])
                if b:
                    out.append('    %s%sctx->pc = SPU_L0(r%s); g_spu_trampoline_fn = spu_indirect_branch; return 0;' % (cases(b), save(d), b.group(1)))
                    continue
                out.append('    %s%s%s' % (save(d), pc, out0(o[1])))
        elif k == 'C':
            m = re.match(r'^SPU_RET(?:_REG)?\(ctx(?:, (\d+))?\);', o[2])
            if m:
                out.append('    if (%s) goto %s;' % (loc(o[1]), rets.setdefault((d, m.group(1) or '0'), 'RET_%d' % len(rets))))
                continue
            t = 'ctx->pc = 0x%Xu; %s' % (F[n][0], out0(o[2]))
            b = BI.match(o[2])
            if b:
                t = 'ctx->pc = SPU_L0(r%s); g_spu_trampoline_fn = spu_indirect_branch; return 0;' % b.group(1)
            out.append('    if (%s) { %s%s%s }' % (loc(o[1]), cases(b) if b else '', save(d), t))
        elif k == 'G':
            t = 'goto %s_%08X;' % (o[2], F[n][0])
            out.append('    if (%s) %s' % (loc(o[1]), t) if o[1] else '    ' + t)
        elif k == 'J':
            key = (d, o[2], o[3])
            if key not in outs:
                outs[key] = 'OUT_%d' % len(outs)
            away = 'goto %s;' % outs[key]
            if o[3] in rg.inside:
                t = 'goto B_%08X;' % F[o[3]][0]
                if F[o[3]][0] <= F[n][0]:
                    t = 'if (SPU_R_INT(ctx)) { %s } %s' % (away, t)
            else:
                t = away
            out.append('    if (%s) { %s }' % (loc(o[1]), t) if o[1] else '    { %s }' % t)
    h = ['static %sint %s(spu_context* ctx, unsigned entry)' % ('' if len(out) < 70 and len(entries) == 1 else '__attribute__((noinline)) ', sym), '{',
         '    uint8_t* const _ls = ctx->ls;']
    rs = ['r%d' % b for b in bits(used)]
    for a in range(0, len(rs), 12):
        h.append('    spu_v %s;' % ', '.join(rs[a:a + 12]))
    if len(entries) == 1:
        h.append('    (void)entry;')
        e = start[entries[0]]
        h.append('    %sgoto B_%08X;' % (load(livei[e]), F[entries[0]][0]))
    else:
        h.append('    switch (entry) {')
        for j, en in enumerate(entries):
            h.append('    %s: %sgoto B_%08X;' % ('case %d' % j if j else 'default', load(livei[start[en]]), F[en][0]))
        h.append('    }')
    for (d, reg), l in rets.items():
        out.append('%s: ; %sSPU_R_RET(ctx, %s);' % (l, save(d), reg))
    for (d, pc, t), l in outs.items():
        out.append('%s: __attribute__((cold)); %sctx->pc = 0x%Xu; g_spu_trampoline_fn = %s; return 0;' % (l, save(d), pc, t))
    return '\n'.join(h + out + ['}']) + '\n', sorted(targets)


def image(text, tag):
    F = {}
    raw = {}
    for m in FN.finditer(text):
        F[m.group(1)] = (int(m.group(3), 16), parse(m.group(1), m.group(4)))
        raw[m.group(1)] = m.group(4)
    if not F:
        return text, None
    called = set()
    heads = set()
    for m in CALLF.finditer(text):
        called.add(m.group(1))
    for m in FN.finditer(text):         # where a block written by hand goes on
        if F[m.group(1)][1] is None:
            called.update(re.findall(r'SPU_DIRECT\(ctx, 0x[0-9A-Fa-f]+, (\w+)\)', m.group(4)))
    for n, (pc, ops) in F.items():
        for o in ops or ():
            if o[0] == 'J' and o[3] in F and F[o[3]][0] <= pc:
                heads.add(o[3])
    jumped = set(o[3] for _, ops in F.values() for o in ops or () if o[0] == 'J')
    ok = lambda n: n in F and F[n][1]                                   # noqa: E731
    first = sorted((n for n in F if ok(n) and (n in called or n not in jumped)), key=lambda n: F[n][0])
    owner = {}
    regions = []
    after = set(t for n in F if F[n][1] is None for t in re.findall(r'SPU_DIRECT\(ctx, 0x[0-9A-Fa-f]+, (\w+)\)', raw[n]))
    covered = set()
    entry0 = min(F, key=lambda n: F[n][0])
    im = Image(F, called, set(first), raw, tag, text)
    cases = [n for n in first if n not in called and n != entry0 and n not in im.junk]
    # functions first: the blocks of their switches then need no regions of their own
    for n in [f for f in first if f in called] + [f for f in first if f not in called] + sorted((h for h in heads if ok(h)), key=lambda h: F[h][0]):
        if n in owner or n in im.junk or n in covered and n not in called and n not in cases:
            continue
        rg = Region(F, n, cases, im.body)
        if n not in called and not (rg.inside & heads) and rg.size < 24:
            continue
        ents = [n]
        owner[n] = None
        covered |= rg.inside
        for h in rg.names:
            if (h in after or h in rg.cases) and h not in owner and h not in called:
                ents.append(h)
                owner[h] = None
        regions.append((rg, ents))
    body = [PRE]
    lines = 0
    rsym = {}
    for rg, ents in regions:
        for j, e in enumerate(ents):
            if e in called:
                rsym[e] = ('spu_r_%s_%08X' % (tag, F[ents[0]][0]), j)
    for rg, ents in regions:
        sym = 'spu_r_%s_%08X' % (tag, F[ents[0]][0])
        body.append('static int %s(spu_context* ctx, unsigned entry);\nstatic spu_region_info %s_i;\n' % (sym, sym))
    for k, (rg, ents) in enumerate(regions):
        sym = 'spu_r_%s_%08X' % (tag, F[ents[0]][0])
        c, pcs = emit(F, rg, ents, sym, im, rsym)
        lines += c.count('\n')
        body.append('static const uint32_t %s_pcs[] = { %s };\nstatic spu_region_info %s_i = { %s_pcs, %d, 0, 0 };\n'
                    % (sym, ', '.join('0x%X' % p for p in pcs), sym, sym, len(pcs)))
        body.append(c)
        for j, e in enumerate(ents):
            chk = ''
            if e in called:
                if CHECK:
                    body.append('SPU_REGION_STATE(%s, 0x%Xull, 0x%Xull)\n' % (e, im.ret[e] & (1 << 64) - 1, im.ret[e] >> 64))
                body.append('SPU_REGION_CHECK(ctx, %s, %s, %d, 1)\n' % (e, sym, j))
                chk = ('        static unsigned n, c;\n        if (__builtin_expect(ps3_fncheck_want(&n, &c), 0))\n'
                       '            ps3_fncheck("%s", %s_co, %s_cn, ctx, %s_st, ctx->ls, SPU_LS_SIZE, 0, 0);\n' % (e, e, e, e))
            body.append('void %s(spu_context* ctx)\n{\n    if (spu_region_ok(ctx, &%s_i)) {\n%s        (void)%s(ctx, %d); return;\n    }\n'
                        '    __attribute__((musttail)) return %s__b(ctx);\n}\n' % (e, sym, chk if CHECK else '', sym, j, e))
    names = [e for _, ents in regions for e in ents]
    for e in names:
        text = re.sub(r'^void %s\(spu_context\* ctx\) \{' % e, 'void %s__b(spu_context* ctx) {' % e, text, count=1, flags=re.M)
    decl = ''.join('void %s(spu_context* ctx);\nvoid %s__b(spu_context* ctx);\n' % (e, e) for e in names)
    at = FN.search(text)
    at = text.index('\nvoid ', 0) + 1 if at is None else at.start()
    # declarations go before the first block function
    i = min(at, text.find('\nvoid ') + 1)
    text = text[:i] + decl + text[i:] + '\n'.join(body)
    left = sum(1 for _, ops in F.values() if ops is None)
    k = [len(list(bits(im.ret[f]))) for f in im.ret]
    print('spu_regs: image %s: %d of %d functions known; read after a return on average %.0f registers, passed %.0f, written %.0f' % (
        tag, len(im.known), len(im.ret), sum(k) / max(1, len(k)),
        sum(len(list(bits(im.inn[f]))) for f in im.known) / max(1, len(im.known)), sum(len(list(bits(im.out[f]))) for f in im.known) / max(1, len(im.known))))
    return text, (len(F), left, len(regions), len(names), lines)


def write(p, data):
    if os.path.exists(p):
        with open(p, 'rb') as f:
            if f.read() == data:
                return 0
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(data)
    return 1


def one(a):
    p, rel, dst, only = a
    with open(p, 'rb') as f:
        data = f.read()
    m = re.match(r'spu_(\d{4})_at_\w+/spu_recomp\.c$', rel)
    if m and (only is None or m.group(1) in only):
        t, st = image(data.decode('utf-8', 'surrogateescape').replace('\r\n', '\n'), m.group(1))
        if st:
            print('spu_regs: image %s: %d blocks (%d not understood), %d regions, %d entries, %d lines' % ((m.group(1),) + st), flush=True)
            data = t.encode('utf-8', 'surrogateescape')
    return write(os.path.join(dst, rel), data)


def main():
    src, dst = sys.argv[1:3]
    only = sys.argv[3].split(',') if len(sys.argv) > 3 and sys.argv[3] else None
    todo = []
    for p in sorted(glob.glob(os.path.join(src, '**', '*'), recursive=True)):
        if os.path.isfile(p):
            todo.append((p, os.path.relpath(p, src).replace('\\', '/'), dst, only))
    todo.sort(key=lambda a: -os.path.getsize(a[0]))
    with multiprocessing.Pool(min(8, os.cpu_count() or 1)) as pool:
        w = sum(pool.imap_unordered(one, todo))
    print('spu_regs: %d files, %d written' % (len(todo), w))


if __name__ == '__main__':
    main()
