"""The game files a phone needs, as game_android/ beside game/ (hard links: no extra space on the PC).

Left out:
  - an unpacked file whose packed twin is there (x.tpf beside x.tpf.dcx): the game opens the .dcx;
  - the films (movie/*.pam): the Android build has no film decoder and never opens them (PS3_NO_SAIL=1);
  - the disc's own HDD cache image and a translation's backup.

  python tools/make_android_data.py [--game DIR] [--out DIR] [--with-movies] [--dry-run]
"""
import argparse, os, shutil, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
USR = 'PS3_GAME/USRDIR/'


def wanted(files, movies=False):
    """{relative path: size} -> the paths to keep. Paths use '/'; the disc's names differ in case between dumps."""
    have = {f.lower() for f in files}
    out = []
    for f in files:
        low = f.lower()
        top = low.split('/', 1)[0]
        if top in ('cache', '.disc_files') or top.endswith('_backup'):
            continue
        if low.startswith(USR.lower()):
            if low + '.dcx' in have:
                continue
            if not movies and low.startswith(USR.lower() + 'movie/'):
                continue
        out.append(f)
    return out


def scan(game):
    files = {}
    for d, _, fs in os.walk(game):
        for f in fs:
            p = os.path.join(d, f)
            files[os.path.relpath(p, game).replace(os.sep, '/')] = os.path.getsize(p)
    return files


def build(game, out, keep):
    """Make out hold exactly `keep` of game."""
    want = set(keep)
    for d, ds, fs in os.walk(out, topdown=False):
        for f in fs:
            p = os.path.join(d, f)
            if os.path.relpath(p, out).replace(os.sep, '/') not in want:
                os.remove(p)
        if d != out and not os.listdir(d):
            os.rmdir(d)
    for f in keep:
        a, b = os.path.join(game, *f.split('/')), os.path.join(out, *f.split('/'))
        if os.path.exists(b):
            if os.path.samefile(a, b):
                continue
            os.remove(b)
        os.makedirs(os.path.dirname(b), exist_ok=True)
        try:
            os.link(a, b)
        except OSError:
            shutil.copy2(a, b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--game', default=os.path.join(ROOT, 'game'))
    ap.add_argument('--out', default=os.path.join(ROOT, 'game_android'))
    ap.add_argument('--with-movies', action='store_true')
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args()
    if not os.path.isfile(os.path.join(a.game, *USR.split('/')[:-1], 'EBOOT.elf')):
        sys.exit(f'no EBOOT.elf in {a.game}: run the normal setup first')
    files = scan(a.game)
    keep = wanted(files, a.with_movies)
    total, size = sum(files.values()), sum(files[f] for f in keep)
    print(f'phone data: {len(keep)} of {len(files)} files, {size / 1e9:.2f} of {total / 1e9:.2f} GB')
    if not a.dry_run:
        build(a.game, a.out, keep)


if __name__ == '__main__':
    main()
