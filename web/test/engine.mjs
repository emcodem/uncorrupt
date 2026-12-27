// Real recoveries through the finished site (build.sh site) in a headless browser, compared with the native program.
//   node web/test/engine.mjs [--firefox] [--native FILE] [--site DIR] [--shots DIR] [CASE...]
//   node web/test/engine.mjs --speed FILE...      times of page and native program with 1 and 12 threads
// Needs corpus/, the native program and the Python of the prototype (PYTHON, default .venv). BROWSER: another program.
import { execFile, spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { createServer } from 'node:http';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, extname, join, normalize, resolve } from 'node:path';

const root = resolve(import.meta.dirname, '../..'), args = process.argv.slice(2), win = process.platform === 'win32';
const flag = name => { const i = args.indexOf(name); return i >= 0 && args.splice(i, 1).length > 0; };
const value = (name, other) => { const i = args.indexOf(name); return i < 0 ? other : resolve(args.splice(i, 2)[1]); };
const fox = flag('--firefox'), speed = flag('--speed'), shots = value('--shots'), site = value('--site', join(root, 'build_web/site'));
const native = value('--native', join(root, 'build_cli/core/cli/uncorrupt' + (win ? '.exe' : '')));
const python = process.env.PYTHON ?? join(root, win ? '.venv/Scripts/python.exe' : '.venv/bin/python');
const browser = [process.env.BROWSER, ...fox ? ['C:/Program Files/Mozilla Firefox/firefox.exe', '/usr/bin/firefox']
  : ['C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium']].find(p => p && existsSync(p));
for (const p of [browser, native, python, join(site, 'engine.wasm')]) if (!p || !existsSync(p)) throw Error(`missing: ${p ?? 'browser'}`);
if (shots) mkdirSync(shots, { recursive: true });

