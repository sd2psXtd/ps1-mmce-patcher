// The folder chooser: a browser does not tell a page where a file is, so the app lists the folders.
import {$, call, doing, make} from './dom.js';

// The folder `name` inside the folder of a 'folders' answer.
function childPath(folder, name) {
  if (folder.path.endsWith(folder.separator)) return folder.path + name;
  return folder.path + folder.separator + name;
}

// Lets the user choose a folder, starting at `begin`. Resolves to its path, or null if cancelled.
export function pickFolder(title, begin, button) {
  const dialog = $('#pick'), input = $('input', dialog);
  let here = null;
  $('h2', dialog).textContent = title;
  $('#take').textContent = button;

  const row = (name, path) => make('button', {onclick: () => go(path)}, name);
  const place = p => make('button', {onclick: () => go(p.path), className: p.likely ? 'main' : ''}, p.name);
  const go = doing(async path => {
    const folder = await call('folders', {path});
    here = folder.path;
    input.value = folder.path;
    $('.places', dialog).replaceChildren(...folder.places.map(place));
    const up = folder.up ? [row('.. (up)', folder.up)] : [];
    const inside = folder.folders.map(name => row(name, childPath(folder, name)));
    $('.folders', dialog).replaceChildren(...up, ...inside);
    $('.folders', dialog).scrollTop = 0;
  });

  $('.field button', dialog).onclick = () => go(input.value);
  input.onkeydown = e => {
    if (e.key !== 'Enter') return;
    e.preventDefault();
    go(input.value);
  };
  go(begin || '');
  dialog.showModal();
  return new Promise(done => {
    dialog.onclose = () => done(null);
    $('#take').onclick = () => {
      dialog.onclose = null;
      dialog.close();
      done(here);
    };
  });
}
