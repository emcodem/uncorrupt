import { T, fill } from './texts.js';

const ENGINE = 'worker.js';
const BIG = 4e9;
const MARKS = {
  yes: 'M13 1a12 12 0 1 0 0 24 12 12 0 0 0 0-24zm-2 17-5-5 2-2 3 3 7-7 2 2z',
  likely: 'M13 1a12 12 0 1 0 0 24 12 12 0 0 0 0-24zm0 2.500v19a9.500 9.500 0 0 1 0-19z',
  unsure: 'M13 1a12 12 0 1 0 0 24 12 12 0 0 0 0-24zm0 2.500a9.500 9.500 0 1 1 0 19 9.500 9.500 0 0 1 0-19zM12 17h2.500v2.500H12zM9 10.500C9 6 17 6 17 10.500c0 2.500-2.700 2.700-2.700 5h-2.300c0-3.500 2.700-3.500 2.700-5 0-1.800-3.400-1.800-3.400 0z'
};
// The new file is of the same kind as the broken one. These names say what that is, the same as wanted() in core/recover/recover.cpp.
const KINDS = { mp4: 'mp4', m4v: 'mp4', m4a: 'mp4', mov: 'mov', qt: 'mov', mkv: 'mkv', webm: 'mkv', mka: 'mkv' };

const $ = id => document.getElementById(id);
const mock = new URLSearchParams(location.search).get('mock');
// The Windows program shows this page under its own address and brings the engine and the disk with it (gui/page/window.js).
const native = location.host === 'uncorrupt.example' ? await import('./window.js') : null;
if (native) Object.assign(T, native.texts);
// Whether the browser can write straight to a place the user chooses
const direct = () => !native && !!globalThis.showSaveFilePicker;

// Element from a tag, its properties and its children. Text only ever becomes a text node.
function h(tag, props, ...children) {
  const e = Object.assign(document.createElement(tag), props);
  e.append(...children.filter(c => c != null));
  return e;
}

const bytes = n => {
  const i = n < 1000 ? 0 : Math.min(4, Math.floor(Math.log10(n) / 3));
  return `${(n / 1000 ** i).toLocaleString('en', { maximumFractionDigits: i > 1 ? 1 : 0 })} ${['bytes', 'kB', 'MB', 'GB', 'TB'][i]}`;
};
const clock = s => `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, '0')}`;

function canvas({ width, height, rgba }, label) {
  const c = h('canvas', { width, height });
  if (label) { c.setAttribute('role', 'img'); c.setAttribute('aria-label', label); } else c.setAttribute('aria-hidden', 'true');
  c.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(rgba), width, height), 0, 0);
  return c;
}

let worker = null;    // the engine; one per run, so that nothing of an old run can arrive in a new one
let ready = false;
let dead = false;     // the engine cannot be used at all
let chosen = null;    // the file to work on next
let run = null;       // the last start and everything known about it
const busy = () => run?.state === 'running';

// ---------- engine ----------

function load() {
  worker?.terminate();
  ready = false;
  const w = worker = native?.engine() ?? new Worker(mock !== null ? `mock-worker.js${location.search}` : ENGINE, { type: 'module' });
  w.onmessage = e => { if (w === worker) receive(e.data); };
  w.onerror = e => {
    if (w !== worker) return;
    e.preventDefault();
    if (!ready) dead = true;
    if (busy()) receive({ type: 'error', text: ready ? T.crashed : T.noEngine, detail: [e.message, e.filename, e.lineno].filter(Boolean).join(' ') });
    else notice(T.noEngine);
  };
}

const begin = () => worker.postMessage({ type: 'start', file: run.file, hints: run.hints, save: run.save });

