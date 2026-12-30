"""Games that are known not to work, or not fully, with this version (docs/COMPATIBILITY.md), by their
serial numbers."""

# These images need the unpacked program even when an older tool already wrote PEXE.
BPE_DISCS = ('SCES03045 SCES13045 SCES23045 SCES33045 SCPS10119 SCPS10120 SCPS10121 SCPS10122 '
             'SCUS94491 SCUS94584 SCUS94585 SCUS94586')

# Their programs start others that they unpack themselves (BIOS call Exec): the image needs a list of these
# (EEXE, UEXE or REXE), older tools did not make it.
EXEC_DISCS = '''
    SCES00409 SCES02060 SCES02066 SLES00224 SLES00256 SLES00377 SLES00488 SLES00682 SLES02475 SLES02619
    SLES02806 SLES03095 SLES03097 SLES03234 SLES03251 SLES03681 SLES03812 SLPM88502 SLPM88503 SLUS00230
    SLUS00342 SLUS00912 SLUS00927 SLUS00972 SLUS01228 SLUS01234 SLUS01242 SLUS01458'''

# what, does it run, serial numbers
KNOWN = (
    ('Does not start: the patcher refuses this game', False, '''
        SCES00245 SCES00982 SCPS10083 SCUS94355 SCUS94602 SCUS94702 SLES00218 SLUS01445'''),
    ('Packed boot program supported; only disc 1 (USA) was tried on a console', True, BPE_DISCS),
    ('Drive check patched; only the American version was tried on a console', True,
     'SLES02305 SLES02600 SLES02602 SLES02795'),
    ('The second pressing (Rev 1, Greatest Hits) stops before its title'
     ' on American and Japanese consoles', True, 'SCUS94467'),
    ('Stops after its first screens', False, '''
        SCES01922 SCES03037 SLED01896 SLES01003 SLES01241 SLUS00492 SLUS00867 SLUS01321 SLUS90052'''),
    ('Could not be judged yet: it does not get far in an emulator,'
     ' with or without the patcher', True, '''
        SCES03020 SCES03025 SLES02859 SLES02862 SLES02906 SLUS01177 SLUS01278 SLUS90079 SLUS90095'''),
    ('Known to stop during the game', False, '''
        SCES01659 SLES00051 SLUS00801'''),
    ('Runs without the sound of its films and the music from the disc', True, '''
        SCES00242 SCES01259 SCES02872 SCUS94300 SCUS94952 SLES00056 SLES00471 SLES01718 SLES01967 SLES02018
        SLES02096 SLES02140 SLES02864 SLES02892 SLES03841 SLES03891 SLPM86249 SLPS01279 SLPS01289 SLPS02349
        SLUS00113 SLUS00282 SLUS00606 SLUS00677 SLUS00917 SLUS00954 SLUS00957 SLUS00969 SLUS01067 SLUS01167
        SLUS01178 SLUS01401 SLUS01404 SLUS01447 SLUS80606 SLUS90041 SLUS90062 SLUS90071'''),
)
GAMES = {serial: (text, runs) for text, runs, serials in KNOWN for serial in serials.split()}


def about(game_id):
    """dict(known: what there is to know or '', runs: does it) for the ID of a disc, SLUS_005.94."""
    text, runs = GAMES.get(game_id.replace('_', '').replace('.', ''), ('', True))
    return dict(known=text, runs=runs)
