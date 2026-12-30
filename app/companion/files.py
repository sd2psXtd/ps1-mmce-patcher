"""Files on the card: written whole or not at all, and the room there is."""
import os
import shutil
import sys
import time


def replace(path, data):
    """A file that is there whole or not at all."""
    part = path.with_name(path.name + '.part')
    with open(part, 'wb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    put_in_place(part, path)


def put_in_place(part, path, patience=5):
    """os.replace, waiting up to `patience` seconds on Windows.

    Windows refuses while somebody has one of the files open: a virus scanner a new file, our own page a
    cover.
    """
    end = time.monotonic() + patience
    while True:
        try:
            return os.replace(part, path)
        except PermissionError:
            if sys.platform != 'win32' or time.monotonic() > end:
                raise
            time.sleep(0.1)


def space(root):
    """dict(free, total) in bytes, of the file system of root."""
    usage = shutil.disk_usage(root)
    return dict(free=usage.free, total=usage.total)
