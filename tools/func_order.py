"""func_order.py <llvm-profdata> <profile.profdata> <out.txt>: the order the linker puts functions in.

The functions a session runs lie all over 44 MB of code, a few on each 4 KB page; a Cortex-A73 keeps 48 pages at hand. In
this order the ones that run often are next to each other. For -Wl,--symbol-ordering-file (project/CMakeLists.txt)."""
import re
import subprocess
import sys

text = subprocess.run([sys.argv[1], 'show', '--all-functions', '--counts', sys.argv[2]], capture_output=True, text=True, errors='replace').stdout
name, heat = None, {}
for line in text.splitlines():
    if m := re.match(r'  (\S.*):$', line):
        name = m[1].split(':')[-1]              # a static function is "file.c:name"
    elif m := re.match(r'\s+Function count: (\d+)', line):
        heat[name] = max(heat.get(name, 0), int(m[1]))
    elif m := re.match(r'\s+Block counts: \[(.+)\]', line):
        heat[name] = max(heat.get(name, 0), *(int(x) for x in m[1].split(',')))
order = sorted((n for n, c in heat.items() if c >= 1000 and re.fullmatch(r'[\w.$]+', n)), key=lambda n: -heat[n])
with open(sys.argv[3], 'w', newline='\n') as f:
    f.write('\n'.join(order) + '\n')
print(len(order), 'functions')
