"""Layout analysis (guest C) must reproduce the hand-reviewed crash2-mmce
profiles: identical call-site sets, and the resident range must lie inside the
profile's reviewed SDK window."""
import json, pathlib, subprocess, sys, tempfile, unittest
ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'patcher_v2/tools'))
import check_profiles

class LayoutProfileTests(unittest.TestCase):
    def test_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            tool = pathlib.Path(tmp) / 'layout'
            subprocess.run(['cc', '-std=c99', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined',
                            str(ROOT / 'patcher_v2/libcd_detect.c'), str(ROOT / 'patcher_v2/libcd_layout.c'),
                            str(ROOT / 'patcher_v2/tests/libcd_layout_tool.c'), '-o', str(tool)], check=True)
            checked = 0
            for path in sorted((ROOT / 'crash2-mmce/profiles').glob('*.json')):
                prof = json.loads(path.read_text())
                exe = check_profiles.find_exe(prof['executable_sha256'])
                if not exe:
                    continue
                got = json.loads(subprocess.run([str(tool), str(exe)], capture_output=True, text=True).stdout)
                if got['status'] != 0:
                    # Only an unresolved-variant refusal is acceptable (fail closed).
                    self.assertEqual(prof['id'], 'SCPS_100.31', got)
                    continue
                calls = {int(a, 16) for a, _ in got['calls']}
                self.assertEqual(calls, {int(a, 16) for a in prof['callsites']}, prof['id'])
                lo, hi = (int(prof['region'][k], 16) for k in ('start', 'end'))
                dlo, dhi = (int(x, 16) for x in got['dead'])
                self.assertTrue(lo <= dlo < dhi <= hi or (dlo, dhi) == (lo, hi), (prof['id'], got['dead']))
                checked += 1
            self.assertGreaterEqual(checked, 2)

if __name__ == '__main__':
    unittest.main()