function receive(m) {
  if (m.type === 'ready') {
    ready = true;
    const old = $('codec').value;
    $('codec').replaceChildren(new Option(T.auto, ''), ...(m.formats ?? []).map(f => new Option(f, f)));
    $('codec').value = old;
    $('referenceField').hidden = !m.hints?.includes('reference');
    if (busy()) begin();
  } else if (run && run.state !== 'stopped' && run.state !== 'failed') ({ progress, found, note, preview, question, result, error })[m.type]?.(m);
}

// ---------- file and options ----------

function notice(text, field) {
  document.querySelectorAll('[aria-invalid]').forEach(e => e.removeAttribute('aria-invalid'));
  $('notice').textContent = text;
  $('notice').hidden = !text;
  if (field) { field.setAttribute('aria-invalid', 'true'); field.focus(); }
}

const ending = file => /\.(\w+)$/.exec(file.name)?.[1].toLowerCase();

async function open(file, count = 1) {
  if (busy()) return notice(T.busy);
  const problem = !file.size ? T.empty : native ? '' : await file.slice(0, 1).arrayBuffer().then(() => '', () => T.unreadable);
  if (busy()) return;
  if (problem) return notice(fill(problem, { name: file.name }));
  chosen = file;
  $('name').textContent = `${file.name} (${bytes(file.size)})`;
  $('container').options[0].text = KINDS[ending(file)] ? T.sameKind : T.chooseKind;
  $('container').value = KINDS[ending(file)] ?? '';
  $('go').disabled = dead;
  notice(count > 1 ? fill(T.onlyOne, { name: file.name }) : '');
  $('go').focus();
}

// The options as hints for the engine, or nothing after telling what is wrong with one
function readHints() {
  const hints = {}, value = id => $(id).value.trim();
  const bad = (id, example, text = value(id)) => notice(fill(T.bad, { value: text, field: T[id], example }), $(id));
  if (value('want')) hints[value('want')] = true;
  if (value('codec')) hints.codec = value('codec');
  if (value('size')) {
    const m = /^(\d{2,5})\s*[x×*]\s*(\d{2,5})$/i.exec(value('size'));
    if (!m) return bad('size', '1920x1080');
    [hints.width, hints.height] = [Number(m[1]), Number(m[2])];
  }
  for (const [id, example] of [['fps', '29.97'], ['tracks', '2'], ['channels', '2'], ['rate', '48000']]) if (value(id)) {
    const n = Number(value(id).replace(',', '.'));
    if (!(n > 0) || id !== 'fps' && n % 1) return bad(id, example);
    hints[id] = n;
  }
  for (const part of value('set').split(/[\s,;]+/).filter(Boolean)) {
    const m = /^(\w+)=(-?\d+(?:\.\d+)?)$/.exec(part);
    if (!m) return bad('set', 'init_qp=23', part);
    (hints.set ??= {})[m[1]] = Number(m[2]);
  }
  if (!$('referenceField').hidden && $('reference').files[0]) hints.reference = $('reference').files[0];
  const kind = value('container');
  if (!kind) return notice(fill(T.needKind, { name: chosen.name }), $('container'));
  if (kind !== KINDS[ending(chosen)]) hints.container = kind;
  return hints;
}

// The browser's own dialog. Returns the place, null if there is none to be had, or undefined if the user went back.
async function place(hints) {
  const kind = $('container').value, end = hints.soundOnly || ['m4a', 'mka'].includes(ending(chosen)) ? kind === 'mkv' ? 'mka' : 'm4a' : kind;
  // The browser empties a file that is picked here at once, which would cost the recording. So the dialog first lists only names with an
  // ending that no file in use has (Windows adds "All Files" regardless). With a known type it would list all files of that type again.
  const used = [chosen, hints.reference].filter(Boolean).map(f => f.name.toLowerCase());
  const last = ['.recovered.', '.repaired.', '.restored.'].map(w => w + end).find(e => !used.some(n => n.endsWith(e)));
  const suggestedName = chosen.name.replace(/(\.(recovered|repaired|restored))?\.\w+$/i, '') + last;
  try {
    const handle = await showSaveFilePicker({ id: 'result', startIn: 'videos', suggestedName, excludeAcceptAllOption: true, types: [{ accept: { 'application/x-uncorrupt': [last] } }] });
    return { handle, name: `recovered.${end}` };
  } catch (e) { return e.name === 'AbortError' ? undefined : null; }
}

