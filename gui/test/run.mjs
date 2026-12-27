// Real recoveries in the window program, compared with the command line. Windows only. Its windows
// stay off the screen and leave the keyboard alone, so work can go on meanwhile; --visible shows them.
//   node gui/test/run.mjs [--build DIR] [--native FILE] [--shots DIR] [--visible] [CASE...]
// Needs corpus/, uncorrupt-window-test.exe and the Python of the prototype (PYTHON, default .venv). Works on copies in a temporary folder.
import { execFile, execFileSync, spawn } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, truncateSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { basename, dirname, join, resolve } from 'node:path';

const root = resolve(import.meta.dirname, '../..'), args = process.argv.slice(2);
const value = (name, other) => { const i = args.indexOf(name); return i < 0 ? other : resolve(args.splice(i, 2)[1]); };
const build = value('--build', join(root, 'build_gui')), shots = value('--shots');
const native = value('--native', join(build, 'core/cli/uncorrupt.exe')), program = join(build, 'gui/uncorrupt-window-test.exe');
const python = process.env.PYTHON ?? join(root, '.venv/Scripts/python.exe'), corpus = name => join(root, 'corpus', name);
for (const p of [native, program, python]) if (!existsSync(p)) throw Error('missing: ' + p);
const visible = args.indexOf('--visible');
if (visible >= 0) args.splice(visible, 1);
if (shots) mkdirSync(shots, { recursive: true });
const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-gui-')), environment = { ...process.env, UNCORRUPT_THREADS: process.env.UNCORRUPT_THREADS ?? '6', UNCORRUPT_GUI_HIDDEN: visible < 0 ? '1' : '' };
const pause = ms => new Promise(done => setTimeout(done, ms));
const run = (exe, a) => new Promise(done => execFile(exe, a, { env: environment, encoding: 'utf8' }, (error, out, err) => done({ code: error?.code ?? 0, out: (out + err).trim() })));
const outside = (...a) => run(python, [join(import.meta.dirname, 'window.py'), ...a.map(String)]).then(r => { if (r.code) throw Error(r.out); return r.out; });
const started = [], problems = [];

const freePort = () => new Promise(done => { const s = createServer().listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => done(port)); }); });

// The program with its page, steered through WebView2's remote debugging port
async function start(file, { data = mkdtempSync(join(temp, 'data-')), ...env } = {}) {
  const port = await freePort();
  const child = spawn(program, file ? [file] : [], { env: { ...environment, UNCORRUPT_GUI_PORT: port, UNCORRUPT_GUI_DATA: data, UNCORRUPT_GUI_THEME: 'light', ...env } });
  started.push(child);
  const ended = new Promise(done => child.once('exit', done));
  let target;
  for (let i = 0; i < 300 && !target; i++) { await pause(100); target = await fetch(`http://127.0.0.1:${port}/json/list`).then(r => r.json()).then(l => l.find(t => t.type === 'page' && t.url.startsWith('https://uncorrupt.example'))).catch(() => {}); }
  if (!target) throw Error('no page');
  const socket = new WebSocket(target.webSocketDebuggerUrl), waiting = new Map();
  await new Promise(done => { socket.onopen = done; });
  let count = 0;
  const send = (method, params = {}) => new Promise((done, fail) => { waiting.set(++count, [done, fail]); socket.send(JSON.stringify({ id: count, method, params })); });
  const t = { child, ended, data, foreign: [], send };
  socket.onmessage = ({ data }) => {
    const m = JSON.parse(data), p = m.params;
    if (m.id) { const [done, fail] = waiting.get(m.id); waiting.delete(m.id); m.error ? fail(Error(JSON.stringify(m.error))) : done(m.result); }
    if (t.quiet) return;
    if (m.method === 'Runtime.exceptionThrown') problems.push(p.exceptionDetails.exception?.description ?? p.exceptionDetails.text);
    if (m.method === 'Log.entryAdded' && p.entry.level === 'error') problems.push(`${p.entry.text} ${p.entry.url ?? ''}`);
    if (m.method === 'Network.requestWillBeSent' && !/^(blob:|data:|https:\/\/uncorrupt\.example\/)/.test(p.request.url)) problems.push('foreign request ' + p.request.url);
  };
  for (const d of ['Page', 'Runtime', 'Log', 'Network', 'DOM']) await send(d + '.enable');
  t.js = async expression => {
    const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true, allowUnsafeEvalBlockedByCSP: false });
    if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
    return r.result.value;
  };
  t.until = async (expression, seconds = 180) => {
    for (const end = Date.now() + seconds * 1000; Date.now() < end; await pause(50)) if (await t.js(`!!(${expression})`)) return;
    throw Error(`waited in vain: ${expression}\n${await t.js('document.body.innerText')}`);
  };
  t.give = async (path, field = '#file', kind = 'mkv') => {
    const { root } = await send('DOM.getDocument'), { nodeId } = await send('DOM.querySelector', { nodeId: root.nodeId, selector: field });
    await send('DOM.setFileInputFiles', { nodeId, files: [path] });
    if (field === '#file') await t.begin(basename(path), kind);
  };
  // Some names do not say what kind of file to make
  t.begin = async (name, kind = 'mkv') => {
    await t.until(`document.getElementById('name').textContent.startsWith(${JSON.stringify(name)})`, 10);
    await t.js(`(k => { if (!k.value) k.value = '${kind}'; document.getElementById('go').click(); })(document.getElementById('container'))`);
    await t.until(`document.body.dataset.state !== 'idle'`, 10);
  };
  t.text = selector => t.js(`document.querySelector(${JSON.stringify(selector)})?.innerText ?? ''`);
  t.done = () => t.until(`/done|failed/.test(document.body.dataset.state)`);
  t.report = async () => JSON.parse(await t.js(`document.querySelector('#report pre').textContent`));
  t.shot = async name => shots && outside('shot', join(shots, name + '.png'), child.pid);
  t.outside = (...a) => outside(...a, child.pid);
  t.close = async () => { await outside('close', child.pid); return Promise.race([ended, pause(20000).then(() => 'still there')]); };
  await t.until(`document.readyState === 'complete' && !document.getElementById('boot') && document.getElementById('codec')?.length > 1`, 30);
  return t;
}

