"""Version numbers as in the file VERSION: 1.2.3, or 1.2.3-beta.4 before it is done (semver.org)."""
import re

FORM = re.compile(r'(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?$')


def key(text):
    """For comparing: 1.2.3-beta.4 < 1.2.3-beta.10 < 1.2.3 < 1.2.4. No version is less than any."""
    m = FORM.match(text or '')
    if not m:
        return ()
    numbers = tuple(int(n) for n in m.group(1, 2, 3))
    if not m.group(4):
        return numbers + (1, ())
    parts = tuple((0, int(p), '') if p.isdigit() else (1, 0, p) for p in m.group(4).split('.'))
    return numbers + (0, parts)
