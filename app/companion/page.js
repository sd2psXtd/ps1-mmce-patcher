'use strict';
const token = location.hash.slice(1), $ = (q, from = document) => from.querySelector(q), all = (q, from = document) => [...from.querySelectorAll(q)];
let at = null, sources = null, shape = [176, 112], screenShape = [512, 240], open = null, version = 0;
const wanted = new Set();                                   // games made just now whose covers are to be found

async function call(name, args = {}) {
  let reply;
  try { reply = await fetch(name, {method: 'POST', headers: {'X-Token': token}, body: JSON.stringify(args)}); }
  catch { throw new Error('MMCE Companion is not running any more. Start it again.'); }
  if (reply.status === 403) throw new Error('This page is from an earlier start. Use the address MMCE Companion opened last.');
  const data = await reply.json();
  if (!reply.ok) throw new Error(data.error);
  return data;
}
const picture = (name, args) => name + '?' + new URLSearchParams({...args, token});
let quiet;
function say(text) { const s = $('#said'); s.textContent = text; s.hidden = false; clearTimeout(quiet); quiet = setTimeout(() => s.hidden = true, 5000); }
const doing = f => async (...a) => { try { await f(...a); } catch (e) { say(e.message); } };
function make(tag, props = {}, ...inside) { const e = Object.assign(document.createElement(tag), props); e.append(...inside); return e; }
const size = n => n >= 1e9 ? (n / 1e9).toFixed(1) + ' GB' : Math.max(1, Math.round(n / 1e6)) + ' MB';
const plural = (n, one, many = one + 's') => n + ' ' + (n === 1 ? one : many);

// ---- the card ----
async function read(path) {
  const button = $('#card');
  const tell = (done, of) => { const text = of ? `Reading the card: ${done} of ${of}` : 'Reading the card'; $('span', button).textContent = text; if (!at) $('#nothing').replaceChildren(make('h2', {}, text), make('p', {}, 'The first time this takes a while if the card is inside the memory card device.')); };
  $('small', button).textContent = ''; tell(0, 0);
  const steps = setInterval(() => call('jobs').then(r => { if (r.reading[1]) tell(...r.reading); }).catch(() => { }), 500);
  try { at = await call('card', {path}); version = Date.now(); }
  catch (e) { at = null; clearInterval(steps); show(); throw e; }
  clearInterval(steps);
  $('#folder').value = at.folder;
  show();
}
function art(box, g) {
  box.replaceChildren(); box.dataset.region = g.region;
  if (g.cover) box.append(make('img', {alt: '', loading: 'lazy', src: picture('picture', {path: g.discs[0].path, v: version})}));
  else box.append(g.title);
}
function show() {
  const button = $('#card'), games = at ? at.games : [];
  $('span', button).textContent = at ? at.path.split(/[\\/]/).filter(Boolean).pop() || at.path : 'Choose the SD card'; button.title = at ? at.path : ''; $('small', button).textContent = at ? size(at.free) + ' free' : '';
  $('#games .tools').hidden = !games.length;
  const q = $('#filter').value.toLowerCase(), some = games.filter(g => (g.title + ' ' + g.id + ' ' + g.where).toLowerCase().includes(q));
  $('#total').textContent = q ? `${some.length} of ${games.length}` : plural(games.length, 'game');
  $('#grid').replaceChildren(...some.map(g => {
    const box = make('div', {className: 'art'}); art(box, g);
    const facts = [g.region, g.several && plural(g.discs.length, 'disc'), size(g.bytes)].filter(Boolean).join(', ');
    const e = make('button', {className: 'game', title: g.discs[0].file, onclick: () => detail(g)}, box, make('div', {className: 'about'}, make('b', {}, g.title), make('small', {className: g.error || !g.runs ? 'warn' : ''}, g.error || (g.runs ? facts : 'Does not run'))));
    return e;
  }));
  const missing = games.filter(g => !g.cover && g.serial && !g.error), old = games.filter(g => g.old);
  $('#missing').hidden = !missing.length; $('#missing').textContent = `Get ${plural(missing.length, 'missing cover')}`;
  $('#old').hidden = !old.length; $('#old').textContent = `Bring ${plural(old.length, 'older image')} up to date`;
  const none = $('#nothing');
  none.hidden = !!some.length;
  if (!at) none.replaceChildren(make('h2', {}, 'Choose the SD card'), make('p', {}, 'Put the SD card of the memory card device into this computer, or connect the device in its USB drive mode.'), make('button', {className: 'main', onclick: chooseCard}, 'Choose the card'));
  else if (!games.length) none.replaceChildren(make('h2', {}, 'No games on this card yet'), make('p', {}, 'Make images of your discs for it.'), make('button', {className: 'main', onclick: () => tab('add')}, 'Add games'));
  else none.replaceChildren(make('p', {}, 'No game has that in its name.'));
  $('#launcher').textContent = !at ? 'Choose the SD card first.' : {
    none: 'The launcher is not on this card. It goes to the top folder as BOOT.EXE; boot discs and boot cartridges for these cards start that file.',
    same: 'This version of the launcher is on the card, as BOOT.EXE.', older: 'Another version of the launcher is on the card, as BOOT.EXE.',
    other: 'BOOT.EXE on this card is another program. It is kept as BOOT-OLD.EXE if you install the launcher.'}[at.launcher.now] + (at.launcher.here ? '' : ' This copy of MMCE Companion comes without the launcher.');
  $('#install').disabled = !at || !at.launcher.here || at.launcher.now === 'same';
  $('#install').textContent = at && at.launcher.now === 'older' ? 'Update the launcher' : 'Install the launcher';
  choose(); scenes();
}
$('#filter').oninput = show;
$('#again').onclick = doing(() => read(at.path));
$('#old').onclick = doing(async () => { await call('programs', {paths: at.games.filter(g => g.old).flatMap(g => g.discs.filter(d => !d.programs && !d.error).map(d => d.path))}); watch(); });
$('#install').onclick = doing(async () => { const r = await call('install', {path: at.path}); await read(at.path); say(r.kept ? `The launcher is on the card. The program that was there is now ${r.kept}.` : 'The launcher is on the card.'); });