// The page's own policy as a header of every file: without it the worker would run without any policy.
const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.svg': 'image/svg+xml', '.wasm': 'application/wasm' };
const policy = /Content-Security-Policy" content="([^"]+)"/.exec(readFileSync(join(site, 'index.html'), 'utf8'))[1];
const server = createServer((q, a) => {
  const path = join(site, normalize(new URL(q.url, 'http://x').pathname).replace(/[\\/]$/, '/index.html'));
  if (!path.startsWith(site) || !existsSync(path)) return a.writeHead(404).end();
  a.writeHead(200, { 'content-type': types[extname(path)] ?? 'application/octet-stream', 'content-security-policy': policy }).end(readFileSync(path));
}).listen(0, '127.0.0.1');
await new Promise(done => server.once('listening', done));
const base = `http://127.0.0.1:${server.address().port}/`;

const temp = mkdtempSync(join(tmpdir(), 'uncorrupt-engine-')), profile = join(temp, 'profile'), problems = [];
mkdirSync(profile);
if (fox) writeFileSync(join(profile, 'user.js'), `user_pref("browser.download.folderList", 2); user_pref("browser.download.dir", ${JSON.stringify(temp)});`);
const child = spawn(browser, fox ? ['--headless', '--no-remote', '--remote-debugging-port', '0', '--profile', profile, 'about:blank']
  : ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`, '--no-first-run', '--do-not-de-elevate', 'about:blank']);
const address = await new Promise((done, fail) => {
  let text = '';
  child.stderr.on('data', d => { const m = /ws:\/\/\S+/.exec(text += d); if (m) done(m[0]); });
  child.on('exit', () => fail(Error('browser ended: ' + text)));
});
const socket = new WebSocket(fox ? address + '/session' : address), waiting = new Map();
await new Promise(done => { socket.onopen = done; });
let count = 0;
const send = (method, params = {}, sessionId) => new Promise((done, fail) => {
  waiting.set(++count, [done, fail]);
  socket.send(JSON.stringify({ id: count, method, params, ...sessionId && { sessionId } }));
});
socket.onmessage = ({ data }) => {
  const m = JSON.parse(data), p = m.params;
  if (m.id) { const [done, fail] = waiting.get(m.id); waiting.delete(m.id); m.error ? fail(Error(JSON.stringify(m))) : done(m.result); }
  if (m.method === 'Runtime.exceptionThrown') problems.push(p.exceptionDetails.exception?.description ?? p.exceptionDetails.text);
  if (m.method === 'Log.entryAdded' && p.entry.level === 'error') problems.push(`${p.entry.text} ${p.entry.url ?? ''}`);
  if (m.method === 'Runtime.consoleAPICalled' && ['error', 'warning'].includes(p.type)) problems.push(p.args.map(a => a.value ?? a.description).join(' '));
  if (m.method === 'log.entryAdded' && ['error', 'warn'].includes(p.level)) problems.push(p.text);
  const url = p?.request?.url;
  if (/^(Network.requestWillBeSent|network.beforeRequestSent)$/.test(m.method) && !/^(blob|data|about):/.test(url) && !url.startsWith(base)) problems.push('foreign request ' + url);
  if (m.method === 'Target.attachedToTarget' && m.sessionId) watch(p.sessionId);      // a worker
};
const watch = s => Promise.all([...['Runtime', 'Log', 'Network'].map(d => send(d + '.enable', {}, s).catch(() => {})), send('Runtime.runIfWaitingForDebugger', {}, s).catch(() => {})]);

if (fox) {
  await send('session.new', { capabilities: {} });
  await send('session.subscribe', { events: ['log.entryAdded', 'network.beforeRequestSent'] });
}

const pause = ms => new Promise(done => setTimeout(done, ms));
// A page of its own, with its own storage and download folder
async function tab(dir) {
  let js, give, picture;
  if (fox) {
    const { context } = await send('browsingContext.create', { type: 'window' }), target = { context };
    dir = temp;
    js = async expression => {
      const r = await send('script.evaluate', { expression, target, awaitPromise: true, userActivation: true });
      if (r.type === 'exception') throw Error(r.exceptionDetails.text);
      return r.result.value;
    };
    give = async (file, field = '#file') => {
      const { nodes } = await send('browsingContext.locateNodes', { context, locator: { type: 'css', value: field } });
      await send('input.setFiles', { context, element: { sharedId: nodes[0].sharedId }, files: [file] });
    };
    picture = async () => (await send('browsingContext.captureScreenshot', { context })).data;
    await send('browsingContext.navigate', { context, url: base, wait: 'complete' });
  } else {
    const { browserContextId } = await send('Target.createBrowserContext');
    await send('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: dir, browserContextId });
    const { targetId } = await send('Target.createTarget', { url: 'about:blank', browserContextId, newWindow: true });
    const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
    const cdp = (method, params) => send(method, params, sessionId);
    await cdp('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true });
    await watch(sessionId);
    await cdp('Emulation.setDeviceMetricsOverride', { width: 1400, height: 900, deviceScaleFactor: 1, mobile: false });
    js = async expression => {
      const r = await cdp('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true });
      if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
      return r.result.value;
    };
    give = async (file, field = '#file') => {
      const { root } = await cdp('DOM.getDocument'), { nodeId } = await cdp('DOM.querySelector', { nodeId: root.nodeId, selector: field });
      await cdp('DOM.setFileInputFiles', { nodeId, files: [file] });
    };
    picture = async () => (await cdp('Page.captureScreenshot', { format: 'png' })).data;
    await cdp('Page.navigate', { url: base });
  }
  const until = async (expression, seconds = 120) => {
    for (const end = Date.now() + seconds * 1000; Date.now() < end; await pause(50)) if (await js(`!!(${expression})`)) return;
    throw Error(`waited in vain: ${expression}\n${await js('document.body.innerText')}`);
  };
  await until(`document.readyState === 'complete' && !document.getElementById('boot') && document.getElementById('codec').length > 1`, 30);
  // The save dialog has a test of its own (saving.mjs). Here every browser does what Firefox and Safari do: save at the end.
  await js(`delete Window.prototype.showSaveFilePicker, delete globalThis.showSaveFilePicker, 0`);
  const begin = async (file, kind) => {
    await until(`document.getElementById('name').textContent.startsWith(${JSON.stringify(basename(file))})`, 10);
    await js(`(k => { if (!k.value) k.value = '${kind}'; document.getElementById('go').click(); })(document.getElementById('container'))`);
    await until(`document.body.dataset.state !== 'idle'`, 10);
  };
  return {
    js, until,
    // As someone who takes an MKV if the name does not say the kind
    give: async (file, field = '#file', kind = 'mkv') => {
      await give(file, field);
      if (field === '#file') await begin(file, kind);
    },
    text: selector => js(`document.querySelector(${JSON.stringify(selector)})?.innerText ?? ''`),
    done: () => until(`/done|failed/.test(document.body.dataset.state)`),
    report: async () => JSON.parse(await js(`document.querySelector('#report pre').textContent`)),
    shot: async name => shots && writeFileSync(join(shots, `${name}${fox ? '-firefox' : ''}.png`), Buffer.from(await picture(), 'base64')),
    // Saves a result the way a person does, by its button. Returns the path.
    async save(name) {
      const path = join(dir, name);
      rmSync(path, { force: true });
      const size = await js(`(b => { if (!b) return 0; b.click(); return 1; })([...document.querySelectorAll('#outcome button')].find(b => b.textContent.startsWith('Save ${name}')))`);
      if (!size) throw Error(`no ${name} in: ${await js(`document.getElementById('outcome').innerText`)}`);
      for (let i = 0; i < 400 && !(existsSync(path) && !readdirSync(dir).some(f => /\.(crdownload|part)$/.test(f))); i++) await pause(50);
      if (fox) await pause(300);        // the name is there before the content
      return path;
    }
  };
}

const run = (program, a, env) => new Promise(done => execFile(program, a, { env: { ...process.env, ...env }, encoding: 'utf8' }, (error, out, err) => done({ code: error?.code ?? 0, out: (out + err).trim() })));
// The native program's result in a folder of its own
async function reference(file, options = [], threads = '3') {
  const dir = mkdtempSync(join(temp, 'native-'));
  await run(native, [file, '-o', dir, ...options], { UNCORRUPT_THREADS: threads });
  return { dir, report: JSON.parse(readFileSync(join(dir, 'report.json'), 'utf8')) };
}

const corpus = name => join(root, 'corpus/broken', name + '.bin');
const cases = {
  async clean(t, check, same) {
    await t.give(corpus('x264_nosei'));
    await t.done();
    await t.shot('clean');
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    check(await t.js(`document.querySelectorAll('#screen canvas, #screen video').length`) === 1, 'a picture on the screen');
    await same(await t.save('recovered.mkv'), await reference(corpus('x264_nosei')), await t.report());
    check((await t.text('#outcome')).match(/Save recovered/g).length === 1, 'one file');
    const plays = await t.js(`new Promise(done => setTimeout(() => done(!!document.querySelector('#screen video')?.videoWidth), 500))`);
    console.log(`       clean: the browser ${plays ? 'plays' : 'does not play'} the result`);
  },
  // Answers a question while the engine still runs, changes the answer after the result, and takes it back
  async questions(t, check, same) {
    const file = corpus('cavlc_crf31'), setting = async () => (await t.report()).video.config.init_qp;
    const answer = n => t.js(`(b => { b.click(); window.cleared = !document.querySelector('#outcome button'); return Number(b.innerText.match(/-?\\d+/)[0]); })(document.querySelectorAll('[data-topic=contrast] .options button')[${n}])`);
    await t.give(file);
    await t.until(`document.querySelector('[data-topic=contrast]')`);
    check(await t.js(`document.querySelectorAll('[data-topic=contrast] .options canvas').length`) >= 3, 'the versions are shown as pictures');
    const early = await answer(1);
    await t.done();
    check(await setting() === early, `an answer during the run is used: ${early}`);
    await same(await t.save('recovered.mkv'), await reference(file, ['--set', `init_qp=${early}`]));
    const late = await answer(2);
    check(await t.js('window.cleared'), 'the old files are gone while it is redone');
    await t.done();
    await t.shot('questions');
    check(late !== early && await setting() === late, `a changed answer after the result is used: ${late}`);
    await same(await t.save('recovered.mkv'), await reference(file, ['--set', `init_qp=${late}`]));
    await t.js(`[...document.querySelectorAll('[data-topic=contrast] button')].at(-1).click()`);
    await t.done();
    await same(await t.save('recovered.mkv'), await reference(file));
  },
  async hevc(t, check, same) {
    await t.give(corpus('hevc_x265_ctu32'));
    await t.done();
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    await same(await t.save('recovered.mkv'), await reference(corpus('hevc_x265_ctu32')), await t.report());
  },
  // A copy that broke off: full size, but empty from the middle on
  async copy(t, check, same) {
    const file = join(temp, 'copy.mkv'), data = readFileSync(corpus('x264_nosei'));
    writeFileSync(file, data.fill(0, data.length >> 1));
    await t.give(file);
    await t.done();
    const said = await t.text('[data-key=copy]');
    check(/^Content\s+Only the first 0\.27 of 0\.53 MB have content/.test(said), said);
    await same(await t.save('recovered.mkv'), await reference(file), await t.report());
  },
  // A recording without its index, and a working one made the same way
  async reference(t, check, same) {
    const file = join(temp, 'cut.bin'), other = join(root, 'corpus/like/x265_b.mov'), whole = readFileSync(join(root, 'corpus/like/x265_a.mov'));
    writeFileSync(file, whole.subarray(0, whole.length * .8));
    await t.give(other, '#reference');
    await t.give(file);
    await t.done();
    await t.shot('reference');
    const log = await t.text('#log');
    check(log.includes('The decoder settings of the other recording fit this one too.'), 'the working file is used');
    await same(await t.save('recovered.mkv'), await reference(file, ['--reference', other]), await t.report());
  },
  // Labels of the camera, with telemetry as a further file
  async gopro(t, check, same) {
    const file = join(temp, 'gopro.bin'), whole = readFileSync(join(root, 'corpus/gopro_dl/hero7.mp4'));
    writeFileSync(file, whole.subarray(0, whole.length * .8));
    await t.give(file);
    await t.done();
    const native = await reference(file);
    check(/Hero7 Black/.test(await t.text('#log')), 'the camera is named');
    check(readFileSync(await t.save('telemetry.gpmf')).equals(readFileSync(join(native.dir, 'telemetry.gpmf'))), 'the same telemetry');
    await same(await t.save('recovered.mkv'), native, await t.report());
  },
  // Two sound tracks, found without help and told
  async tracks(t, check, same) {
    const file = join(root, 'corpus/tracks/aac_st2.mp4');
    await t.give(file);
    await t.done();
    await t.shot('tracks');
    const mine = await t.report();
    check(mine.more_audio?.length === 1 && (await t.text('#log')).includes('There are 2 sound tracks'), 'both tracks are found and named');
    await same(await t.save('recovered.mp4'), await reference(file), mine);
  },
  async trackstold(t, check, same) {
    const file = join(root, 'corpus/tracks/s16le_mo2_sec.mov');
    await t.js(`document.getElementById('hints').elements.tracks.value = '2'`);
    await t.give(file);
    await t.done();
    const mine = await t.report();
    check(mine.more_audio?.length === 1 && !mine.uncertain.some(u => u.includes('track')), 'the told number is used');
    await same(await t.save('recovered.mov'), await reference(file, ['--tracks', '2']), mine);
  },
  async nosound(t, check, same) {
    const file = join(temp, 'ac3.bin');
    const made = await run(python, [join(import.meta.dirname, 'compare.py'), '--make', join(root, 'corpus/src/x264_nosei.mp4'), file]);
    if (made.code) throw Error(made.out);
    await t.give(file);
    await t.done();
    await t.shot('nosound');
    check(await t.text('#headline') === 'I got part of it back', await t.text('#headline'));
    check(/the new file is silent/.test(await t.text('#outcome')), 'the missing sound is said plainly');
    await same(await t.save('recovered.mkv'), await reference(file));
  },
  async videoonly(t, check, same) {
    await t.js(`document.getElementById('want').value = 'videoOnly'`);
    await t.give(corpus('cavlc_open28'));
    await t.done();
    check(!(await t.report()).audio && await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    await same(await t.save('recovered.mkv'), await reference(corpus('cavlc_open28'), ['--video-only']));
  },
  async soundalone(t, check, same) {
    await t.give(corpus('aac_only'), '#file', 'mp4');
    await t.done();
    const n = await t.js(`document.querySelectorAll('[data-topic=rate] audio').length`);
    check(n > 1 && await t.js(`Promise.all([...document.querySelectorAll('[data-topic=rate] audio')].map(a => new Promise(done => { a.onloadedmetadata = () => done(a.duration > 1); a.onerror = () => done(false); a.load(); }))).then(l => l.every(Boolean))`), `${n} versions to listen to`);
    await same(await t.save('recovered.m4a'), await reference(corpus('aac_only')));
  },
  // Plain sound is a whole result, not a part of one
  async mp3(t, check, same) {
    await t.give(corpus('mp3'), '#file', 'mp4');
    await t.done();
    const { dir, report } = await reference(corpus('mp3')), name = basename(report.outputs[0]);
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    await same(await t.save(name), { dir, report });
  },
  async prores(t, check, same) {
    await t.give(corpus('prores_pcm'));
    await t.done();
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    await same(await t.save('recovered.mov'), await reference(corpus('prores_pcm')));
  },
  async noise(t, check) {
    const file = join(temp, 'noise.bin');
    writeFileSync(file, randomBytes(700000));
    await t.give(file);
    await t.done();
    check(await t.text('#headline') === 'I found no video or sound in it' && !/Save/.test(await t.text('#outcome')), await t.text('#headline'));
  },
  async wronghint(t, check, same) {
    await t.js(`{ const f = document.getElementById('hints').elements; f.size.value = '720x576'; f.rate.value = '8000'; f.set.value = 'init_qp=99, nonsense=1'; f.codec.value = 'HEVC'; }`);
    await t.give(corpus('x264_nosei'));
    await t.done();
    const log = await t.text('#log');
    await t.shot('wronghint');
    check(['the width is 720', 'the height is 576', 'the sound is 8000 Hz', 'init_qp=99', 'nonsense=1', 'look for HEVC'].every(x => log.includes(x)), 'every hint that did not fit is named');
    await same(await t.save('recovered.mkv'), await reference(corpus('x264_nosei')), await t.report());
  }
};

let fails = 0;
async function test(name, f) {
  const dir = join(temp, name), lines = [], began = Date.now();
  const check = (ok, what) => { lines.push(`${ok ? '  ok   ' : '  FAIL '} ${what}`); if (!ok) fails++; };
  mkdirSync(dir);
  // Also the same report, apart from the time and the names, unless a hint changes it
  const same = async (file, { dir, report }, mine) => {
    const other = join(dir, basename(report.outputs?.[0] ?? '')), r = await run(python, [join(import.meta.dirname, 'compare.py'), file, other]);
    check(!r.code, `${basename(file)} against the native program: ${r.out}`);
    if (mine) for (const k of ['video', 'audio', 'more_audio', 'choices']) if (JSON.stringify(mine[k]) !== JSON.stringify(report[k])) check(false, `${k}: ${JSON.stringify(mine[k])} instead of ${JSON.stringify(report[k])}`);
  };
  try { await f(await tab(dir), check, same); } catch (e) { check(false, e.message); }
  console.log(`${name}, ${((Date.now() - began) / 1000).toFixed(1)} s\n${lines.join('\n')}`);
}

try {
  if (speed) for (const file of args) {
    const t = await tab(temp), began = Date.now();
    await t.give(resolve(file));
    const steps = {};
    for (let last = began, step; (step = await t.js(`/done|failed/.test(document.body.dataset.state) ? '' : document.querySelector('#dial .now')?.dataset.stage ?? 'load'`)); await pause(50)) { const now = Date.now(); steps[step] = (steps[step] ?? 0) + (now - last) / 1000; last = now; }
    const page = (Date.now() - began) / 1000, mine = await t.report(), one = await reference(file, [], '1'), many = await reference(file, [], '12');
    console.log(`${basename(file)}: ${mine.status}, page ${page.toFixed(1)} s, engine ${mine.seconds} s, native ${one.report.seconds} s with 1 thread, ${many.report.seconds} s with 12\n   ${Object.entries(steps).map(([k, v]) => `${k} ${v.toFixed(1)}`).join(', ')}`);
  } else {
    const names = args.length ? args : fox ? ['clean', 'questions'] : Object.keys(cases);
    // Firefox saves everything to one folder, so one at a time there
    await Promise.all(Array.from({ length: fox ? 1 : 4 }, async () => { for (let n; (n = names.shift());) await test(n, cases[n]); }));
    problems.forEach(p => console.log('  FAIL ', p));
    fails += problems.length;
    if (!problems.length) console.log('no script errors, no blocked content, no foreign requests');
  }
} finally {
  await send(fox ? 'browser.close' : 'Browser.close').catch(() => {});
  server.close(); server.closeAllConnections();
  if (child.exitCode === null) await Promise.race([new Promise(done => child.once('exit', done)), pause(10000).then(() => child.kill())]);
  await pause(500);
  try { rmSync(temp, { recursive: true, force: true, maxRetries: 5 }); } catch { /* the browser may still hold it */ }
}
console.log(fails ? `${fails} failed` : 'all passed');
process.exit(fails ? 1 : 0);
