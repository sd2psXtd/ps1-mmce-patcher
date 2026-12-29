#!/usr/bin/env python3
"""Corpus database: every PS-X EXE of every disc, analysed with the launcher's own C.

The database and the EXE store hold game data: keep them OUTSIDE every
repository (default ~/tmp/snac/pv2-corpus). Only this tool is in the repo.

  corpus_db.py scan ROMDIR [--jobs N]     discs, SYSTEM.CNF, all files; EXEs stored once by SHA-256
  corpus_db.py analyze [--label L]        run the current analysis over every stored EXE (no ROM access)
  corpus_db.py report [--run ID]          group discs / EXEs by what the patcher would do
  corpus_db.py diff RUN_A RUN_B           EXEs whose analysis changed between two runs
  corpus_db.py runs                       list analysis runs
  corpus_db.py overlays DISC_ID TRACE --label LABEL  import executed raw overlay observations

Common option: --root DIR (database corpus.sqlite and store/ live there).

Analysis per EXE (same C sources as the guest, built on the host into ROOT/bin
from the current tree on every `analyze`):
  - libcd layout (tests/libcd_layout_tool.c): status, detail, call sites, dead libcd bytes;
  - VSync idle site (tests/test_idle_detect.c);
  - conditional boot placement (tests/placement_tool.c), assuming no modules or kernel ranges
    and a mounted disc with an accessible raw data-track file;
  - header facts: load/size/entry/stack, 8 MiB link (stack above 2 MiB).
Disc facts: boot path, SYSTEM.CNF TCB/EVENT/STACK, number of PS-X EXEs on the disc
(the module redirect table holds PV2_REDIRECTS = 16).
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import sqlite3
import struct
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
PV2 = HERE.parent
sys.path.insert(0, str(HERE))
import boot_exe  # noqa: E402
import disc_exes  # noqa: E402

DEFAULT_ROOT = pathlib.Path(os.environ.get('PV2_CORPUS_ROOT', pathlib.Path.home() / 'tmp/snac/pv2-corpus'))
STATUS = ['OK', 'BAD_ARGUMENT', 'DETECT_FAILED', 'OVERFLOW', 'OVERLAP', 'LIVE_UNSUPPORTED',
          'HOOKED_REFERENCE', 'AMBIGUOUS_HOOK', 'CUSTOM_CD']
SCHEMA = """
CREATE TABLE IF NOT EXISTS disc (id INTEGER PRIMARY KEY, archive TEXT UNIQUE, title TEXT, boot TEXT,
  cnf TEXT, tcb INTEGER, event INTEGER, stack INTEGER, files INTEGER, exes INTEGER, error TEXT);
CREATE TABLE IF NOT EXISTS file (disc INTEGER, path TEXT, lba INTEGER, size INTEGER, exe TEXT, boot INTEGER,
  PRIMARY KEY (disc, path));
CREATE TABLE IF NOT EXISTS overlay_observation (
  disc INTEGER NOT NULL, path TEXT NOT NULL, label TEXT NOT NULL,
  lba INTEGER NOT NULL, offset INTEGER NOT NULL, pc INTEGER NOT NULL,
  address INTEGER NOT NULL, source TEXT NOT NULL,
  PRIMARY KEY (disc, path, label, lba, offset, pc, address, source));
CREATE TABLE IF NOT EXISTS exe (sha TEXT PRIMARY KEY, load INTEGER, tsize INTEGER, pc INTEGER, sp INTEGER,
  bss INTEGER, bss_size INTEGER);
CREATE TABLE IF NOT EXISTS run (id INTEGER PRIMARY KEY, label TEXT, commit_id TEXT, dirty INTEGER, started TEXT);
CREATE TABLE IF NOT EXISTS analysis (run INTEGER, sha TEXT, status INTEGER, detail TEXT, detail_pc TEXT,
  funcs INTEGER, calls INTEGER, call_names TEXT, dead_total INTEGER, dead_ranges INTEGER,
  idle INTEGER, idle_hook TEXT, raw TEXT, PRIMARY KEY (run, sha));