// ---- covers ----
async function cover(blob, paths) {
  const image = await createImageBitmap(blob), wide = image.width / image.height;
  await call('cover', {paths, width: shape[0], height: shape[1], pixels: pixels(image, ...shape, wide > 0.8 && wide < 1.3 ? wide : 1)});       // nearly square: all of it
}
// The middle of the picture, `wide` times as wide as high, on w x h pixels whatever shape they have on the TV.
function pixels(image, w, h, wide) {
  const canvas = make('canvas', {width: w, height: h}), c = canvas.getContext('2d', {willReadFrequently: true});
  const iw = Math.min(image.width, image.height * wide), ih = Math.min(image.height, image.width / wide);
  c.imageSmoothingQuality = 'high'; c.fillRect(0, 0, w, h);
  c.drawImage(image, (image.width - iw) / 2, (image.height - ih) / 2, iw, ih, 0, 0, w, h);
  const bytes = c.getImageData(0, 0, w, h).data; let text = '';
  for (let i = 0; i < bytes.length; i += 8192) text += String.fromCharCode(...bytes.subarray(i, i + 8192));
  return btoa(text);
}
async function find(serial, paths) {
  const r = await fetch(picture('find_cover', {serial}));
  if (!r.ok) throw new Error(await r.text() || 'No cover');
  await cover(await r.blob(), paths);
}
$('#missing').onclick = doing(async () => {
  const list = at.games.filter(g => !g.cover && g.serial && !g.error), b = $('#missing'); let good = 0;
  b.disabled = true;
  for (const [i, g] of list.entries()) {
    b.textContent = `Cover ${i + 1} of ${list.length}`;
    try { await find(g.serial, g.discs.map(d => d.path)); ++good; g.cover = true; } catch (e) { if (/not running/.test(e.message)) break; }
  }
  b.disabled = false; version = Date.now(); show(); say(`${good} of ${plural(list.length, 'cover')} found`);
});