async function go() {
  if (!chosen || busy() || go.asking) return;
  notice('');
  const hints = readHints(), file = chosen;
  if (!hints) return;
  go.asking = true;
  $('options').disabled = $('go').disabled = true;      // nothing may change behind the dialog
  let save, fine = false;
  try {
    save = direct() ? await place(hints) : null;
    if (save === undefined) return;
    // Choosing the broken file itself, or a disk that is gone
    if (!native && !await file.slice(0, 1).arrayBuffer().then(() => true, () => false)) notice(fill(T.unreadable, { name: file.name }));
    else fine = !run?.unsaved || confirm(T.unsaved);
  } finally {
    go.asking = false;
    if (!fine) { $('options').disabled = $('go').disabled = false; tidy({ save }); }
  }
  if (fine) start(file, hints, save);
}

// Choosing a place makes an empty file there. It goes away again if nothing was written to it.
async function tidy({ save, saved }) {
  for (let i = 0; save && !saved && i < 20; i++) {
    try { if (!(await save.handle.getFile()).size) await save.handle.remove(); return; } catch (e) { if (e.name === 'NotFoundError') return; }
    await new Promise(done => setTimeout(done, 250));      // a stopped engine may still hold it
  }
}

// ---------- a run ----------

function start(file, hints, save) {
  if (run) { run.urls.forEach(URL.revokeObjectURL); load(); }
  run = { file, hints, save, saved: false, state: 'running', stage: null, seen: new Set(), found: new Map(), questions: new Map(), urls: [], files: [], unsaved: false };
  for (const id of ['log', 'outcome', 'report', 'screen']) $(id).replaceChildren();
  $('dial').replaceChildren(...Object.entries(T.stages).map(([k, label]) => {
    const li = h('li', {}, label);
    li.dataset.stage = k;
    return li;
  }));
  $('run').hidden = false;
  clockwork();
  state('running', T.loading);
  if (save === null && direct()) say(T.noPlace);
  if (file.size > BIG) {
    say(fill(T.big, { size: bytes(file.size) }));
    const mine = run;
    if (!native && !save) navigator.storage?.estimate?.().then(({ quota, usage }) => {
      if (run === mine && quota - usage < file.size) say(fill(T.room, { free: bytes(quota - usage) }));
    }, () => {});
  }
  if (ready) begin();
}

function clockwork() {
  run.since = Date.now();
  clearInterval(run.timer);
  const mine = run;
  run.timer = setInterval(() => run === mine ? amount() : clearInterval(mine.timer), 1000);
}

// Everything on the page that depends on what the run is doing. text: the line below the bar, or the headline at the end.
function state(name, text) {
  run.state = document.body.dataset.state = name;
  const on = busy();
  $('options').disabled = $('go').hidden = on;
  $('go').disabled = dead;
  $('cancel').hidden = !on;
  $('hint').hidden = on;
  $('dial').hidden = $('progress').hidden = !on;
  $('status').textContent = on ? text : '';
  $('headline').textContent = on ? '' : text;
  document.title = `${text} – uncorrupt`;
  if (on) amount(); else clearInterval(run.timer);
}

function stop() {
  worker.postMessage({ type: 'cancel' });
  load();
  state('stopped', T.stopped[0]);
  $('outcome').replaceChildren(h('p', {}, run.saved ? T.stoppedSaved : T.stopped[1]));
  tidy(run);
  freeze();
  $('headline').focus();
}

// After a stop there is nobody left who could use an answer
const freeze = () => $('log').querySelectorAll('.card').forEach(c => c.remove());