"""


def db(root):
    root.mkdir(parents=True, exist_ok=True)
    con = sqlite3.connect(root / 'corpus.sqlite')
    con.executescript(SCHEMA)
    return con


def store_path(root, sha):
    return root / 'store' / sha[:2] / (sha + '.exe')


def cnf_values(text):
    out = {}
    for key in ('TCB', 'EVENT', 'STACK'):
        m = re.search(r'^\s*%s\s*=\s*([0-9A-Fa-fx]+)' % key, text, re.M | re.I)
        if m:
            try:
                out[key.lower()] = int(m[1], 16)
            except ValueError:
                pass
    return out


def scan_disc(args):
    """Worker: read one archive; returns a dict (EXE bytes included, stored by the parent)."""
    archive, = args
    try:
        z, track = boot_exe.open_track(archive)
        with z:
            files = []
            pvd = track.sector(16)
            root = pvd[156:]
            disc_exes.walk(track, int.from_bytes(root[2:6], 'little'), int.from_bytes(root[10:14], 'little'), '', files)
            cnf = ''
            try:
                lba, size = boot_exe.lookup(track, 'SYSTEM.CNF')
                cnf = track.extent(lba, min(size, 4096)).decode('ascii', 'replace')
            except Exception:  # noqa: BLE001 - discs without SYSTEM.CNF boot PSX.EXE
                pass
            m = re.search(r'^\s*BOOT\s*=\s*cdrom:?\\*([^\s;]+)', cnf, re.I | re.M)
            boot = (m[1] if m else 'PSX.EXE').replace('\\', '/').upper()
            rows = []
            for name, lba, size in files:
                exe = None
                if size >= 2048:
                    try:
                        head = track.sector(lba)
                    except ValueError:
                        head = b''
                    if head[:8] == b'PS-X EXE':
                        base, tsize = struct.unpack_from('<II', head, 0x18)
                        short = name.upper() == boot and tsize <= 0x200000   # the BIOS loads it by its header
                        if 0 < tsize <= 0x800000 and (short or tsize + 2048 <= size + 2047):
                            try:
                                exe = track.extent(lba, tsize + 2048 if short else min(size, tsize + 2048))
                            except ValueError:
                                exe = None
                rows.append(dict(path=name, lba=lba, size=size, data=exe, boot=name.upper() == boot))
        return dict(archive=archive, boot=boot, cnf=cnf, files=rows)
    except Exception as e:  # noqa: BLE001 - per-archive failure is data
        return dict(archive=archive, error='%s: %s' % (type(e).__name__, e))


def cmd_scan(a):
    con = db(a.root)
    done = {r[0] for r in con.execute('SELECT archive FROM disc')}
    zips = sorted(str(p) for p in pathlib.Path(a.romdir).glob('*.zip') if not p.name.startswith('._'))
    todo = [z for z in zips if z not in done]
    print('%d archives, %d already scanned, %d to scan' % (len(zips), len(done), len(todo)), flush=True)
    t0 = time.time()
    with concurrent.futures.ProcessPoolExecutor(a.jobs) as pool:
        for n, r in enumerate(pool.map(scan_disc, [(z,) for z in todo], chunksize=1), 1):
            title = pathlib.Path(r['archive']).stem
            if 'error' in r:
                con.execute('INSERT OR REPLACE INTO disc (archive, title, error) VALUES (?,?,?)',
                            (r['archive'], title, r['error']))
            else:
                c = cnf_values(r['cnf'])
                exes = 0
                cur = con.execute('INSERT OR REPLACE INTO disc (archive, title, boot, cnf, tcb, event, stack, files, exes) '
                                  'VALUES (?,?,?,?,?,?,?,?,0)', (r['archive'], title, r['boot'], r['cnf'][:1024],
                                  c.get('tcb'), c.get('event'), c.get('stack'), len(r['files'])))
                disc = cur.lastrowid
                for f in r['files']:
                    sha = None
                    if f['data']:
                        data = f['data']
                        sha = hashlib.sha256(data).hexdigest()
                        p = store_path(a.root, sha)
                        if not p.exists():
                            p.parent.mkdir(parents=True, exist_ok=True)
                            p.write_bytes(data)
                        pc, gp, load, tsize = struct.unpack_from('<IIII', data, 0x10)
                        bss, bss_size, sp, sp_size = struct.unpack_from('<IIII', data, 0x28)
                        con.execute('INSERT OR IGNORE INTO exe VALUES (?,?,?,?,?,?,?)',
                                    (sha, load, tsize, pc, (sp + sp_size) & 0xffffffff, bss, bss_size))
                        exes += 1
                    con.execute('INSERT OR REPLACE INTO file VALUES (?,?,?,?,?,?)',
                                (disc, f['path'], f['lba'], f['size'], sha, int(f['boot'])))
                con.execute('UPDATE disc SET exes=? WHERE id=?', (exes, disc))
            if n % 25 == 0 or n == len(todo):
                con.commit()
                print('%d/%d discs, %.0f s' % (n, len(todo), time.time() - t0), flush=True)
    con.commit()


def build_tools(root):
    """Host builds of the guest analysis C from the current tree (always rebuilt)."""
    b = root / 'bin'
    b.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get('CC', 'cc')
    subprocess.run([cc, '-O2', '-std=c99', '-DPV2_LAYOUT_HIGH_WINDOW', '-DPV2_LIBCD_BODY_KEYS', '-I' + str(PV2),
                    str(PV2 / 'libcd_detect.c'), str(PV2 / 'libcd_layout.c'), str(PV2 / 'crt0.c'),
                    str(PV2 / 'tests/libcd_layout_tool.c'), '-o', str(b / 'layout_tool')], check=True)
    subprocess.run([cc, '-O2', '-std=c99', '-I' + str(PV2), str(PV2 / 'idle_detect.c'),
                    str(PV2 / 'tests/test_idle_detect.c'), '-o', str(b / 'idle_tool')], check=True)
    payload = b / 'payload'
    subprocess.run([sys.executable, str(PV2 / 'payload/build.py'), '--out', str(payload)], check=True)
    subprocess.run([cc, '-O2', '-std=c99', '-I' + str(PV2), '-I' + str(payload),
                    str(PV2 / 'libcd_detect.c'), str(PV2 / 'libcd_layout.c'), str(PV2 / 'crt0.c'),
                    str(PV2 / 'idle_detect.c'), str(PV2 / 'payload_reloc.c'), str(PV2 / 'resident_place.c'),
                    str(PV2 / 'launcher/core.c'), str(PV2 / 'launcher/sha256.c'),
                    str(PV2 / 'tests/placement_tool.c'), '-o', str(b / 'placement_tool')], check=True)
    return b / 'layout_tool', b / 'idle_tool', b / 'placement_tool'


def analyze_one(args):
    layout_tool, idle_tool, placement_tool, path, sha = args
    out = dict(sha=sha)
    try:
        r = subprocess.run([str(layout_tool), str(path)], capture_output=True, text=True, timeout=120)
        out['layout'] = json.loads(r.stdout) if r.stdout.strip() else dict(status=-1, detail='tool rc %d' % r.returncode)
    except Exception as e:  # noqa: BLE001
        out['layout'] = dict(status=-1, detail='%s' % type(e).__name__)
    try:
        r = subprocess.run([str(idle_tool), str(path)], capture_output=True, text=True, timeout=60)
        out['idle'] = json.loads(r.stdout) if r.stdout.strip() else dict(result=-9)
    except Exception:  # noqa: BLE001
        out['idle'] = dict(result=-9)
    try:
        r = subprocess.run([str(placement_tool), str(path)], capture_output=True, text=True, timeout=120)
        out['placement'] = json.loads(r.stdout) if r.stdout.strip() else dict(mode=-1, conditional=True, error='tool rc %d' % r.returncode)
    except Exception as e:  # noqa: BLE001
        out['placement'] = dict(mode=-1, conditional=True, error=type(e).__name__)
    return out


def git_state():
    try:
        c = subprocess.run(['git', '-C', str(PV2), 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True).stdout.strip()
        d = subprocess.run(['git', '-C', str(PV2), 'status', '--porcelain', '--untracked-files=no'],
                           capture_output=True, text=True).stdout.strip()
        return c, int(bool(d))
    except Exception:  # noqa: BLE001
        return '?', 1


def cmd_analyze(a):
    con = db(a.root)
    layout_tool, idle_tool, placement_tool = build_tools(a.root)
    commit, dirty = git_state()
    cur = con.execute("INSERT INTO run (label, commit_id, dirty, started) VALUES (?,?,?,datetime('now'))",
                      (a.label, commit, dirty))
    run = cur.lastrowid
    shas = [r[0] for r in con.execute('SELECT sha FROM exe')]
    print('run %d (%s%s): %d EXEs' % (run, commit, '+dirty' if dirty else '', len(shas)), flush=True)
    t0 = time.time()
    jobs = [(layout_tool, idle_tool, placement_tool, store_path(a.root, s), s) for s in shas]
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        for n, r in enumerate(pool.map(analyze_one, jobs), 1):
            lay, idle = r['layout'], r['idle']
            calls = lay.get('calls', [])
            con.execute('INSERT OR REPLACE INTO analysis VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)',
                        (run, r['sha'], lay.get('status'), lay.get('detail'), lay.get('detail_pc'), lay.get('funcs'),
                         len(calls), ','.join(sorted({c[1] for c in calls})), lay.get('dead_total'),
                         lay.get('dead_ranges'), idle.get('result'), idle.get('hook'),
                         json.dumps(dict(layout={k: v for k, v in lay.items() if k != 'calls'}, idle=idle, placement=r['placement']))))
            if n % 500 == 0 or n == len(jobs):
                con.commit()
                print('%d/%d EXEs, %.0f s' % (n, len(jobs), time.time() - t0), flush=True)
    con.commit()
    print('run', run)


def last_run(con):
    r = con.execute('SELECT max(id) FROM run').fetchone()[0]
    if r is None:
        raise SystemExit('no analysis run yet: corpus_db.py analyze')
    return r


def status_name(s):
    return STATUS[s] if s is not None and 0 <= s < len(STATUS) else str(s)


def cmd_report(a):
    con = db(a.root)
    run = a.run or last_run(con)
    q = lambda sql, *p: con.execute(sql, p).fetchall()  # noqa: E731
    discs, errors = q('SELECT count(*), sum(error IS NOT NULL) FROM disc')[0]
    exes = q('SELECT count(*) FROM exe')[0][0]
    print('run %d %s | %d discs (%d unreadable), %d distinct EXEs' % (run, q('SELECT commit_id||CASE dirty WHEN 1 THEN "+dirty" ELSE "" END, label FROM run WHERE id=?', run)[0], discs, errors or 0, exes))
    print('\n# Boot EXEs by layout status (distinct EXEs; discs)')
    for s, n, d in q('SELECT a.status, count(DISTINCT a.sha), count(DISTINCT f.disc) FROM file f JOIN analysis a ON a.sha=f.exe '
                     'AND a.run=? WHERE f.boot=1 GROUP BY a.status ORDER BY 3 DESC', run):
        print('  %-18s %5d EXEs %5d discs' % (status_name(s), n, d))
    print('\n# Boot EXEs refused: top reasons (status / function)')
    for s, det, d in q('SELECT a.status, a.detail, count(DISTINCT f.disc) n FROM file f JOIN analysis a ON a.sha=f.exe AND a.run=? '
                       'WHERE f.boot=1 AND a.status NOT IN (0) GROUP BY a.status, a.detail ORDER BY n DESC LIMIT ?', run, a.top):
        print('  %5d discs  %-18s %s' % (d, status_name(s), det))
    placement = q('''WITH result AS (
        SELECT sha, json_extract(raw, '$.placement') AS p FROM analysis WHERE run=?
    ), verdict AS (
        SELECT sha, CASE
            WHEN json_extract(p, '$.error') IS NOT NULL THEN 'Tool error'
            WHEN json_extract(p, '$.reason') IS NOT NULL THEN json_extract(p, '$.reason')
            WHEN json_extract(p, '$.bss_conflict') THEN 'BSS reaches stack window'
            WHEN json_extract(p, '$.mode') = 1 THEN 'Fits in dead libcd'
            WHEN json_extract(p, '$.mode') = 2 THEN 'Fits with stack window'
            WHEN json_extract(p, '$.result') = -2 THEN 'No room'
            ELSE 'Other refusal'
        END AS outcome FROM result WHERE p IS NOT NULL
    )
    SELECT outcome, count(DISTINCT v.sha), count(DISTINCT f.disc) FROM verdict v
    JOIN file f ON f.exe=v.sha WHERE f.boot=1 GROUP BY outcome ORDER BY 3 DESC''', run)
    if placement:
        print('\n# Conditional boot placement (no modules or kernel ranges, raw data track available)')
        for outcome, n, d in placement:
            print('  %-30s %5d EXEs %5d discs' % (outcome, n, d))
    print('\n# Modules: discs with more PS-X EXEs than the redirect table (16)')
    for t, n in q('SELECT title, exes FROM disc WHERE exes > 16 ORDER BY exes DESC LIMIT ?', a.top):
        print('  %4d  %s' % (n, t))
    print('  (%d discs in total)' % q('SELECT count(*) FROM disc WHERE exes > 16')[0][0])
    print('\n# Non-boot EXEs (modules) by layout status')
    for s, n in q('SELECT a.status, count(DISTINCT a.sha) FROM file f JOIN analysis a ON a.sha=f.exe AND a.run=? '
                  'WHERE f.boot=0 GROUP BY a.status ORDER BY 2 DESC', run):
        print('  %-18s %5d EXEs' % (status_name(s), n))
    print('\n# Boot EXE facts')
    big = q('SELECT count(DISTINCT f.disc) FROM file f JOIN exe e ON e.sha=f.exe WHERE f.boot=1 AND e.sp > 0x80200000')[0][0]
    noidle = q('SELECT count(DISTINCT f.disc) FROM file f JOIN analysis a ON a.sha=f.exe AND a.run=? WHERE f.boot=1 AND a.status=0 '
               'AND (a.idle IS NULL OR a.idle <= 0)', run)[0][0]
    print('  8 MiB links (stack above 2 MiB): %d discs' % big)
    print('  layout OK but no VSync idle site: %d discs' % noidle)
    overlays = q('''SELECT d.title, o.path, count(*) FROM overlay_observation o JOIN disc d ON d.id=o.disc
        GROUP BY o.disc, o.path ORDER BY d.title, o.path LIMIT ?''', a.top)
    if overlays:
        print('\n# Raw files with observed execution')
        for title, path, proofs in overlays:
            print('  %5d observations  %s | %s' % (proofs, title, path))


def cmd_diff(a):
    con = db(a.root)
    if a.gate:
        if a.run_a == a.run_b:
            raise SystemExit('gate requires two distinct analysis runs')
        for run in (a.run_a, a.run_b):
            missing, errors = con.execute('''SELECT
                sum(a.sha IS NULL), sum(a.status IS NULL OR a.status < 0 OR a.idle IS NULL OR a.idle = -9
                    OR json_extract(a.raw, '$.placement.error') IS NOT NULL)
                FROM exe e LEFT JOIN analysis a ON e.sha=a.sha AND a.run=?''', (run,)).fetchone()
            if missing is None or missing or errors:
                raise SystemExit('gate: run %d is incomplete or failed (%s missing, %s invalid or missing)' %
                                 (run, missing, errors))
    rows = con.execute('SELECT x.sha, x.status, x.detail, y.status, y.detail FROM analysis x JOIN analysis y ON x.sha=y.sha '
                       'WHERE x.run=? AND y.run=? AND (x.status IS NOT y.status OR x.detail IS NOT y.detail OR x.calls IS NOT y.calls '
                       'OR x.idle IS NOT y.idle)', (a.run_a, a.run_b)).fetchall()
    better = sum(1 for r in rows if r[1] != 0 and r[3] == 0)
    worse = sum(1 for r in rows if r[1] == 0 and r[3] != 0)
    print('%d EXEs changed: %d newly OK, %d no longer OK' % (len(rows), better, worse))
    for sha, s1, d1, s2, d2 in rows[:a.top]:
        title = con.execute('SELECT d.title||" "||f.path FROM file f JOIN disc d ON d.id=f.disc WHERE f.exe=? LIMIT 1', (sha,)).fetchone()
        print('  %s  %s %s -> %s %s  %s' % (sha[:10], status_name(s1), d1, status_name(s2), d2, title[0] if title else ''))
    if a.gate:
        changed = con.execute('''SELECT x.sha FROM analysis x JOIN analysis y USING (sha)
            WHERE x.run=? AND y.run=? AND (
                x.call_names IS NOT y.call_names OR x.idle_hook IS NOT y.idle_hook
                OR json_extract(x.raw, '$.layout.ranges') IS NOT json_extract(y.raw, '$.layout.ranges')
                OR (json_type(x.raw, '$.placement') IS NOT NULL
                    AND json_type(y.raw, '$.placement') IS NOT NULL
                    AND json_extract(x.raw, '$.placement') IS NOT json_extract(y.raw, '$.placement'))
                OR (json_type(x.raw, '$.layout.body_keys') IS NOT NULL
                    AND json_type(y.raw, '$.layout.body_keys') IS NOT NULL
                    AND json_extract(x.raw, '$.layout.body_keys') IS NOT json_extract(y.raw, '$.layout.body_keys')))
            ORDER BY x.sha''', (a.run_a, a.run_b)).fetchall()
        print('%d EXEs changed call names, idle hook address, ranges, placement, or signature sets' % len(changed))
        for sha, in changed[:a.top]:
            print('  %s' % sha)
        if rows or changed:
            raise SystemExit(1)


def cmd_variants(a):
    con = db(a.root)
    run = a.run or last_run(con)
    rows = con.execute('''SELECT a.sha, a.status, f.disc, d.title, f.path,
        json_extract(a.raw, '$.layout.body_keys'), json_extract(a.raw, '$.placement.mode')
        FROM analysis a JOIN file f ON f.exe=a.sha JOIN disc d ON d.id=f.disc
        WHERE a.run=? AND f.boot=1
        ORDER BY a.status IS NOT 0, coalesce(json_extract(a.raw, '$.placement.mode'), 0) NOT IN (1, 2),
                 d.exes, d.title, f.path, a.sha''', (run,)).fetchall()
    variants = {}
    unassigned = set()
    for sha, status, disc, title, path, keys, mode in rows:
        if not keys or keys == '[]':
            unassigned.add(disc)
            continue
        group = variants.setdefault(keys, dict(exes=set(), discs=set(), layout_ok=set(), example=(title, path, status, mode)))
        group['exes'].add(sha)
        group['discs'].add(disc)
        if status == 0:
            group['layout_ok'].add(disc)
    if not variants:
        raise SystemExit('run %d has no boot libcd signature sets' % run)
    print('run %d: %d boot signature sets, %d discs without a set' % (run, len(variants), len(unassigned)))
    print('  signature     bodies   EXEs  discs  layout OK  representative')
    for keys, group in sorted(variants.items(), key=lambda item: (-len(item[1]['discs']), item[0]))[:a.top]:
        digest = hashlib.sha256(keys.encode()).hexdigest()[:12]
        title, path, status, mode = group['example']
        print('  %s  %6d %6d %6d %10d  %s | %s | %s%s' %
              (digest, len(json.loads(keys)), len(group['exes']), len(group['discs']), len(group['layout_ok']),
               title, path, status_name(status), ', conditional fit' if mode in (1, 2) else ''))


def canonical_address(address):
    # KUSEG and the two direct-mapped kernel aliases identify the same RAM.
    if address < 0x20000000:
        return address
    if 0x80000000 <= address < 0xc0000000:
        return address & 0x1fffffff
    return address


def cmd_overlays(a):
    con = db(a.root)
    if a.disc <= 0 or not con.execute('SELECT 1 FROM disc WHERE id=?', (a.disc,)).fetchone():
        raise SystemExit('DISC_ID must identify an existing positive numeric disc')
    if not a.label.strip():
        raise SystemExit('--label must not be empty')
    extents = con.execute('SELECT path, lba, size, exe FROM file WHERE disc=?', (a.disc,)).fetchall()
    counts = {'overlay': 0, 'exe': 0, 'unmapped': 0, 'ambiguous': 0}
    grouped = {}
    inserted = 0
    try:
        with open(a.trace, encoding='utf-8') as trace, con:
            for line_no, line in enumerate(trace, 1):
                if not line.strip():
                    continue
                try:
                    r = json.loads(line)
                    if not isinstance(r, dict):
                        raise ValueError('expected an object')
                    for field in ('lba', 'offset', 'pc', 'address', 'bytes'):
                        if type(r.get(field)) is not int:
                            raise ValueError('%s must be an integer' % field)
                    if not (0 <= r['lba'] <= (2**63 - 1 - 2048) // 2048
                            and 0 <= r['offset'] <= 2044 and r['offset'] % 4 == 0):
                        raise ValueError('LBA or payload offset out of range')
                    if not (0 <= r['pc'] <= 0xffffffff and 0 <= r['address'] <= 0xffffffff):
                        raise ValueError('PC or address out of range')
                    if r['bytes'] != 4 or r.get('source') != 'optical-dma':
                        raise ValueError('expected a four-byte optical-dma execution proof')
                    if (r['pc'] & 3 or r['address'] & 3 or
                            canonical_address(r['pc']) != canonical_address(r['address']) or
                            canonical_address(r['pc']) >= 0x200000):
                        raise ValueError('PC and address must be aligned aliases of the same instruction in 2 MiB RAM')
                except (ValueError, json.JSONDecodeError) as e:
                    raise ValueError('%s:%d: %s' % (a.trace, line_no, e)) from e
                start = r['lba'] * 2048 + r['offset']
                matches = [(path, exe) for path, lba, size, exe in extents
                           if lba is not None and size is not None and
                           lba * 2048 <= start and start + 4 <= lba * 2048 + size]
                if not matches:
                    counts['unmapped'] += 1
                elif len(matches) > 1:
                    counts['ambiguous'] += 1
                elif matches[0][1] is not None:
                    counts['exe'] += 1
                else:
                    path = matches[0][0]
                    counts['overlay'] += 1
                    grouped[path] = grouped.get(path, 0) + 1
                    cur = con.execute('INSERT OR IGNORE INTO overlay_observation VALUES (?,?,?,?,?,?,?,?)',
                                      (a.disc, path, a.label, r['lba'], r['offset'], r['pc'],
                                       r['address'], r['source']))
                    inserted += cur.rowcount
    except (OSError, ValueError) as e:
        raise SystemExit(str(e)) from e
    print('disc %d, label %s: %d overlay proofs (%d new), %d EXE, %d unmapped, %d ambiguous' %
          (a.disc, a.label, counts['overlay'], inserted, counts['exe'], counts['unmapped'], counts['ambiguous']))
    for path, count in sorted(grouped.items()):
        print('  %6d  %s' % (count, path))


def cmd_runs(a):
    con = db(a.root)
    for r in con.execute('SELECT id, label, commit_id, dirty, started FROM run ORDER BY id'):
        print('%3d  %-20s %s%s  %s' % (r[0], r[1] or '', r[2], '+dirty' if r[3] else '', r[4]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--root', type=pathlib.Path, default=DEFAULT_ROOT)
    sub = ap.add_subparsers(dest='cmd', required=True)
    s = sub.add_parser('scan'); s.add_argument('romdir'); s.add_argument('--jobs', type=int, default=6)
    s = sub.add_parser('analyze'); s.add_argument('--label'); s.add_argument('--jobs', type=int, default=8)
    s = sub.add_parser('report'); s.add_argument('--run', type=int); s.add_argument('--top', type=int, default=15)
    s = sub.add_parser('diff'); s.add_argument('run_a', type=int); s.add_argument('run_b', type=int)
    s.add_argument('--top', type=int, default=40)
    s.add_argument('--gate', action='store_true', help='require full runs and exit nonzero on changed results')
    s = sub.add_parser('variants'); s.add_argument('--run', type=int); s.add_argument('--top', type=int, default=20)
    s = sub.add_parser('overlays'); s.add_argument('disc', type=int); s.add_argument('trace')
    s.add_argument('--label', required=True, help='provenance label for this trace')
    sub.add_parser('runs')
    a = ap.parse_args()
    a.root = a.root.expanduser().resolve()
    for repo in (PV2, PV2.parent / 'ps1-mmce', PV2.parent / 'ps1-mmce-suite'):
        if a.root == repo or repo in a.root.parents:
            raise SystemExit('--root must be outside the repositories (it holds game data)')
    dict(scan=cmd_scan, analyze=cmd_analyze, report=cmd_report, diff=cmd_diff,
         variants=cmd_variants, overlays=cmd_overlays, runs=cmd_runs)[a.cmd](a)


if __name__ == '__main__':
    main()