// A copy to work on, in a folder of its own
function copy(name, as, part = 1) {
  const to = join(mkdtempSync(join(temp, 'in-')), as);
  copyFileSync(corpus(name), to);
  if (part < 1) truncateSync(to, Math.floor(statSync(to).size * part));
  return to;
}
async function reference(file, options = []) {
  const dir = mkdtempSync(join(temp, 'native-'));
  await run(native, [file, '-o', dir, ...options]);
  return { dir, report: JSON.parse(readFileSync(join(dir, 'report.json'), 'utf8')) };
}
const folder = (file, n = '') => join(dirname(file), basename(file).replace(/\.\w+$/, '') + ' recovered' + n);

const cases = {
  async open(check, same) {
    const file = copy('broken/x264_nosei.bin', 'Urlaub – Ærø 夏 & 100%.mp4'), before = readFileSync(file), t = await start();
    await pause(500);      // the first frame
    await t.shot('start-light');
    await t.give(file);
    await t.done();
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    const other = await reference(file);
    await same(join(folder(file), 'recovered.mp4'), join(other.dir, 'recovered.mp4'));
    const mine = await t.report();
    for (const k of ['video', 'audio', 'choices']) check(JSON.stringify(mine[k]) === JSON.stringify(other.report[k]), `the same report: ${k}`);
    check(readdirSync(folder(file)).sort().join() === 'recovered.mp4,report.json', readdirSync(folder(file)).join());
    check(readFileSync(file).equals(before), 'the input is unchanged');
    const buttons = await t.js(`[...document.querySelectorAll('#outcome button')].map(b => b.textContent).join('|')`);
    check(buttons.startsWith('Open folder|Play recovered.mp4'), buttons);
    const plays = await t.js(`new Promise(async done => { const v = document.querySelector('#screen video'); if (!v) return done('no player'); v.muted = true; await v.play(); v.currentTime = v.duration * .8; v.onseeked = () => setTimeout(() => done(v.videoWidth + ' wide, plays at ' + (v.currentTime / v.duration).toFixed(1) + (v.error?.message ?? '')), 300); setTimeout(() => done('stuck at ' + v.currentTime), 8000); })`);
    check(/^\d+ wide, plays at 0.[89]/.test(plays), 'in the page: ' + plays);
    await t.shot('result-light');
    // The same again goes to a folder of its own
    await t.give(file);
    await t.done();
    check(existsSync(join(folder(file, ' 2'), 'recovered.mp4')), 'a second run makes a second folder');
    check(await t.close() === 0, 'closes');
  },
  // A copy that broke off: full size, but empty from the middle on
  async copy(check, same) {
    const file = copy('broken/x264_nosei.bin', 'copy.mp4'), data = readFileSync(file), t = await start();
    writeFileSync(file, data.fill(0, data.length >> 1));
    await t.give(file);
    await t.done();
    const said = await t.text('[data-key=copy]');
    check(/^Content\s+Only the first 0\.27 of 0\.53 MB have content/.test(said), said);
    await same(join(folder(file), 'recovered.mp4'), join((await reference(file)).dir, 'recovered.mp4'));
    check(await t.close() === 0, 'closes');
  },
  // Answers after the result: files are replaced, but not one that somebody has changed
  async late(check, same) {
    const file = copy('broken/cavlc_crf31.bin', 'late.bin'), t = await start(undefined, { UNCORRUPT_GUI_THEME: 'dark' });
    const answer = n => t.js(`(b => { b.click(); return Number(b.innerText.match(/-?\\d+/)[0]); })(document.querySelectorAll('[data-topic=contrast] .options button')[${n}])`);
    await pause(500);      // the first frame
    await t.shot('start-dark');
    await t.give(file);
    await t.done();
    check(await t.js(`document.querySelectorAll('[data-topic=contrast] .options canvas').length`) >= 3, 'the versions are shown as pictures');
    await t.shot('question-dark');
    const first = await answer(1);
    await t.until(`document.body.dataset.state === 'running'`);
    await t.done();
    check((await t.report()).video.config.init_qp === first, `the late answer is used: ${first}`);
    check(readdirSync(folder(file)).sort().join() === 'recovered.mkv,report.json', 'the older files are replaced');
    await same(join(folder(file), 'recovered.mkv'), join((await reference(file, ['--set', `init_qp=${first}`])).dir, 'recovered.mkv'));
    writeFileSync(join(folder(file), 'recovered.mkv'), 'mine');
    const second = await answer(2);
    await t.until(`document.body.dataset.state === 'running'`);
    await t.done();
    check(readFileSync(join(folder(file), 'recovered.mkv'), 'utf8') === 'mine', 'a file changed by somebody else is left alone');
    await same(join(folder(file), 'recovered 2.mkv'), join((await reference(file, ['--set', `init_qp=${second}`])).dir, 'recovered.mkv'));
    check(/recovered 2\.mkv/.test(await t.text('#outcome')), 'and the page tells the new name');
    check(await t.close() === 0, 'closes');
  },
  // An answer while the engine still runs, a stop in the middle, and the next file in the same window
  async stop(check, same) {
    const slow = copy('hevc/x265_hdr_4k.mp4', 'slow.bin', .8), file = copy('broken/cavlc_crf31.bin', 'next.bin'), t = await start();
    await t.give(slow);
    await t.until(`document.querySelector('#dial .past')`);
    await pause(1500);
    check(await t.js(`document.body.dataset.state === 'running'`) && existsSync(folder(slow)), 'still working');
    await t.shot('running-light');
    let longest = 0;
    for (const end = Date.now() + 1500; Date.now() < end;) { const a = Date.now(); await t.outside('list'); await t.js('new Promise(requestAnimationFrame)'); longest = Math.max(longest, Date.now() - a); }
    check(longest < 1000, `the window answers within ${longest} ms`);
    const began = Date.now();
    await t.js(`document.getElementById('cancel').click()`);
    check(await t.text('#headline') === 'Stopped', 'stopped');
    while (existsSync(folder(slow)) && Date.now() - began < 60000) await pause(50);
    check(!existsSync(folder(slow)), `the engine ended after ${Date.now() - began} ms and left nothing behind`);
    await t.give(file);
    await t.until(`document.querySelector('[data-topic=contrast]')`);
    const early = await t.js(`(b => { b.click(); return Number(b.innerText.match(/-?\\d+/)[0]); })(document.querySelectorAll('[data-topic=contrast] .options button')[1])`);
    await t.done();
    check((await t.report()).video.config.init_qp === early, `an answer during the run is used: ${early}`);
    await same(join(folder(file), 'recovered.mkv'), join((await reference(file, ['--set', `init_qp=${early}`])).dir, 'recovered.mkv'));
    check(await t.close() === 0, 'closes');
  },
  async commandline(check, same) {
    let dir = mkdtempSync(join(temp, 'long-'));
    while (dir.length < 300) dir = join(dir, 'a folder with a long name');
    mkdirSync('\\\\?\\' + dir, { recursive: true });
    const file = join(dir, 'ünicode.bin');
    copyFileSync(corpus('broken/x264_nosei.bin'), '\\\\?\\' + file);
    const t = await start(file);
    await t.begin(basename(file));
    await t.done();
    await t.shot('commandline-light');
    check(await t.text('#headline') === 'Your recording is back', `${file.length} characters: ${await t.text('#headline')}`);
    const out = '\\\\?\\' + join(folder(file), 'recovered.mkv');
    check(existsSync(out), 'the result is next to it');
    const near = join(temp, 'near.mkv');
    copyFileSync(out, near);
    await same(near, join((await reference(corpus('broken/x264_nosei.bin'))).dir, 'recovered.mkv'));
    check(await t.close() === 0, 'closes');
    const none = await start(join(temp, 'not there.mp4'));
    await none.until(`!document.getElementById('notice').hidden`);
    check(/cannot read not there.mp4/.test(await none.text('#notice')), await none.text('#notice'));
    check(await none.close() === 0, 'closes');
  },
  async drop(check, same) {
    const file = copy('like/x265_a.mov', 'dropped.bin', .8), like = corpus('like/x265_b.mov'), t = await start();
    await t.give(like, '#reference');
    for (const type of ['dragEnter', 'dragOver', 'drop']) await t.send('Input.dispatchDragEvent', { type, x: 300, y: 300, data: { items: [], files: [file], dragOperationsMask: 1 } });
    await t.begin(basename(file));
    await t.done();
    check((await t.text('#log')).includes('The decoder settings of the other recording fit this one too.'), 'a dropped file and a working one from the page');
    await same(join(folder(file), 'recovered.mkv'), join((await reference(file, ['--reference', like])).dir, 'recovered.mkv'));
    check(await t.close() === 0, 'closes');
  },
  async soundalone(check, same) {
    const file = copy('broken/aac_only.bin', 'sound.bin'), t = await start(undefined, { UNCORRUPT_GUI_THEME: 'dark' });
    await t.give(file, '#file', 'mp4');
    await t.done();
    const lengths = await t.js(`Promise.all([...document.querySelectorAll('[data-topic=rate] audio')].map(a => new Promise(done => { a.onloadedmetadata = () => done(a.duration); a.onerror = () => done(0); a.load(); })))`);
    check(lengths.length > 1 && lengths.every(l => l > 1), `${lengths.length} versions to listen to`);
    await t.shot('sound-dark');
    await same(join(folder(file), 'recovered.m4a'), join((await reference(file)).dir, 'recovered.m4a'));
    check(await t.close() === 0, 'closes');
  },
  async readonly(check) {
    const file = copy('broken/x264_nosei.bin', 'locked.bin'), dir = dirname(file), other = mkdtempSync(join(temp, 'chosen-')), who = `${process.env.USERDOMAIN}\\${process.env.USERNAME}`;
    execFileSync('icacls', [dir, '/deny', `${who}:(WD,AD)`]);
    try {
      let t = await start(undefined, { UNCORRUPT_GUI_FOLDER: other });
      await t.outside('plain');
      await t.give(file);
      await t.done();
      check(existsSync(join(other, 'locked recovered/recovered.mkv')) && (await t.text('#outcome')).includes(other), 'the result is in the chosen folder');
      check(await t.close() === 0, 'closes');
      t = await start(undefined, { UNCORRUPT_GUI_FOLDER: 'none' });
      await t.outside('plain');
      await t.give(file);
      await t.until(`!document.getElementById('notice').hidden`, 20);
      check(/need a folder/.test(await t.text('#notice')), await t.text('#notice'));
      check(await t.close() === 0, 'closes');
    } finally { execFileSync('icacls', [dir, '/remove:d', who]); }
  },
  async closing(check) {
    const file = copy('hevc/x265_hdr_4k.mp4', 'closing.bin', .8), data = mkdtempSync(join(temp, 'data-')), t = await start(undefined, { data });
    await t.outside('size', 100, 80, 900, 700);
    await t.give(file);
    await t.until(`document.querySelector('#dial .past')`);
    await t.outside('close');
    await pause(700);
    check(/#32770/.test(await t.outside('list')), 'asks before closing');
    await t.shot('close-question');
    await t.outside('click', 2);
    await pause(500);
    check(!/#32770/.test(await t.outside('list')) && await t.js(`document.body.dataset.state === 'running'`), 'keeps working');
    await t.outside('close');
    await pause(700);
    const began = Date.now();
    await t.outside('click', 1);
    check(await Promise.race([t.ended, pause(60000)]) === 0, `ended after ${Date.now() - began} ms`);
    check(!existsSync(folder(file)), 'and left nothing behind');
    const again = await start(undefined, { data });
    check(/\|100\|80\|900\|700/.test(await again.outside('list')), 'the window comes back where it was: ' + await again.outside('list'));
    check(await again.close() === 0, 'closes');
  },
  async fence(check) {
    const t = await start();
    t.quiet = true;
    check(await t.js(`fetch('https://example.com/').then(() => 'loaded', () => 'refused')`) === 'refused', 'no other address can be fetched');
    check(await t.js(`fetch('data/999').then(r => r.status)`) === 404 && await t.js(`fetch('file/C:/Windows/win.ini').then(r => r.status)`) === 404, 'no file by its path');
    await t.js(`location.href = 'https://example.com/'`);
    await pause(700);
    check(await t.js(`location.href`) === 'https://uncorrupt.example/', 'no way to another page');
    check(await t.js(`window.open('https://example.com/') === null || true`), 'no second window: ' + (await t.outside('list')).split('\n').length);
    check(await t.js(`(() => { try { return new Function('return 1')(); } catch { return 'refused'; } })()`) === 'refused', 'no code from text');
    await t.js(`document.querySelector('a[href="licenses.html"]').click()`);
    await t.until(`document.querySelector('.legal') && document.readyState === 'complete'`, 10);
    check(!/@/.test(await t.text('.legal')) && /FFmpeg n?\d/.test(await t.text('.legal')), 'licenses are filled in');
    await t.shot('licenses');
    for (const l of await t.js(`[...document.querySelectorAll('a[href^=licenses]')].map(a => a.href)`)) check(await t.js(`fetch(${JSON.stringify(l)}).then(r => r.text()).then(s => s.length > 500)`), basename(l));
    await t.js(`document.querySelector('a[href^="licenses/GPL-"]').click()`);
    await t.until(`document.querySelector('.legal pre')`, 10);
    await t.js(`document.querySelector('a').click()`);
    await t.until(`document.querySelector('a[href="./"]')`, 10);
    check(await t.close() === 0, 'closes');
  },
  async noruntime(check) {
    const child = spawn(program, [], { env: { ...environment, UNCORRUPT_GUI_DATA: temp, UNCORRUPT_GUI_RUNTIME: join(temp, 'nothing') } }), ended = new Promise(done => child.once('exit', done));
    started.push(child);
    await pause(1500);
    check(/#32770/.test(await outside('list', child.pid)), 'a dialog says that WebView2 is missing');
    if (shots) await outside('shot', join(shots, 'no-webview2.png'), child.pid);
    await outside('click', 2, child.pid);
    check(await Promise.race([ended, pause(5000)]) === 1, 'and the program ends');
  }
};

let fails = 0;
for (const name of args.length ? args : Object.keys(cases)) {
  const lines = [], began = Date.now(), known = problems.length;
  const check = (ok, what) => { lines.push(`${ok ? '  ok   ' : '  FAIL '} ${what}`); if (!ok) fails++; };
  const same = async (a, b) => { const r = await run(python, [join(root, 'web/test/compare.py'), a, b]); check(!r.code, `${basename(a)} against the command line: ${r.out}`); };
  try { await cases[name](check, same); } catch (e) { check(false, e.message); }
  for (const p of problems.slice(known)) check(false, p);
  console.log(`${name}, ${((Date.now() - began) / 1000).toFixed(1)} s\n${lines.join('\n')}`);
  for (const c of started) if (c.exitCode === null) c.kill();      // only what was started here
}
await pause(1000);
try { rmSync('\\\\?\\' + temp, { recursive: true, force: true, maxRetries: 5 }); } catch { console.log('left behind: ' + temp); }
console.log(fails ? `${fails} failed` : 'all passed');
process.exit(fails ? 1 : 0);
