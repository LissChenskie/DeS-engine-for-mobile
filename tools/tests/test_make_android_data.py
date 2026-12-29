import os, sys, tempfile, unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import make_android_data as m

U = 'PS3_GAME/USRDIR/'


class Data(unittest.TestCase):
    def test_wanted(self):
        files = [U + 'map/a.tpf', U + 'MAP/A.TPF.DCX', U + 'map/only.msb', U + 'movie/x.pam', U + 'EBOOT.BIN',
                 U + 'EBOOT.elf', 'cache/00/1', 'arabic_backup/x', 'PS3_GAME/PARAM.SFO', '.extracted']
        self.assertEqual(m.wanted(files), [U + 'MAP/A.TPF.DCX', U + 'map/only.msb', U + 'EBOOT.BIN', U + 'EBOOT.elf',
                                           'PS3_GAME/PARAM.SFO', '.extracted'])
        self.assertIn(U + 'movie/x.pam', m.wanted(files, movies=True))

    def test_build_twice_and_source_untouched(self):
        with tempfile.TemporaryDirectory() as t:
            game, out = os.path.join(t, 'game'), os.path.join(t, 'out')
            for f in ('a/x', 'a/x.dcx', 'b'):
                p = os.path.join(game, *f.split('/'))
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, 'w') as h:
                    h.write(f)
            m.build(game, out, ['a/x', 'b'])
            m.build(game, out, ['a/x.dcx'])
            self.assertEqual(sorted(m.scan(out)), ['a/x.dcx'])
            self.assertEqual(sorted(m.scan(game)), ['a/x', 'a/x.dcx', 'b'])


if __name__ == '__main__':
    unittest.main()