// ---- backgrounds ----
function scenes() {
  $('#scene-add').disabled = !at;
  $('.scenes').replaceChildren(...(at ? at.backgrounds : []).map(name => make('figure', {}, make('img', {alt: '', src: picture('background_picture', {path: at.path, name, v: version})}),
    make('figcaption', {}, make('span', {title: name}, name), make('button', {className: 'plain', onclick: doing(async () => { at.backgrounds = (await call('background_remove', {path: at.path, name})).backgrounds; scenes(); })}, 'Remove')))));
}
async function addScenes(files) {
  const list = [...files].filter(f => f.type.startsWith('image/'));
  if (!at) throw new Error('Choose the SD card first');
  if (!list.length) throw new Error('Drop a picture file here');
  for (const f of list) { say(`Adding ${f.name}`); at.backgrounds = (await call('background', {path: at.path, name: f.name.replace(/\.[^.]+$/, ''), pixels: pixels(await createImageBitmap(f), ...screenShape, 4 / 3)})).backgrounds; }
  version = Date.now(); scenes(); say(`${plural(list.length, 'background')} on the card`);
}
$('#scene-add').onclick = () => $('#scenes input').click();
$('#scenes input').onchange = doing(async e => { const f = [...e.target.files]; e.target.value = ''; if (f.length) await addScenes(f); });
const wall = $('#scenes');
wall.ondragover = e => { e.preventDefault(); wall.classList.add('over'); }; wall.ondragleave = e => { if (!wall.contains(e.relatedTarget)) wall.classList.remove('over'); };
wall.ondrop = doing(async e => { e.preventDefault(); wall.classList.remove('over'); await addScenes(e.dataTransfer.files); });

// ---- a game ----
function detail(g) {
  open = g; const d = $('#detail');
  $('h2', d).textContent = g.title; art($('.art', d), g);
  $('#name').value = g.discs[0].name || g.title; $('#find').disabled = !g.serial; $('#find').title = g.serial ? '' : 'The image has no serial number';
  $('#facts').replaceChildren(make('small', {}, [g.serial, g.region, 'Folder ' + g.where].filter(Boolean).join(', ')), ...(g.known ? [make('p', {className: 'warn'}, g.known + '.')] : []));
  $('ul', d).replaceChildren(...g.discs.map(i => make('li', {}, i.file, make('br'), make('small', {className: i.error ? 'warn' : ''}, i.error || [size(i.bytes), i.audio && plural(i.audio, 'audio track')].filter(Boolean).join(', ')))));
  $('#list').hidden = !g.several || g.playlist;
  if (!d.open) d.showModal();
}
const changed = async () => { const key = open.discs[0].path; await read(at.path); const g = at.games.find(x => x.discs[0].path === key); if (g && $('#detail').open) detail(g); };
const paths = () => open.discs.map(d => d.path);
$('#find').onclick = doing(async () => { await find(open.serial, paths()); await changed(); });
$('#choose').onclick = () => $('#detail input[type=file]').click();
$('#detail input[type=file]').onchange = doing(async e => { const f = e.target.files[0]; e.target.value = ''; if (f) { await cover(f, paths()); await changed(); } });
const drop = $('#detail .art');
drop.ondragover = e => { e.preventDefault(); drop.classList.add('over'); }; drop.ondragleave = () => drop.classList.remove('over');
drop.ondrop = doing(async e => { e.preventDefault(); drop.classList.remove('over'); const f = e.dataTransfer.files[0]; if (!f || !f.type.startsWith('image/')) throw new Error('Drop a picture file here'); await cover(f, paths()); await changed(); });
$('#name-save').onclick = doing(async () => { for (const p of paths()) await call('title', {path: p, title: $('#name').value}); await changed(); say('Saved'); });
$('#list').onclick = doing(async () => { await call('playlist', {folder: open.discs[0].folder, game: open.discs[0].game}); await changed(); say('The playlist is made'); });

