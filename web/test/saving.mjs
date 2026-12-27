// The real "Save as" dialog of Chrome or Edge, worked by desktop.py on a desktop that nobody sees. Windows only, nobody has to do or watch anything.
//   node web/test/saving.mjs [--site DIR] [--big FILE] [CASE...]
// Needs what engine.mjs needs. --big recovers one large file and tells the time.
import { execFile, execFileSync, spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, extname, join, normalize, resolve } from 'node:path';
import { createInterface } from 'node:readline';
import { broken, prepare } from './files.mjs';

const root = resolve(import.meta.dirname, '../..'), args = process.argv.slice(2);
const value = (name, other) => { const i = args.indexOf(name); return i < 0 ? other : resolve(args.splice(i, 2)[1]); };
const site = value('--site', join(root, 'build_web/site')), big = value('--big'), native = join(root, 'build_cli/core/cli/uncorrupt.exe');
const python = process.env.PYTHON ?? join(root, '.venv/Scripts/python.exe');
const browser = [process.env.BROWSER, 'C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe'].find(p => p && existsSync(p));
for (const p of [browser, native, python, join(site, 'engine.wasm')]) if (!p || !existsSync(p)) throw Error(`missing: ${p ?? 'browser'}`);

const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml', '.wasm': 'application/wasm' };
const server = createServer((q, a) => {
  const path = join(site, normalize(new URL(q.url, 'http://x').pathname).replace(/[\\/]$/, '/index.html'));
  if (!path.startsWith(site) || !existsSync(path)) return a.writeHead(404).end();
  a.writeHead(200, { 'content-type': types[extname(path)] ?? 'application/octet-stream' }).end(readFileSync(path));
}).listen(0, '127.0.0.1');
await new Promise(done => server.once('listening', done));

