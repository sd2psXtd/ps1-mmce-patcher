"""Game compatibility notes shared with the desktop companion."""
import json

from . import resource

_data = json.loads(resource('compatibility.json'))
BPE_DISCS = ' '.join(_data['bpe'])
EXEC_DISCS = ' '.join(_data['exec'])
KNOWN = tuple((text, runs, ' '.join(ids)) for text, runs, ids in _data['notes'])
GAMES = {serial: (text, runs) for text, runs, serials in KNOWN for serial in serials.split()}


def about(game_id):
    """dict(known: what there is to know or '', runs: does it) for the ID of a disc, SLUS_005.94."""
    text, runs = GAMES.get(game_id.replace('_', '').replace('.', ''), ('', True))
    return dict(known=text, runs=runs)