// ---- the folder dialog ----
function pick(title, begin, button) {
  const d = $('#pick'), input = $('input', d); let here = null;
  $('h2', d).textContent = title; $('#take').textContent = button;
  const go = doing(async path => {
    const f = await call('folders', {path}); here = f.path; input.value = f.path;
    $('.places', d).replaceChildren(...f.places.map(p => make('button', {onclick: () => go(p.path), className: p.likely ? 'main' : ''}, p.name)));
    const row = (name, path) => make('button', {onclick: () => go(path)}, name);
    $('.folders', d).replaceChildren(...(f.up ? [row('.. (up)', f.up)] : []), ...f.folders.map(n => row(n, f.path.endsWith(f.separator) ? f.path + n : f.path + f.separator + n)));
    $('.folders', d).scrollTop = 0;
  });
  $('.field button', d).onclick = () => go(input.value); input.onkeydown = e => { if (e.key === 'Enter') { e.preventDefault(); go(input.value); } };
  go(begin || ''); d.showModal();
  return new Promise(done => { d.onclose = () => done(null); $('#take').onclick = () => { d.onclose = null; d.close(); done(here); }; });
}
const chooseCard = doing(async () => { const p = await pick('Where is the SD card?', at && at.path, 'This is the card'); if (p) { await read(p); if (sources) await look(sources.path); } });
$('#card').onclick = chooseCard;
all('[data-close]').forEach(b => b.onclick = () => b.closest('dialog').close());

// ---- adding games ----
let settings = {};
const fresh = s => !s.error && !s.there && s.runs;               // what is worth an image
async function look(path) {
  $('#fromwhere').textContent = 'Looking for disc images'; $('#found').hidden = true; $('#addhelp').hidden = true;
  try { sources = await call('sources', {path, card_path: at ? at.path : ''}); } catch (e) { $('#fromwhere').textContent = ''; $('#addhelp').hidden = false; throw e; }
  $('#fromwhere').textContent = `${sources.path}: ${plural(sources.found.length, 'disc')}`; $('#found').hidden = !sources.found.length;
  const few = sources.found.filter(fresh).length <= 30;        // a whole collection is not meant to go on the card
  $('#sift').value = '';
  $('#sources').replaceChildren(...sources.found.map((s, i) => {
    const box = make('input', {type: 'checkbox', disabled: !!s.error, checked: few && fresh(s), onchange: choose}); box.dataset.i = i;
    return make('label', {}, box, make('span', {}, make('b', {}, s.file.replace(/\.[^.]+$/, '')), make('small', {className: s.error || s.known ? 'warn' : ''}, s.error || [s.known, s.there && 'already on the card', s.where !== '.' && s.where, s.audio && plural(s.audio, 'audio track')].filter(Boolean).join(', '))),
      make('small', {className: 'code'}, s.id), make('small', {className: 'size'}, s.bytes ? size(s.bytes) : ''));
  }));
  choose();
}
const chosen = () => all('#sources input:checked').map(b => sources.found[b.dataset.i]);
function choose() {
  const list = sources ? chosen() : [], bytes = list.reduce((n, s) => n + s.bytes, 0), b = $('#make');
  $('#count').textContent = list.length ? `${plural(list.length, 'disc')}, ${size(bytes)}` + (at ? `; the card has ${size(at.free)} left` : '') : '';
  b.disabled = !list.length || !at; b.textContent = !at ? 'Choose the card first' : list.length ? `Make ${plural(list.length, 'image')}` : 'Make images';
  const some = shown();
  $('#all').checked = !!some.length && some.every(b => b.checked); $('#allof').textContent = $('#sift').value ? 'All of these' : 'All new ones';
}
const shown = () => sources ? all('#sources label:not([hidden]) input:not(:disabled)').filter(b => fresh(sources.found[b.dataset.i])) : [];
$('#all').onchange = e => { shown().forEach(b => b.checked = e.target.checked); choose(); };
$('#sift').oninput = () => {
  const words = $('#sift').value.toLowerCase().split(/\s+/).filter(Boolean);
  all('#sources label').forEach(l => { const s = sources.found[$('input', l).dataset.i], t = (s.file + ' ' + s.id).toLowerCase(); l.hidden = !words.every(w => t.includes(w)); });
  choose();
};
$('#from').onclick = doing(async () => { const p = await pick('Where are the disc images?', sources ? sources.path : settings.source, 'Look here'); if (p) await look(p); });
$('#make').onclick = doing(async () => {
  const r = await call('pack', {card_path: at.path, items: chosen().map(s => ({path: s.path, bytes: s.bytes})), folder: $('#folder').value, own_folder: $('#own').checked});
  if ($('#covers').checked) r.jobs.forEach(j => wanted.add(j));
  all('#sources input').forEach(b => b.checked = false); choose(); watch();
});

