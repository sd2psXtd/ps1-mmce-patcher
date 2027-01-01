"""sd2psXtd Companion: prepares an SD card for the MMCE Launcher."""
import importlib.resources
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent

# mmce_disc, the image tool of the SDK: packed together with this program (make app), or in the SDK's
# checkout beside this repository.
try:
    import mmce_disc
except ImportError:
    sys.path.append(str(HERE.parents[2] / 'ps1-mmce/tools'))
    import mmce_disc


def resource(name, *folders):
    """Bytes of a file packed beside these modules (make app), or in one of these folders of the project;
    None without it."""
    packed = importlib.resources.files(__name__) / name
    for p in (packed, *(HERE.parents[1] / f / name for f in folders)):
        if p.is_file():
            return p.read_bytes()
    return None


VERSION = (resource('VERSION', '.') or b'?').decode().strip()