function amount() {
  const parts = [clock((Date.now() - run.since) / 1000)];
  if (run.part != null) parts.unshift(fill(T.percent, { n: Math.floor(run.part * 100) }));
  $('amount').textContent = parts.join(', ');
}

function progress({ stage, done, total }) {
  if (run.state === 'done') again();    // an answer crossed the result: the engine makes it again
  run.part = total > 0 ? Math.min(1, done / total) : null;
  run.stage = stage;
  run.seen.add(stage);
  const text = T.doing[stage] ?? stage;
  if ($('status').textContent !== text) $('status').textContent = text;
  for (const li of $('dial').children) {
    const now = li.dataset.stage === stage;
    li.className = now ? run.part == null ? 'now unknown' : 'now' : run.seen.has(li.dataset.stage) ? 'past' : '';
    if (now) { li.setAttribute('aria-current', 'step'); li.style.setProperty('--part', `${(run.part ?? 0) * 100}%`); } else li.removeAttribute('aria-current');
  }
  amount();
}

const say = text => $('log').append(h('p', { className: 'say' }, text));
const note = m => say(m.text);

function found(m) {
  const sure = T.sure[m.sure] ? m.sure : 'unsure', NS = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(NS, 'svg'), path = document.createElementNS(NS, 'path'), title = document.createElementNS(NS, 'title');
  svg.setAttribute('viewBox', '0 0 26 26');
  svg.setAttribute('role', 'img');
  title.textContent = T.sure[sure];
  path.setAttribute('d', MARKS[sure]);
  path.setAttribute('fill', 'currentColor');
  path.setAttribute('fill-rule', 'evenodd');
  svg.append(title, path);
  const row = h('div', { className: 'found' }, svg, h('b', {}, T.keys[m.key] ?? m.key), h('p', {}, m.text));
  row.dataset.key = m.key;
  row.dataset.sure = sure;
  const old = run.found.get(m.key);
  old ? old.replaceWith(row) : $('log').append(row);
  run.found.set(m.key, row);
}

function preview(m) {
  if (!$('screen').querySelector('video')) $('screen').replaceChildren(canvas(m, m.label));
}

// ---------- questions ----------

function question(q) {
  const old = run.questions.get(q.id);
  const options = q.options ?? [];
  const entry = { q, card: h('section', { className: 'card', tabIndex: -1 }), used: q.suggested };
  const { card } = entry;
  card.dataset.topic = q.topic;
  card.setAttribute('aria-labelledby', `q-${q.id}`);
  card.append(h('h3', { id: `q-${q.id}` }, q.text));
  if (q.why) card.append(h('small', {}, q.why));
  const buttons = options.map(o => option(entry, o));
  if (q.kind === 'number') {
    const input = h('input', { type: 'number', step: 'any', min: 0, value: options.length ? '' : q.suggested ?? '' });
    input.setAttribute('aria-label', T.yourNumber);
    buttons.push(h('form', { className: 'number', onsubmit: e => { e.preventDefault(); if (input.value) answer(entry, Number(input.value)); } }, input, h('button', { textContent: T.use })));
  }
  card.append(h('div', { className: 'options' }, ...buttons, h('button', { type: 'button', textContent: T.dontKnow, onclick: () => answer(entry, null) })));
  old ? old.card.replaceWith(card) : $('log').append(card);
  run.questions.set(q.id, entry);
}

function option(entry, o) {
  const button = h('button', { type: 'button', onclick: () => answer(entry, o.value) }, o.label, o.detail ? h('small', {}, ` ${o.detail}`) : null, o.preview ? canvas(o.preview) : null);
  button.setAttribute('aria-pressed', o.value === entry.used);
  (entry.buttons ??= []).push([o.value, button]);
  if (!o.audio) return button;
  const audio = h('audio', { controls: true, src: url(new Blob([o.audio], { type: 'audio/wav' })), onplay: () => document.querySelectorAll('audio, video').forEach(a => a !== audio && a.pause()) });
  audio.setAttribute('aria-label', o.label);
  if (native) audio.controlsList = 'nodownload';
  return h('div', { className: 'option' }, audio, button);
}