// ---- work in progress ----
let watching = false, before = {};
async function watch() {
  if (watching) return;
  watching = true;
  try {
    for (;;) {
      const {jobs} = await call('jobs'); let news = false;
      for (const j of jobs) { if (before[j.id] && before[j.id] !== j.state && ['done', 'failed'].includes(j.state)) news = true; before[j.id] = j.state; }
      const list = $('#work .list'), busy = jobs.some(j => ['waiting', 'running'].includes(j.state));
      $('#work').hidden = !jobs.length;
      const order = {running: 0, waiting: 1, failed: 2, stopped: 3, done: 4};
      list.replaceChildren(...jobs.sort((a, b) => order[a.state] - order[b.state] || a.id - b.id).map(j => {
        const left = j.left === null ? '' : j.left > 90 ? `, ${Math.round(j.left / 60)} min` : `, ${j.left} s`;
        const text = {waiting: 'Waiting', done: j.note || 'Done', stopped: 'Stopped', failed: j.error, running: j.speed ? `${size(j.speed)}/s${left}` : j.text}[j.state];
        return make('div', {className: 'job'}, make('div', {}, make('b', {}, j.title), make('small', {className: j.state === 'failed' || j.state === 'done' && j.note ? 'warn' : ''}, text)),
          make('progress', {max: j.bytes || 1, value: j.state === 'done' ? j.bytes || 1 : j.done, hidden: !['running', 'waiting'].includes(j.state)}),
          ['running', 'waiting'].includes(j.state) ? make('button', {className: 'plain', onclick: doing(() => call('cancel', {id: j.id}))}, 'Stop') : make('span'));
      }));
      if (!busy && jobs.length) list.prepend(make('button', {className: 'plain', style: 'float:right', onclick: doing(async () => { await call('clear'); $('#work').hidden = true; })}, 'Clear'));
      if (news && at) {
        await read(at.path);
        for (const j of jobs) if (j.state === 'done' && wanted.delete(j.id)) {
          const g = at.games.find(g => g.discs.some(d => d.path === j.result));
          if (g && !g.cover && g.serial) { try { await find(g.serial, [j.result]); g.cover = true; } catch { } }
        }
        version = Date.now(); show();
      }
      if (!busy) break;
      await new Promise(r => setTimeout(r, 700));
    }
  } catch (e) { say(e.message); }
  watching = false;
}
setInterval(() => { if (!watching) call('jobs').catch(() => { }); }, 45000);         // it ends when no page is open for some minutes

// ---- tabs, beginning ----
function tab(name) { for (const b of all('[data-tab]')) { const on = b.dataset.tab === name; b.setAttribute('aria-selected', on); $('#' + b.dataset.tab).hidden = !on; } }
all('[data-tab]').forEach(b => b.onclick = () => tab(b.dataset.tab));
$('#address-save').onclick = doing(async () => { await call('covers', {address: $('#address').value.trim()}); say('Saved'); });
doing(async () => {
  show();
  const s = await call('start'); shape = s.cover; screenShape = s.screen; settings = s.settings; $('#address').value = s.settings.covers;
  const likely = s.places.find(p => p.path === s.settings.card) || s.places.find(p => p.likely);
  if (likely) await read(likely.path); else if (s.settings.card) await read(s.settings.card).catch(() => { });
  watch();
})();
