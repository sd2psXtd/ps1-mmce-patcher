"""Python mirror of payload_reloc.c needed-set and placement (for test
monitors only; the PS1 computes its own placement)."""

CONFIG = ('mmce_config', 'pv2_session', 'mmce_read_impl', 'pv2_reset_callback', 'cd_disc_config')


def needed(meta, names, disc_mode=False, redirect=False, load_exec=False, idle=False, stream=False, burst=False, load=False, change=False):
    hooks = meta['hooks']
    refs = meta['refs']
    need = set()
    for n in names:
        if n not in hooks:
            return None
        need.add(refs[hooks[n]][0])
    roots = CONFIG + ('pv2_sector_step' if disc_mode else 'pv2_file_step',)
    if redirect:
        roots += ('pv2_base_impl', 'pv2_redirect_step', 'pv2_redirect', 'pv2_file_step')
    if load_exec:
        roots += ('pv2_load_exec',)
    if load:
        roots += ('pv2_load',)
    if idle:
        roots += ('cd_idle_poll_thunk',)
    if burst:
        roots += ('pv2_burst_base', 'pv2_burst_step')
    if change:
        roots += ('pv2_change_tick',)
    if stream:
        roots += ('cd_stream_config', 'cd_overlay_check', 'cd_stream_audio', 'cd_stream_mdec', 'cd_stream_sound', 'cd_stream_music', 'cd_stream_skip')
    for c in roots:
        if c in refs:
            need.add(refs[c][0])
    changed = True
    while changed:
        changed = False
        for a, b in meta['edges']:
            if a in need and b not in need:
                need.add(b)
                changed = True
    return need


def place(meta, need, ranges, extra_size):
    chunks = meta['chunks']
    n = len(chunks)
    ranges = [list(r) for r in ranges]
    todo = sorted(need) + ([n] if extra_size else [])
    addr, extra = {}, 0
    while todo:
        best, best_size = None, -1
        for i in range(n + 1):
            if i not in todo:
                continue
            size = chunks[i]['size'] if i < n else extra_size
            if best is None or size > best_size:
                best, best_size = i, size
        align = chunks[best]['align'] if best < n else 4
        for r in ranges:
            a = (r[0] + align - 1) & ~(align - 1)
            if a <= r[1] and r[1] - a >= best_size:
                if best < n:
                    addr[best] = a
                else:
                    extra = a
                r[0] = a + best_size
                break
        else:
            return None, None
        todo.remove(best)
    return addr, extra


def address(meta, addr, name):
    c, off = (meta['refs'].get(name) or meta['debug'].get(name) or (None, None))
    return addr[c] + off if c in addr else 0
