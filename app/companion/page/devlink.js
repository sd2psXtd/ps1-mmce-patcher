import {$, base64, call, make} from './dom.js';

export function initDevLink(maxBytes) {
  const port = $('#devlink-port');
  const exe = $('#devlink-exe');
  const send = $('#devlink-send');
  const refresh = $('#devlink-refresh');
  const status = $('#devlink-status');
  let busy = false;

  function message(text, error = false) {
    status.textContent = text;
    status.classList.toggle('warn', error);
  }

  function controls() {
    port.disabled = busy || ![...port.options].some(option => option.value);
    exe.disabled = busy;
    refresh.disabled = busy;
    send.disabled = busy || !port.value || !exe.files.length;
  }

  async function findAdapters() {
    busy = true;
    controls();
    const previous = port.value;
    message('');
    try {
      const {ports} = await call('devlink_ports');
      port.replaceChildren(...ports.map(name => make('option', {value: name}, name)));
      if (ports.length > 1) port.prepend(make('option', {value: ''}, 'Choose an adapter'));
      if (ports.includes(previous)) port.value = previous;
      else if (ports.length > 1) port.value = '';
      if (!ports.length) port.append(make('option', {value: ''}, 'No DevLink adapter found'));
    } catch (error) {
      port.replaceChildren(make('option', {value: ''}, 'Could not list adapters'));
      message(error.message, true);
    } finally {
      busy = false;
      controls();
    }
  }

  exe.onchange = () => {
    message('');
    controls();
  };
  port.onchange = () => {
    message('');
    controls();
  };
  refresh.onclick = findAdapters;
  $('#devlink-form').onsubmit = async event => {
    event.preventDefault();
    const file = exe.files[0];
    const adapter = port.value;
    if (busy || !file || !adapter) return;
    if (file.size < 4096 || file.size > maxBytes) {
      message('Choose a PS-X EXE between 4 KiB and 2 MiB.', true);
      return;
    }

    busy = true;
    controls();
    message(`Sending ${file.name}…`);
    try {
      const image = base64(new Uint8Array(await file.arrayBuffer()));
      await call('devlink_send', {port: adapter, image});
      message('The PS1 loader accepted the launch.');
    } catch (error) {
      message(error.message, true);
    } finally {
      busy = false;
      controls();
    }
  };

  $('#tab-devlink').hidden = false;
  $('#tab-devlink').addEventListener('focus', findAdapters, {once: true});
  $('#tab-devlink').addEventListener('click', () => {
    if (!busy && port.options[0]?.textContent === 'Looking for adapters…') findAdapters();
  });
}
