// Helpers: the app's requests, finding and making elements, texts.

// The app's address ends in #token; nothing is served without it.
export const token = location.hash.slice(1);

export const $ = (query, from = document) => from.querySelector(query);
export const all = (query, from = document) => [...from.querySelectorAll(query)];

// Asks the app; an Error with a text for the user if that does not work.
export async function call(name, args = {}) {
  let reply;
  try {
    reply = await fetch(name, {method: 'POST', headers: {'X-Token': token}, body: JSON.stringify(args)});
  } catch {
    throw new Error('sd2psXtd Companion is not running any more. Start it again.');
  }
  if (reply.status === 403) {
    throw new Error('This page is from an earlier start. Use the address sd2psXtd Companion opened last.');
  }
  const data = await reply.json();
  if (!reply.ok) throw new Error(data.error);
  return data;
}

// The address of a picture: an <img> cannot send a header, so the token is in it.
export const pictureAddress = (name, args) => name + '?' + new URLSearchParams({...args, token});

// A message at the bottom for a few seconds.
let quiet;
export function say(text) {
  const said = $('#said');
  said.textContent = text;
  said.hidden = false;
  clearTimeout(quiet);
  quiet = setTimeout(() => said.hidden = true, 5000);
}

// An event handler that shows what goes wrong.
export const doing = action => async (...args) => {
  try {
    await action(...args);
  } catch (e) {
    say(e.message);
  }
};

// A new element with these properties and children.
export function make(tag, props = {}, ...inside) {
  const element = Object.assign(document.createElement(tag), props);
  element.append(...inside);
  return element;
}

export function base64(bytes) {
  let text = '';
  for (let at = 0; at < bytes.length; at += 0x8000) text += String.fromCharCode(...bytes.subarray(at, at + 0x8000));
  return btoa(text);
}

export function formatSize(bytes) {
  if (bytes >= 1e9) return (bytes / 1e9).toFixed(1) + ' GB';
  return Math.max(1, Math.round(bytes / 1e6)) + ' MB';
}

export const plural = (n, one, many = one + 's') => n + ' ' + (n === 1 ? one : many);

export const withoutSuffix = file => file.replace(/\.[^.]+$/, '');

export function showTab(name) {
  for (const button of all('[data-tab]')) {
    const on = button.dataset.tab === name;
    button.setAttribute('aria-selected', on);
    button.tabIndex = on ? 0 : -1;
    $('#' + button.dataset.tab).hidden = !on;
  }
}
