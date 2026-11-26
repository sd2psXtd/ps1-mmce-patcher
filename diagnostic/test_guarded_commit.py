#!/usr/bin/env python3
"""Compile and run the detector-independent guarded commit host checks."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
DIAG = ROOT / 'patcher_v2' / 'diagnostic'

with tempfile.TemporaryDirectory(prefix='p2-commit-test-') as temp:
    binary = Path(temp) / 'test-guarded-commit'
    subprocess.run([
        'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
        str(DIAG / 'test_guarded_commit.c'),
        str(DIAG / 'guarded_commit.c'), str(ROOT / 'patcher_v2' / 'plan.c'),
        '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)
print('guarded commit checks passed')
