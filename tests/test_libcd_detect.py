"""The guest libcd detector (C) must agree exactly with tools/libcd_scan.py.

Checks the hand-verified tests/profiles whose EXE is available (PV2_TEST_EXE). Set PV2_CORPUS to a
directory produced by tools/boot_exe.py to compare the whole corpus."""
import ctypes, json, os, pathlib, subprocess, sys, tempfile, unittest
PV2 = pathlib.Path(__file__).resolve().parents[1]
ROOT = PV2.parent
sys.path.insert(0, str(PV2 / 'tools'))
from boot_exe import exe_text
from libcd_scan import DEFAULT_SIGS, function_signatures, scan_functions
import check_profiles

NAMES = [l.split('"')[1] for l in (PV2 / 'families/libcd_names.inc').read_text().splitlines() if '"' in l]

class Image(ctypes.Structure):
    _fields_ = [('bytes', ctypes.c_void_p), ('size', ctypes.c_size_t), ('base', ctypes.c_uint32),
                ('hole_at', ctypes.c_uint32), ('hole', ctypes.c_uint32)]   # image.h
class Result(ctypes.Structure):
    _fields_ = [('status', ctypes.c_int), ('hit_count', ctypes.c_uint32), ('accepted_count', ctypes.c_uint32),
                ('count', ctypes.c_uint32 * len(NAMES)), ('address', ctypes.c_uint32 * len(NAMES))]

def build(tmp):
    lib = pathlib.Path(tmp) / 'libcd.so'
    subprocess.run(['cc', '-std=c99', '-O2', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                    str(PV2 / 'libcd_detect.c'), '-o', str(lib)], check=True)
    return ctypes.CDLL(str(lib))

class LibcdDetectTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not DEFAULT_SIGS.is_dir():
            raise unittest.SkipTest('no psx_psyq_signatures set (PSYQ_SIGNATURES)')
        cls.tmp = tempfile.TemporaryDirectory()
        cls.lib = build(cls.tmp.name)
        cls.ws = ctypes.create_string_buffer(1 << 16)        # struct pv2_libcd_workspace, and some
        cls.fs = function_signatures(DEFAULT_SIGS, {'LIBCD.LIB'})
        raw = json.loads((PV2 / 'families/libcd_call_rules.json').read_text())
        cls.rules = {tuple(k.split('|')): [tuple(x) for x in v] for k, v in raw.items()}

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def guest(self, base, text):
        buf = ctypes.create_string_buffer(bytes(text), len(text))
        res = Result()
        self.lib.pv2_libcd_detect(ctypes.byref(Image(ctypes.addressof(buf), len(text) & ~3, base)),
                                  self.ws, ctypes.byref(res))
        self.assertEqual(res.status, 0)
        out = {}
        for i in range(len(NAMES)):
            if res.count[i] == 0xffffffff:
                out['!' + NAMES[i]] = (1, 0)
            elif res.count[i]:
                out[NAMES[i]] = (res.count[i], res.address[i])
        return out

    def host(self, base, text):
        acc, _, _ = scan_functions(text, base, self.fs, self.rules)
        return {n: (len(a), a[0] if len(a) == 1 else 0) for n, a in acc.items()}

    def compare(self, path):
        base, text = exe_text(pathlib.Path(path).read_bytes())
        text = text[:len(text) & ~3]
        self.assertEqual(self.guest(base, text), self.host(base, text), str(path))
        return self.guest(base, text)

    def test_profiles_agree(self):
        for prof in sorted((check_profiles.PROFILES).glob('*.json')):
            p = json.loads(prof.read_text())
            exe = check_profiles.find_exe(p['executable_sha256'])
            if not exe:
                continue
            got = self.compare(exe)
            for addr, f in p['functions'].items():
                name = check_profiles.API[f]
                if name in got and got[name][0] == 1:
                    self.assertEqual(got[name][1], int(addr, 16), (p['id'], f))

    def test_mutated_body_is_rejected(self):
        profile = check_profiles.PROFILES / 'SCES_009.67.json'
        exe = check_profiles.find_exe(json.loads(profile.read_text())['executable_sha256']) if profile.exists() else None
        if not exe:
            self.skipTest('Crash Bandicoot 2 boot EXE not available')
        base, text = exe_text(exe.read_bytes())
        text = bytearray(text[:len(text) & ~3])
        addr = self.guest(base, text)['CdRead'][1]
        off = addr - base + 0x40
        text[off + 3] ^= 0x01  # bit 24: compared under every mask class
        got = self.guest(base, text)
        self.assertNotEqual(got.get('CdRead'), (1, addr))
        self.assertEqual(got, self.host(base, text))

    @unittest.skipUnless(os.environ.get('PV2_CORPUS'), 'set PV2_CORPUS for a corpus comparison')
    def test_corpus_agrees(self):
        corpus = pathlib.Path(os.environ['PV2_CORPUS'])
        for exe in sorted(corpus.glob('*.exe')):
            with self.subTest(exe=exe.name):
                self.compare(exe)

if __name__ == '__main__':
    unittest.main()
