"""What a file name tells, by the same rules as the launcher (src/library.c)."""
import re

DISC = re.compile(r' ?\((?:disc|disk|cd) (\d+)[^)]*\)', re.I)
REGIONS = (('usa', 'USA'), ('europe', 'Europe'), ('japan', 'Japan'), ('france', 'Europe'),
           ('germany', 'Europe'), ('spain', 'Europe'), ('italy', 'Europe'), ('austral', 'Europe'),
           ('uk', 'Europe'))
BAD = re.compile(r'[\\/:*?"<>|\x00-\x1f]')


def disc_number(stem):
    """1 to 16 from "(Disc 2)", "(CD 2)" ..., else 0."""
    m = DISC.search(stem)
    return int(m[1]) if m and 1 <= int(m[1]) <= 16 else 0


def game_name(stem):
    """The name without "(Disc 2)": of the folder and the playlist."""
    return DISC.sub('', stem, count=1).strip() if disc_number(stem) else stem


def title(stem):
    """The name without the remarks in brackets at its end."""
    m = re.search(r' [(\[]', stem)
    return stem[:m.start()] if m and m.start() else stem


def region(stem):
    """USA, Europe or Japan from a remark in brackets, else ''."""
    for remark in re.findall(r' [(\[]([^)\]]*)', stem):
        for start, name in REGIONS:
            if remark.lower().startswith(start):
                return name
    return ''


def clean(name):
    """A name every file system takes."""
    return BAD.sub('-', name).strip(' .') or 'Game'


def serial(game_id):
    """SLUS_005.94 -> SLUS-00594"""
    m = re.fullmatch(r'([A-Z]{4})[_-]?(\d{3})\.?(\d{2})', (game_id or '').upper())
    return '%s-%s%s' % m.groups() if m else ''
