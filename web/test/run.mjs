// Runs every mock story in headless Chrome or Edge and checks the essential states. No packages needed, Node 22 or later.
//   node web/test/run.mjs [--shots folder]
// The browser is searched in the usual places, or taken from the variable BROWSER.
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { extname, join, normalize } from 'node:path';

const web = join(import.meta.dirname, '..');
const at = process.argv.indexOf('--shots');
const shots = at > 0 ? process.argv[at + 1] : null;
if (shots) mkdirSync(shots, { recursive: true });
const browser = [process.env.BROWSER, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find(p => p && existsSync(p));
if (!browser) throw Error('no Chrome or Edge found, set BROWSER');

const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml', '.webm': 'video/webm', '.wasm': 'application/wasm' };
const server = createServer((q, a) => {
  const path = join(web, normalize(new URL(q.url, 'http://x').pathname).replace(/[\\/]$/, '/index.html'));
  if (!path.startsWith(web) || !existsSync(path)) return a.writeHead(404).end();
  a.writeHead(200, { 'content-type': types[extname(path)] ?? 'application/octet-stream' }).end(readFileSync(path));
}).listen(0, '127.0.0.1');
await new Promise(done => server.once('listening', done));
const base = `http://127.0.0.1:${server.address().port}/`;

const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-web-'));
const wedding = join(temp, 'wedding &amp; party.mp4'), empty = join(temp, 'empty.mov'), unnamed = join(temp, 'recording.rsv');
writeFileSync(wedding, Buffer.alloc(300000, 7));
writeFileSync(empty, '');
writeFileSync(unnamed, 'x');
const chrome = spawn(browser, ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${join(temp, 'profile')}`, '--no-first-run', '--do-not-de-elevate', '--autoplay-policy=no-user-gesture-required', 'about:blank']);
const address = await new Promise((done, fail) => {
  let text = '';
  chrome.stderr.on('data', d => { const m = /ws:\/\/\S+/.exec(text += d); if (m) done(m[0]); });
  chrome.on('exit', () => fail(Error('browser ended: ' + text)));
});
const socket = new WebSocket(address);
await new Promise(done => { socket.onopen = done; });
let count = 0;
const open = new Map(), problems = [];
socket.onmessage = ({ data }) => {
  const m = JSON.parse(data);
  if (m.id) { const [done, fail] = open.get(m.id); open.delete(m.id); m.error ? fail(Error(m.error.message)) : done(m.result); }
  if (m.method === 'Runtime.exceptionThrown') problems.push(m.params.exceptionDetails.exception?.description ?? m.params.exceptionDetails.text);
  if (m.method === 'Log.entryAdded' && m.params.entry.level === 'error') problems.push(`${m.params.entry.text} ${m.params.entry.url ?? ''}`);
  if (m.method === 'Network.requestWillBeSent' && !/^(blob|data):/.test(m.params.request.url) && !m.params.request.url.startsWith(base)) problems.push('foreign request ' + m.params.request.url);
  if (m.method === 'Page.javascriptDialogOpening') cdp('Page.handleJavaScriptDialog', { accept: true });
};
let sessionId;
const cdp = (method, params = {}) => new Promise((done, fail) => {
  open.set(++count, [done, fail]);
  socket.send(JSON.stringify({ id: count, method, params, sessionId }));
});
const { targetId } = await cdp('Target.createTarget', { url: 'about:blank' });
sessionId = (await cdp('Target.attachToTarget', { targetId, flatten: true })).sessionId;
for (const d of ['Page', 'Runtime', 'Log', 'Network', 'DOM']) await cdp(d + '.enable');
// The real save dialog is in saving.mjs. Here the page saves at the end, as in Firefox and Safari.
await cdp('Page.addScriptToEvaluateOnNewDocument', { source: 'delete Window.prototype.showSaveFilePicker; delete globalThis.showSaveFilePicker' });

const js = async expression => {
  const r = await cdp('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true });
  if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
  return r.result.value;
};
const pause = ms => new Promise(done => setTimeout(done, ms));
async function until(expression, what = expression) {
  for (let i = 0; i < 200; i++) { if (await js(`!!(${expression})`)) return; await pause(50); }
  throw Error('waited in vain: ' + what);
}
let fails = 0;
const check = (ok, what) => { console.log(ok ? '  ok   ' : '  FAIL ', what); if (!ok) fails++; };
const text = selector => js(`document.querySelector(${JSON.stringify(selector)})?.innerText ?? ''`);
const click = selector => js(`document.querySelector(${JSON.stringify(selector)}).click()`);
async function look(width, dark, height = 900) {
  await cdp('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: width < 600 });
  await cdp('Emulation.setEmulatedMedia', { features: [{ name: 'prefers-color-scheme', value: dark ? 'dark' : 'light' }] });
}
async function visit(query) {
  await cdp('Page.navigate', { url: base + query });
  await until(`document.readyState === 'complete' && !document.getElementById('boot')`, 'page ' + query);
}
async function give(path, go = true) {
  const { root } = await cdp('DOM.getDocument');
  const { nodeId } = await cdp('DOM.querySelector', { nodeId: root.nodeId, selector: '#file' });
  await cdp('DOM.setFileInputFiles', { nodeId, files: [path] });
  await until(`!document.getElementById('notice').hidden || document.getElementById('name').textContent.startsWith(${JSON.stringify(path.split(/[\\/]/).pop())})`);
  if (go) await click('#go');
}
const codes = { Escape: 27, Tab: 9, Enter: 13, ' ': 32, ArrowDown: 40, ArrowUp: 38 };
async function key(name, modifiers = 0) {
  const p = { key: name, code: name === ' ' ? 'Space' : name, windowsVirtualKeyCode: codes[name], modifiers };
  await cdp('Input.dispatchKeyEvent', { ...p, type: 'keyDown', text: name === 'Enter' ? '\r' : name === ' ' ? ' ' : undefined });
  await cdp('Input.dispatchKeyEvent', { ...p, type: 'keyUp' });
}
async function tabTo(expression) {
  for (let i = 0; i < 60; i++) { if (await js(`(e => ${expression})(document.activeElement)`)) return true; await key('Tab'); }
  return false;
}
async function shot(name) {
  if (!shots) return;
  await pause(250);
  const { data } = await cdp('Page.captureScreenshot', { format: 'png' });
  writeFileSync(join(shots, name + '.png'), Buffer.from(data, 'base64'));
}
// Every width and both themes: nothing may stick out sideways
async function sizes(name) {
  for (const width of [380, 768, 1400]) for (const dark of [false, true]) {
    await look(width, dark);
    const over = await js(`document.documentElement.scrollWidth - innerWidth`);
    if (over > 0) check(false, `${name} is ${over} px too wide at ${width}`);
    if (width !== 768) {
      await js('scrollTo(0, 0)');
      await shot(`${name}-${width}-${dark ? 'dark' : 'light'}`);
      const rest = await js(`document.documentElement.scrollHeight - innerHeight`);
      if (rest > 200 && shots) { await js('scrollTo(0, 1e6)'); await shot(`${name}-${width}-${dark ? 'dark' : 'light'}-end`); }
    }
  }
  await look(1400, false);
  await js('scrollTo(0, 0)');
}
const done = `/done|failed/.test(document.body.dataset.state)`;
const set = (id, value) => js(`(e => { e.value = ${JSON.stringify(value)}; e.dispatchEvent(new Event('change', { bubbles: true })); })(document.getElementById('${id}'))`);

const tests = {
  async start() {
    await visit('?mock=clean&speed=20');
    check(await js(`document.querySelectorAll('[data-t]:empty').length`) === 0, 'all texts are filled in');
    check(await js(`document.getElementById('go').disabled`), 'nothing to start without a file');
    check(await js(`document.documentElement.scrollHeight <= innerHeight && [...document.querySelectorAll('.fields label')].every(e => e.checkVisibility())`), 'everything is visible at once');
    check(await js(`[...document.querySelectorAll('img, svg')].every(e => e.getBoundingClientRect().width <= 32)`), 'no picture larger than an icon');
    await sizes('start');
    await give(empty);
    check(/is empty/.test(await text('#notice')) && await js(`document.getElementById('go').disabled`), 'an empty file is explained');
    await give(wedding, false);
    await sizes('chosen');
    for (const [id, wrong] of [['size', '1920'], ['fps', 'fast'], ['tracks', '2.5'], ['channels', '1.5'], ['set', 'nonsense']]) {
      await set(id, wrong);
      await click('#go');
      check((await text('#notice')).includes(wrong) && await js(`document.activeElement.id`) === id && await js(`document.body.dataset.state`) === 'idle', `${id}: ${wrong} is refused`);
      await set(id, '');
    }
    await js(`Worker.prototype.postMessage = (old => function (m, ...a) { if (m.type === 'start') window.sent = m.hints; return old.call(this, m, ...a); })(Worker.prototype.postMessage)`);
    for (const [id, v] of Object.entries({ want: 'videoOnly', size: '1920 × 1080', fps: '29,97', tracks: '3', channels: '2', rate: '48000', set: 'init_qp=23, a=-1' })) await set(id, v);
    await click('#go');
    await until(`window.sent`);
    check(await js(`JSON.stringify(sent)`) === '{"videoOnly":true,"width":1920,"height":1080,"fps":29.97,"tracks":3,"channels":2,"rate":48000,"set":{"init_qp":23,"a":-1}}', 'the options reach the engine: ' + await js(`JSON.stringify(sent)`));
  },
  async kind() {
    await visit('?mock=clean&speed=20');
    await give(unnamed);
    check(/recording.rsv does not say/.test(await text('#notice')) && await js(`document.activeElement.id`) === 'container', 'an unknown kind is asked for');
    await sizes('kind');
    await set('container', 'mov');
    await click('#go');
    await until(done);
    check(await js(`document.getElementById('container').value`) === 'mov', 'and kept for another try');
  },
  async clean() {
    await visit('?mock=clean&speed=2');
    await give(wedding);
    await until(`document.querySelector('#dial .unknown')`);
    check(!/%/.test(await text('#amount')), 'no percentage for an unknown total');
    await until(`document.querySelector('#screen canvas')`);
    check(await js(`document.getElementById('options').disabled && document.getElementById('cancel').checkVisibility() && !document.getElementById('go').checkVisibility()`), 'only stopping is possible');
    await sizes('running');
    await visit('?mock=clean&speed=20');
    await give(wedding);
    await until(`document.querySelector('#screen video')`, 'player');
    check(await text('#headline') === 'Your recording is back', 'headline');
    check(await js(`document.activeElement.id`) === 'headline', 'focus is on the headline');
    check(await js(`document.querySelectorAll('.found svg title').length === document.querySelectorAll('.found').length`), 'certainty in words and shape');
    check(await js(`document.querySelector('#screen video').getBoundingClientRect().width <= 200`), 'the player is small');
    { const over = await js(`document.documentElement.scrollHeight - innerHeight`), high = await js('innerHeight'); check(over <= 0, `the result needs no scrolling (${over} of ${high})`); }
    await cdp('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: temp });
    await click('#outcome button');
    const saved = join(temp, 'recovered.webm');
    for (let i = 0; i < 100 && !existsSync(saved); i++) await pause(50);
    check(existsSync(saved) && readFileSync(saved).equals(readFileSync(join(web, 'test', 'sample.webm'))), 'the saved file is complete');
    await sizes('clean');
    await click('#report summary');
    check(/"fps": 29.97/.test(await text('#report pre')), 'report');
    await click('#go');
    await until(`document.body.dataset.state === 'running'`, 'the same file again');
    await until(done);
  },
  async questions() {
    await visit('?mock=questions&speed=20');
    await give(wedding);
    await until(`document.querySelector('[data-topic=colour]')`);
    check(await js(`[...document.querySelectorAll('.options canvas')].every(e => e.getBoundingClientRect().width <= 150)`), 'the pictures to compare are small');
    await sizes('colour');
    await js(`document.querySelector('.card').focus()`);
    // from here on with the keyboard only
    check(await tabTo(`e.innerText.startsWith('Picture C')`), 'a picture can be reached');
    await key('Enter');
    check(await js(`document.querySelector('[data-topic=colour] [aria-pressed=true]').innerText.startsWith('Picture C')`), 'the choice is marked');
    await until(`document.querySelector('[data-topic=channels]')`);
    check(await js(`document.querySelectorAll('[data-topic=channels] audio').length`) === 2, 'two sounds to listen to');
    await until(done);
    await until(`document.querySelector('.playnote')`);
    check(/cannot show this kind/.test(await text('#outcome')), 'a file the browser cannot play is explained');
    await sizes('questions');
    await js(`document.querySelector('[data-topic=channels]').focus()`);
    check(await tabTo(`e.innerText?.startsWith('Mono')`), 'the other sound can be reached');
    await key(' ');
    check(!await js(`!!document.querySelector('#outcome button')`), 'the old files are gone while it is redone');
    await until(done);
    check(await js(`document.querySelector('[data-topic=channels] [aria-pressed=true]').innerText.startsWith('Mono')`), 'the new choice is marked');
  },
  async tracks() {
    await visit('?mock=tracks&speed=20');
    await give(wedding);
    await until(done);
    check(/"more_audio"/.test(await js(`document.querySelector('#report pre').textContent`)), 'a second sound track is in the report');
    await sizes('tracks');
    await click('[data-topic=tracks] .options button');
    await until(`document.body.dataset.state === 'running'`);
    await until(done);
    check(/in 1 track/.test(await text('[data-key=sound]')) && !/more_audio/.test(await js(`document.querySelector('#report pre').textContent`)), 'the answer about the tracks is used');
  },
  async nosound() {
    await visit('?mock=nosound&speed=20');
    await give(wedding);
    await until(done);
    check(await text('#headline') === 'I got part of it back', 'headline');
    check(await js(`document.querySelector('[data-key=sound]').dataset.sure`) === 'unsure', 'the sound is marked as uncertain');
    await sizes('nosound');
    await js(`(f => { f.querySelector('input').value = '50'; f.requestSubmit(); })(document.querySelector('[data-topic=fps] form'))`);
    await until(done);
    check(/"fps": 50/.test(await js(`document.querySelector('#report pre').textContent`)), 'a typed number is used');
  },
  async identified() {
    await visit('?mock=identified&speed=20');
    await give(wedding);
    await until(done);
    check(/could not recover/.test(await text('#headline')) && !/Save/.test(await text('#outcome')), 'headline, and no file');
    await sizes('identified');
  },
  async nothing() {
    await visit('?mock=nothing&speed=20');
    await give(wedding);
    await until(done);
    check(/no video or sound/.test(await text('#headline')), 'headline');
    await sizes('nothing');
  },
  async error() {
    await visit('?mock=error&speed=20');
    await give(wedding);
    await until(done);
    check(/0x7f31c0/.test(await text('#report pre')), 'details for a bug report');
    await sizes('error');
    await click('#go');
    await until(`document.body.dataset.state === 'running'`, 'another try is possible');
  },
  async interruptions() {
    await visit('?mock=clean&speed=1');
    await give(wedding);
    await until(`document.querySelector('.found')`);
    await cdp('DOM.getDocument').then(({ root }) => cdp('DOM.querySelector', { nodeId: root.nodeId, selector: '#file' })).then(({ nodeId }) => cdp('DOM.setFileInputFiles', { nodeId, files: [unnamed] }));
    await until(`!document.getElementById('notice').hidden`);
    check(/stop the current/.test(await text('#notice')) && /wedding/.test(await text('#name')), 'a second file has to wait');
    await click('#cancel');
    check(await text('#headline') === 'Stopped', 'stopped');
    const before = await text('#log');
    await pause(700);
    check(before === await text('#log'), 'nothing arrives after the stop');
    await give(unnamed, false);
    check(/recording.rsv/.test(await text('#name')), 'now the second file is taken');
  },
  async keyboard() {
    await visit('?mock=clean&speed=20');
    const seen = [];
    for (let i = 0; i < 10; i++) { await key('Tab'); seen.push(await js(`document.activeElement.id || document.activeElement.tagName`)); }
    check(seen.join() === 'choose,want,container,codec,size,fps,tracks,channels,rate,set', 'order: ' + seen.join(', '));
  },
  async noEngine() {
    const known = problems.length;
    if (existsSync(join(web, 'engine.js'))) return console.log('  skipped, there is an engine');
    await visit('');
    await until(`!document.getElementById('notice').hidden`);
    check(/could not be loaded/.test(await text('#notice')), 'a missing engine is explained');
    problems.length = known;   // the 404 is meant
  }
};

try {
  for (const [name, test] of Object.entries(tests)) {
    console.log(name);
    await look(1400, false);
    try { await test(); } catch (e) { check(false, e.message); }
  }
  check(problems.length === 0, `no script errors, blocked content or foreign requests${problems.map(p => '\n        ' + p).join('')}`);
} finally {
  await cdp('Browser.close').catch(() => {});
  server.close();
  if (chrome.exitCode === null) await new Promise(done => chrome.once('exit', done));
  await pause(500);
  try { rmSync(temp, { recursive: true, force: true, maxRetries: 5 }); } catch { /* the browser may still hold it */ }
}
console.log(fails ? `${fails} failed` : 'all passed');
process.exit(fails ? 1 : 0);
