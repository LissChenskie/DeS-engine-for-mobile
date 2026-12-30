#!/usr/bin/env python3
"""spu_add_entries.py <SPU_DIR> <spu_lifter.py> <work dir>: lift the SPU functions that only a pointer leads to.

The lifter finds functions by the calls to them. Constructors, destructors and a few callbacks are called through a pointer in the
program's data, and were run by an interpreter at start-up. There is none any more. This looks for words in an image's data, and
for tables in its code, that are addresses of code no lifted function starts at, lifts the image again with those as entries and
adds the functions that are new to spu_recomp.c / .h and to the table of the image. A second run changes nothing."""
import glob
import os
import re
import struct
import subprocess
import sys

FN = re.compile(r'^void (\w+_func_([0-9A-F]{8}))\(spu_context\* ctx\) \{\n.*?^\}\n', re.S | re.M)


def segments(b):
    phoff, = struct.unpack('>I', b[0x1c:0x20])
    n, = struct.unpack('>H', b[0x2c:0x2e])
    r = []
    for i in range(n):
        t, off, va, _, fs, _, fl, _ = struct.unpack('>8I', b[phoff + 32 * i:phoff + 32 * i + 32])
        if t == 1:
            r.append((va, b[off:off + fs], fl & 1))
    return r


def pointers(b):
    seg = segments(b)
    text = [(v, len(d)) for v, d, x in seg if x]
    lo = min(v for v, _ in text)
    code = lambda a: a % 4 == 0 and any(v <= a < v + n for v, n in text)      # noqa: E731
    r = set()
    for v, d, x in seg:
        w = struct.unpack('>%dI' % (len(d) // 4), d[:len(d) // 4 * 4])
        for k, a in enumerate(w):
            if x and (a >> 25) == 0x21 and code((a >> 7) & 0x3FFFF):         # ila
                r.add((a >> 7) & 0x3FFFF)
            if not code(a) or a < lo:
                continue
            side = [w[j] for j in (k - 1, k + 1) if 0 <= j < len(w)]
            if not x or lo >= 0x3000 and any(code(s) and s >= lo for s in side):
                r.add(a)
    return r


def main():
    spu, lifter, work = sys.argv[1:4]
    for elf in sorted(glob.glob(os.path.join(spu, 'images', 'spu_*.elf'))):
        name = os.path.basename(elf)[:-4]
        src = os.path.join(spu, name, 'spu_recomp.c')
        with open(src, encoding='utf-8', errors='surrogateescape', newline='') as f:
            text = f.read()
        nl = '\r\n' if '\r\n' in text else '\n'
        text = text.replace('\r\n', '\n')
        have = set(re.findall(r'^void (\w+_func_[0-9A-F]{8})\(spu_context\* ctx\) \{', text, re.M))
        with open(elf, 'rb') as f:
            want = sorted(a for a in pointers(f.read()) if '%s_spu_func_%08X' % (name, a) not in have)
        if not want:
            continue
        out = os.path.abspath(os.path.join(work, name))
        os.makedirs(out, exist_ok=True)
        subprocess.run([sys.executable, os.path.abspath(lifter), '--auto-functions', os.path.abspath(elf), '--symbol-prefix', name + '_',
                        '--extra-funcs', ','.join(hex(a) for a in want), '-o', out], check=True, stdout=subprocess.DEVNULL,
                       cwd=os.path.dirname(os.path.abspath(lifter)))
        with open(os.path.join(out, 'spu_recomp.c'), encoding='utf-8') as f:
            new = {m.group(1): m.group(0) for m in FN.finditer(f.read())}
        todo = ['%s_spu_func_%08X' % (name, a) for a in want]
        add = []
        while todo:
            f = todo.pop()
            if f in have or f in add:
                continue
            if f not in new:
                print('%s: %s was not lifted' % (name, f))
                continue
            add.append(f)
            todo += re.findall(r'\b(%s_spu_func_[0-9A-F]{8})\b' % name, new[f])
        add.sort()
        at = text.rindex('\nstatic const spu_func_entry') + 1 if '\nstatic const spu_func_entry' in text else re.search(r'^.*spu_func_entry spu_function_table', text, re.M).start()
        text = text[:at] + '/* only a pointer leads here (tools/spu_add_entries.py) */\n' + '\n'.join(new[f] for f in add) + '\n' + text[at:]
        end = text.rindex('    { 0, NULL, NULL }')
        text = text[:end] + ''.join('    { 0x%su, %s, "%s" },\n' % (f[-8:], f, f) for f in add) + text[end:]
        with open(src, 'w', encoding='utf-8', errors='surrogateescape', newline='') as f:
            f.write(text.replace('\n', nl))
        h = src[:-1] + 'h'
        with open(h, encoding='utf-8', newline='') as f:
            t = f.read()
        k = re.search(r'^void \w+_func_[0-9A-F]{8}\(spu_context\* ctx\);', t, re.M).start()
        with open(h, 'w', encoding='utf-8', newline='') as f:
            f.write(t[:k] + ''.join('void %s(spu_context* ctx);%s' % (x, '\r\n' if '\r\n' in t else '\n') for x in add) + t[k:])
        print('%s: %d entries, %d functions added: %s' % (name, len(want), len(add), ' '.join(f[-5:] for f in add)))


if __name__ == '__main__':
    main()