// Browsers refuse to save below AppData, where the temporary folder is. So the places are in out/.
mkdirSync(join(root, 'out'), { recursive: true });
const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-saving-')), disk = mkdtempSync(join(root, 'out', 'saving-')), profile = join(temp, 'profile');
const pause = ms => new Promise(done => setTimeout(done, ms));
const helper = spawn(python, [join(import.meta.dirname, 'desktop.py'), browser, '--remote-debugging-port=0', `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--do-not-de-elevate', '--disable-sync', 'about:blank'], { stdio: ['pipe', 'pipe', 'inherit'] });
const answers = createInterface({ input: helper.stdout })[Symbol.asyncIterator]();
const heard = async () => { const { value, done } = await answers.next(); if (done) throw Error('desktop.py ended'); return JSON.parse(value); };
const outside = async (...a) => { helper.stdin.write(JSON.stringify(a) + '\n'); const r = await heard(); if (r.error) throw Error(`${a.join(' ')}: ${r.error}`); return r.ok; };
const { pid } = await heard();
let port;
for (let i = 0; i < 300 && !port?.[1]; i++) { await pause(50); try { port = readFileSync(join(profile, 'DevToolsActivePort'), 'utf8').split('\n'); } catch { /* not yet */ } }
const socket = new WebSocket(`ws://127.0.0.1:${port[0]}${port[1]}`), waiting = new Map(), problems = [];
await new Promise(done => { socket.onopen = done; });
let count = 0;
const send = (method, params = {}, sessionId) => new Promise((done, fail) => { waiting.set(++count, [done, fail]); socket.send(JSON.stringify({ id: count, method, params, sessionId })); });
socket.onmessage = ({ data }) => {
  const m = JSON.parse(data);
  if (m.id) { const [done, fail] = waiting.get(m.id); waiting.delete(m.id); m.error ? fail(Error(m.error.message)) : done(m.result); }
  if (m.method === 'Page.javascriptDialogOpening') send('Page.handleJavaScriptDialog', { accept: true }, m.sessionId);
  if (m.method === 'Runtime.exceptionThrown') problems.push(m.params.exceptionDetails.exception?.description ?? m.params.exceptionDetails.text);
};

const run = (program, a) => new Promise(done => execFile(program, a, { encoding: 'utf8' }, (error, out, err) => done({ code: error?.code ?? 0, out: (out + err).trim() })));
async function reference(file, options = []) {
  const dir = mkdtempSync(join(temp, 'native-'));
  await run(native, [file, '-o', dir, ...options]);
  return join(dir, readdirSync(dir).find(f => f.startsWith('recovered')));
}

async function tab() {
  const { targetId } = await send('Target.createTarget', { url: 'about:blank' }), { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
  const cdp = (method, params) => send(method, params, sessionId);
  await cdp('Runtime.enable');
  await cdp('Page.enable');
  await cdp('Page.navigate', { url: `http://127.0.0.1:${server.address().port}/` });
  const t = {
    async js(expression) {
      const r = await cdp('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true });
      if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
      return r.result.value;
    },
    async until(expression, seconds = 40) {
      for (const end = Date.now() + seconds * 1000; Date.now() < end; await pause(50)) if (await t.js(`!!(${expression})`)) return;
      throw Error(`waited in vain: ${expression}\n${await t.js('document.body.innerText')}`);
    },
    text: selector => t.js(`document.querySelector(${JSON.stringify(selector)})?.innerText ?? ''`),
    state: name => t.until(`document.body.dataset.state === '${name}'`),
    done: (seconds = 40) => t.until(`/done|failed/.test(document.body.dataset.state)`, seconds),
    async give(file, kind) {
      const { root } = await cdp('DOM.getDocument'), { nodeId } = await cdp('DOM.querySelector', { nodeId: root.nodeId, selector: '#file' });
      await cdp('DOM.setFileInputFiles', { nodeId, files: [file] });
      await t.until(`document.getElementById('name').textContent.startsWith(${JSON.stringify(basename(file))})`);
      if (kind) await t.js(`document.getElementById('container').value = '${kind}'`);
    },
    go: async () => { await t.js(`document.getElementById('go').click()`); return outside('dialog'); },
    close: () => send('Target.closeTarget', { targetId })
  };
  await t.until(`document.readyState === 'complete' && document.getElementById('codec')?.length > 1`);
  return t;
}
const save = async path => { await outside('save', path); await outside('none'); };
const answer = (t, n) => t.js(`(b => { b.click(); return Number(b.innerText.match(/-?\\d+/)[0]); })([...document.querySelectorAll('[data-topic=contrast] .options button')][${n}])`);
const wait = async f => { for (let i = 0; i < 200; i++) { if (f()) return true; await pause(50); } return false; };

prepare('h264_payload', 'ask_contrast', 'hevc_payload', 'prores');
const cases = {
  // A new name, then the same file again after a late answer
  async newfile(t, dir, check, same) {
    const file = join(temp, 'Urlaub Ærø.mp4'), to = join(dir, 'Neu – 夏.mp4');
    copyFileSync(broken('ask_contrast'), file);
    await t.give(file);
    const { name } = await t.go();
    check(name === 'Urlaub Ærø.recovered.mp4', 'suggested: ' + name);
    await save(to);
    await t.done();
    await same(to, await reference(file));
    check(readdirSync(dir).join() === basename(to), 'and nothing else is left there');
    check((await t.text('#outcome')).includes('Saved: Neu – 夏.mp4') && !/Save recovered/.test(await t.text('#outcome')), 'the page says where');
    const late = await answer(t, 1);
    await t.state('running');
    await t.done();
    await same(to, await reference(file, ['--set', `init_qp=${late}`]));
  },
  // The dialog asks before it takes a file that is there
  async replace(t, dir, check, same) {
    const to = join(dir, 'old.mkv');
    writeFileSync(to, 'x'.repeat(5e6));
    await t.give(broken('h264_payload'), 'mkv');
    await t.go();
    await outside('save', to);
    check((await outside('question')).buttons.length === 2, 'asks whether to replace it');
    await outside('answer', 1);
    await pause(300);
    check(statSync(to).size === 5e6, 'no: it stays');
    await outside('save', to);
    await outside('answer', 0);
    await outside('none');
    await t.done();
    await same(to, await reference(broken('h264_payload')));
  },
  async back(t, dir, check, same) {
    await t.give(broken('h264_payload'), 'mkv');
    await t.go();
    await outside('cancel');
    await outside('none');
    await t.until(`!document.getElementById('go').disabled`);
    check(await t.js(`document.body.dataset.state`) === 'idle' && !readdirSync(dir).length, 'nothing starts');
    await t.go();
    await save(join(dir, 'without ending'));
    await t.done();
    check(readdirSync(dir).join() === 'without ending.recovered.mkv', 'the ending is added: ' + readdirSync(dir));
    await same(join(dir, 'without ending.recovered.mkv'), await reference(broken('h264_payload')));
  },
  async stop(t, dir, check) {
    await t.give(broken('hevc_payload'), 'mp4');
    await t.go();
    await save(join(dir, 'stopped.mp4'));
    await t.until(`document.querySelector('#dial .past')`);
    check(existsSync(join(dir, 'stopped.mp4')), 'the browser makes an empty file');
    await t.js(`document.getElementById('cancel').click()`);
    check(await wait(() => !readdirSync(dir).length), 'after a stop it is gone');
  },
  // ProRes does not fit into the MP4 that was asked for
  async otherkind(t, dir, check, same) {
    await send('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: temp });
    await t.give(broken('prores'), 'mp4');
    await t.go();
    await save(join(dir, 'prores.mp4'));
    await t.done();
    check(/because ProRes does not belong into an MP4/.test(await t.text('#log')), 'another kind is explained');
    check(await wait(() => !readdirSync(dir).length), 'the empty MP4 is gone');
    await t.js(`document.querySelector('#outcome button').click()`);
    await wait(() => existsSync(join(temp, 'recovered.mov')));
    await same(join(temp, 'recovered.mov'), await reference(broken('prores')));
  },
  // The browser empties a file that is picked. So the dialog must not list the broken one, whatever its name, unless somebody switches to "All Files"
  async hidden(t, dir, check, same) {
    for (const [given, kind, wanted] of [['clip.mp4', '', '.recovered.mp4'], ['clip.MP4', 'mkv', '.recovered.mkv'], ['clip.mov', '', '.recovered.mov'], ['clip.Recovered.MP4', '', '.repaired.mp4'], ['clip.repaired.mp4', '', '.recovered.mp4']]) {
      const file = join(dir, given);
      copyFileSync(broken('h264_payload'), file);
      await t.give(file, kind);
      const { name, lists } = await t.go(), only = lists[0].match(/\((.*)\)/)[1];
      check(name === 'clip' + wanted && only === '*' + wanted, `${given}: suggested ${name}, lists ${only}`);
      await outside('cancel');
      await outside('none');
      await t.until(`!document.getElementById('go').disabled`);
      rmSync(file);
    }
    // Its name without the ending, typed by hand
    const file = join(dir, 'clip.mp4');
    copyFileSync(broken('h264_payload'), file);
    await t.give(file);
    await t.go();
    await save(join(dir, 'clip'));
    await t.done();
    check(readFileSync(file).equals(readFileSync(broken('h264_payload'))), 'typed without ending: the broken file is unchanged');
    await same(join(dir, 'clip.recovered.mp4'), await reference(file));
  },
  // Its full name typed by hand (or picked under "All Files") and the question about replacing it confirmed: the page cannot prevent that, but must say what happened
  async itself(t, dir, check) {
    const file = join(dir, 'broken.mp4');
    copyFileSync(broken('h264_payload'), file);
    await t.give(file);
    check(/Never choose to replace it/.test(await t.text('#hint')), 'the page warns before');
    await t.go();
    await outside('save', file);
    check((await outside('question')).buttons.length === 2 && statSync(file).size > 0, 'Windows asks first, and nothing has happened yet');
    await outside('answer', 0);
    await outside('none');
    await t.until(`!document.getElementById('notice').hidden`);
    check(/cannot read broken.mp4/.test(await t.text('#notice')), await t.text('#notice'));
  },
  // Another program holds the place when the result is ready
  async locked(t, dir, check, same) {
    const to = join(dir, 'locked.mp4');
    await t.give(broken('hevc_payload'), 'mp4');
    await t.go();
    await save(to);
    await wait(() => existsSync(to));
    await outside('lock', to);
    await t.done();
    check(/could not write to the place/.test(await t.text('#outcome')) && /Save recovered.mp4/.test(await t.text('#outcome')), 'held from the start: the page says so and offers the file: ' + await t.text('#outcome') + await t.text('#report pre'));
    await outside('unlock');
    // and only once the writing has begun
    const late = join(dir, 'late.mp4');
    await t.go();
    await save(late);
    await wait(() => existsSync(late + '.crswap'));
    await outside('lock', late);
    await t.done();
    check(/could not write to the place/.test(await t.text('#outcome')) && /Save recovered.mp4/.test(await t.text('#outcome')), 'held at the end: ' + await t.text('#outcome'));
    check(readdirSync(dir).every(f => !statSync(join(dir, f)).size), 'nothing half finished is left: ' + readdirSync(dir));
    await send('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: temp });
    await t.js(`document.querySelector('#outcome button').click()`);
    await wait(() => existsSync(join(temp, 'recovered.mp4')));
    await same(join(temp, 'recovered.mp4'), await reference(broken('hevc_payload'), ['--container', 'mp4']));
    await outside('unlock');
  },
  async forbidden(t, dir, check, same) {
    const no = join(dir, 'no'), who = `${process.env.USERDOMAIN}\\${process.env.USERNAME}`;
    mkdirSync(no);
    execFileSync('icacls', [no, '/deny', `${who}:(WD,AD)`]);
    try {
      await t.give(broken('h264_payload'), 'mkv');
      await t.go();
      await outside('save', join(no, 'a.mkv'));
      const { title, buttons } = await outside('question');
      check(true, `the dialog refuses: ${title}, ${buttons}`);
      await outside('answer', buttons.length - 1);
      await pause(300);
      await save(join(dir, 'b.mkv'));
      await t.done();
      await same(join(dir, 'b.mkv'), await reference(broken('h264_payload')));
    } finally { execFileSync('icacls', [no, '/remove:d', who]); }
  }
};

async function large(t, dir, check, same) {
  await t.give(big);
  const to = join(dir, (await t.go()).name), began = Date.now();
  await save(to);
  await t.done(570);
  console.log(`${await t.text('#headline')}: ${statSync(big).size} bytes in, ${statSync(to).size} out, ${((Date.now() - began) / 1000).toFixed(0)} s`);
  await same(to, await reference(big));
}

let fails = 0;
try {
  for (const [name, f] of big ? [['big', large]] : (args.length ? args : Object.keys(cases)).map(n => [n, cases[n]])) {
    const began = Date.now(), dir = join(disk, name), lines = [];
    mkdirSync(dir);
    const check = (ok, what) => { lines.push(`${ok ? '  ok   ' : '  FAIL '} ${what}`); if (!ok) fails++; };
    const same = async (a, b) => { const r = await run(python, [join(import.meta.dirname, 'compare.py'), a, b]); check(!r.code, `${basename(a)} against the native program: ${r.out}`); };
    try { const t = await tab(); await f(t, dir, check, same); await t.close(); } catch (e) { check(false, e.message); }
    console.log(`${name}, ${((Date.now() - began) / 1000).toFixed(1)} s\n${lines.join('\n')}`);
  }
  for (const p of problems) { console.log('  FAIL ', p); fails++; }
} finally {
  await Promise.race([send('Browser.close').catch(() => {}), pause(3000)]);
  helper.stdin.end();
  server.close(); server.closeAllConnections();
  for (let i = 0; i < 100; i++) { try { process.kill(pid, 0); } catch { break; } await pause(100); if (i === 99) process.kill(pid); }
  for (const d of [temp, disk]) try { rmSync(d, { recursive: true, force: true, maxRetries: 5 }); } catch { console.log('left behind: ' + d); }
}
console.log(fails ? `${fails} failed` : 'all passed');
process.exit(fails ? 1 : 0);