function url(blob) {
  const u = URL.createObjectURL(blob);
  run.urls.push(u);
  return u;
}

function answer(entry, value) {
  const { q } = entry, before = entry.used;
  entry.used = value ?? q.suggested;
  worker.postMessage({ type: 'answer', id: q.id, value });
  for (const [v, button] of entry.buttons ?? []) button.setAttribute('aria-pressed', v === entry.used);
  if (entry.used !== before && run.state === 'done') again();
}

// An answer after the result: the old files no longer hold
function again() {
  run.files = [];       // a player that is still loading one of them must not report any more
  run.unsaved = false;
  $('outcome').replaceChildren();
  $('report').replaceChildren();
  $('screen').querySelector('video')?.remove();
  clockwork();
  state('running', T.doing.write);
}

// ---------- the end ----------

function result(m) {
  const [headline, text] = T.status[m.status];
  run.files = m.files ?? [];
  run.saved ||= run.files.some(f => f.saved);
  run.unsaved = !native && run.files.some(f => !f.saved);
  tidy(run);
  state('done', headline);
  $('outcome').replaceChildren(h('p', {}, T.missing[m.missing] ?? text), ...native ? stored(run.files) : run.files.map(download));
  $('outcome').querySelector('button')?.classList.add('main');
  play();
  if (run.save && !run.saved && run.files.some(f => f.name === run.save.name)) $('outcome').firstChild.after(h('p', {}, T.noPlace));
  if (m.report != null) $('report').replaceChildren(details(T.report, typeof m.report === 'string' ? m.report : JSON.stringify(m.report, null, 2)));
  if (!document.activeElement.closest('.card')) $('headline').focus({ preventScroll: true });
}

function download(f) {
  if (f.saved) return h('p', { className: 'saved' }, fill(T.saved, { name: f.name, size: bytes(f.size) }));
  return h('button', {
    type: 'button',
    textContent: `${fill(T.download, { name: f.name })} (${bytes(f.size)})`,
    onclick: () => { h('a', { href: url(f.file), download: f.name }).click(); run.unsaved = false; }
  });
}

// In the window program the files are on the disk already
function stored(files) {
  if (!files.length) return [];
  const button = (label, what, f) => h('button', { type: 'button', textContent: label, onclick: () => native.show(what, f.file) });
  return [h('p', {}, fill(T.stored, { folder: files[0].file.folder, list: files.map(f => `${f.name} (${bytes(f.size)})`).join(', ') })),
    h('div', { className: 'buttons' }, button(T.openFolder, 'folder', files[0]),
      ...files.filter(f => /^(video|audio)/.test(f.mime)).map(f => button(fill(T.playFile, { name: f.name }), 'play', f)))];
}

// Whether a browser plays a file is only known after trying it
function play() {
  const film = run.files.find(f => f.mime.startsWith('video/')), sound = run.files.find(f => f.mime.startsWith('audio/'));
  const f = film ?? sound;
  if (!f) return;
  const mine = run.files;
  const player = h(film ? 'video' : 'audio', { controls: true, preload: 'metadata', src: f.file.url ?? url(f.file) });
  if (native) player.controlsList = 'nodownload';
  player.setAttribute('aria-label', f.name);
  const no = () => { if (run?.files === mine) $('outcome').append(h('p', { className: 'playnote' }, T.noPlay)); };
  player.onerror = no;
  player.onloadedmetadata = () => {
    if (run?.files !== mine) return;
    if (film && !player.videoWidth) no();
    else if (film) $('screen').replaceChildren(player);
    else $('outcome').append(player);
  };
}

function details(title, text, open) {
  const copy = h('button', {
    type: 'button', textContent: T.copy,
    onclick: () => navigator.clipboard.writeText(text).then(() => copy.textContent = T.copied, () => copy.textContent = T.copyFailed)
  });
  return h('details', { open: !!open }, h('summary', {}, title), h('pre', { tabIndex: 0 }, text), copy);
}

function error(m) {
  state('failed', T.failed[0]);
  tidy(run);
  $('outcome').replaceChildren(h('p', {}, m.text), h('p', {}, T.failed[1]));
  $('report').replaceChildren(details(T.detail, [m.detail, navigator.userAgent, `${bytes(run.file.size)}, hints ${JSON.stringify(run.hints)}`].filter(Boolean).join('\n'), true));
  freeze();
  if (!dead) load();
  $('headline').focus({ preventScroll: true });
}

// ---------- page ----------

for (const e of document.querySelectorAll('[data-t]')) e.textContent = T[e.dataset.t];
$('want').append(...Object.entries(T.wants).map(([v, label]) => new Option(label, v)));
$('container').append(new Option(T.sameKind, ''), ...Object.entries(T.kinds).map(([v, label]) => new Option(label, v)));
$('codec').append(new Option(T.auto, ''));
for (const [id, values] of Object.entries({
  sizes: ['3840x2160', '1920x1080', '1280x720', '720x576', '720x480', '640x480'],
  speeds: ['23.976', '24', '25', '29.97', '30', '50', '59.94', '60', '120'], amounts: ['1', '2', '3', '4'], counts: ['1', '2', '6'], rates: ['48000', '44100', '32000', '16000', '8000']
})) $(id).append(...values.map(v => new Option('', v)));
for (const id of ['size', 'fps', 'tracks', 'channels', 'rate', 'set']) $(id).placeholder = T.auto;
for (const [id, tip] of Object.entries(T.tips)) $(id).parentElement.title = $(id).ariaDescription = tip;
$('go').textContent = direct() ? T.goSave : T.go;
$('hint').textContent = direct() ? T.newNameOnly : '';
$('log').setAttribute('aria-label', T.log);
$('boot').remove();
$('main').hidden = false;
document.body.dataset.state = 'idle';

$('hints').onsubmit = e => { e.preventDefault(); go(); };
$('hints').onchange = () => { if (document.querySelector('[aria-invalid]')) notice(''); };
$('cancel').onclick = stop;
$('choose').onclick = () => $('file').click();
$('file').onchange = () => {
  const file = $('file').files[0];
  $('file').value = '';
  if (file) open(file);
};

const carriesFile = e => e.dataTransfer?.types.includes('Files');
addEventListener('dragover', e => {
  if (!carriesFile(e)) return;
  e.preventDefault();
  document.body.classList.add('drag');
});
addEventListener('dragleave', e => { if (!e.relatedTarget) document.body.classList.remove('drag'); });
addEventListener('drop', e => {
  if (!carriesFile(e)) return;
  e.preventDefault();
  document.body.classList.remove('drag');
  const folder = e.dataTransfer.items[0]?.webkitGetAsEntry?.()?.isDirectory;
  const files = e.dataTransfer.files;
  if (folder) notice(T.folder); else if (files.length) open(files[0], files.length);
});
addEventListener('beforeunload', e => { if (busy() || run?.unsaved) e.preventDefault(); });

if (mock !== null) {
  $('demo').textContent = fill(T.demo, { name: mock });
  $('demo').hidden = false;
}
if (!globalThis.WebAssembly || !globalThis.Worker || !Blob.prototype.stream) {
  dead = true;
  notice(T.unsupported);
} else {
  load();
  native?.listen({
    open,                 // a file from the command line
    missing: name => notice(fill(T.unreadable, { name })),
    noFolder: () => {
      load();
      state('stopped', T.stopped[0]);
      $('run').hidden = true;
      notice(T.noFolder);
    }
  });
}
