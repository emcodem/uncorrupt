// What a person sees and does on the finished page (build.sh site) while the real engine works, in a headless browser. The new files
// are compared with those of the native program. Which recordings come back rightly is the matter of tests/run.py --on web.
//   node web/test/engine.mjs [--firefox] [--native FILE] [--site DIR] [--shots DIR] [CASE...]
//   node web/test/engine.mjs --speed FILE...      times of page and native program with 1 and 12 threads
// Needs the native program and the Python of the tests (PYTHON, default .venv).
import { execFile } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, join, resolve } from 'node:path';
import { launch, pause, root } from './browser.mjs';
import { broken, healthy, prepare } from './files.mjs';

const args = process.argv.slice(2), win = process.platform === 'win32';
const flag = name => { const i = args.indexOf(name); return i >= 0 && args.splice(i, 1).length > 0; };
const value = (name, other) => { const i = args.indexOf(name); return i < 0 ? other : resolve(args.splice(i, 2)[1]); };
const fox = flag('--firefox'), speed = flag('--speed'), shots = value('--shots'), site = value('--site');
const native = value('--native', join(root, 'build_cli/core/cli/uncorrupt' + (win ? '.exe' : '')));
const python = process.env.PYTHON ?? join(root, win ? '.venv/Scripts/python.exe' : '.venv/bin/python');
if (!existsSync(native)) throw Error('missing: ' + native);
if (shots) mkdirSync(shots, { recursive: true });
const { temp, tab, problems, close } = await launch({ site, fox, shots });

const run = (program, a, env) => new Promise(done => execFile(program, a, { env: { ...process.env, ...env }, encoding: 'utf8' }, (error, out, err) => done({ code: error?.code ?? 0, out: (out + err).trim() })));
// The native program's result in a folder of its own
async function reference(file, options = [], threads = '3') {
  const dir = mkdtempSync(join(temp, 'native-'));
  await run(native, [file, '-o', dir, ...options], { UNCORRUPT_THREADS: threads });
  return { dir, report: JSON.parse(readFileSync(join(dir, 'report.json'), 'utf8')) };
}

const cases = {
  async clean(t, check, same) {
    const file = broken('h264_payload');
    await t.give(file);
    await t.done();
    await t.shot('clean');
    check(await t.text('#headline') === 'Your recording is back', await t.text('#headline'));
    check(await t.js(`document.querySelectorAll('#screen canvas, #screen video').length`) === 1, 'a picture on the screen');
    await same(await t.save('recovered.mkv'), await reference(file), await t.report());
    check((await t.text('#outcome')).match(/Save recovered/g).length === 1, 'one file');
    const plays = await t.js(`new Promise(done => setTimeout(() => done(!!document.querySelector('#screen video')?.videoWidth), 500))`);
    console.log(`       clean: the browser ${plays ? 'plays' : 'does not play'} the result`);
  },
  // Answers a question while the engine still runs, changes the answer after the result, and takes it back
  async questions(t, check, same) {
    const file = broken('ask_contrast'), setting = async () => (await t.report()).video.config.init_qp;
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
  // A copy that broke off: full size, but empty from some point on
  async copy(t, check, same) {
    const file = broken('h264_copy_stopped');
    await t.give(file);
    await t.done();
    const said = await t.text('[data-key=copy]');
    check(/^Content\s+Only the first [\d.]+ of [\d.]+ MB have content/.test(said), said);
    await same(await t.save('recovered.mkv'), await reference(file), await t.report());
  },
  // A recording without its index, and a working one made the same way
  async reference(t, check, same) {
    const file = broken('reference'), other = healthy('h264_10bit_like');
    await t.give(other, '#reference');
    await t.give(file);
    await t.done();
    await t.shot('reference');
    check((await t.text('#log')).includes('The decoder settings of the other recording fit this one too.'), 'the working file is used');
    await same(await t.save('recovered.mkv'), await reference(file, ['--reference', other]), await t.report());
  },
  async tracks(t, check, same) {
    const file = broken('tracks_aac');
    await t.give(file);
    await t.done();
    await t.shot('tracks');
    const mine = await t.report();
    check(mine.more_audio?.length === 1 && (await t.text('#log')).includes('There are 2 sound tracks'), 'both tracks are found and named');
    await same(await t.save('recovered.mkv'), await reference(file), mine);
  },
  async nosound(t, check, same) {
    const file = broken('unknown_sound');
    await t.give(file);
    await t.done();
    await t.shot('nosound');
    check(await t.text('#headline') === 'I got part of it back', await t.text('#headline'));
    check(/the new file is silent/.test(await t.text('#outcome')), 'the missing sound is said plainly');
    await same(await t.save('recovered.mkv'), await reference(file));
  },
  async soundalone(t, check, same) {
    const file = broken('sound_alone');
    await t.give(file, '#file', 'mp4');
    await t.done();
    const n = await t.js(`document.querySelectorAll('[data-topic=rate] audio').length`);
    check(n > 1 && await t.js(`Promise.all([...document.querySelectorAll('[data-topic=rate] audio')].map(a => new Promise(done => { a.onloadedmetadata = () => done(a.duration > 1); a.onerror = () => done(false); a.load(); }))).then(l => l.every(Boolean))`), `${n} versions to listen to`);
    await same(await t.save('recovered.m4a'), await reference(file));
  },
  async noise(t, check) {
    const file = join(temp, 'noise.bin');
    writeFileSync(file, randomBytes(700000));
    await t.give(file);
    await t.done();
    check(await t.text('#headline') === 'I found no video or sound in it' && !/Save/.test(await t.text('#outcome')), await t.text('#headline'));
  },
  async wronghint(t, check, same) {
    const file = broken('h264_payload');
    await t.js(`{ const f = document.getElementById('hints').elements; f.size.value = '720x576'; f.rate.value = '8000'; f.set.value = 'init_qp=99, nonsense=1'; f.codec.value = 'HEVC'; }`);
    await t.give(file);
    await t.done();
    const log = await t.text('#log');
    await t.shot('wronghint');
    check(['the width is 720', 'the height is 576', 'the sound is 8000 Hz', 'init_qp=99', 'nonsense=1', 'look for HEVC'].every(x => log.includes(x)), 'every hint that did not fit is named');
    await same(await t.save('recovered.mkv'), await reference(file), await t.report());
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
    prepare('h264_payload', 'ask_contrast', 'h264_copy_stopped', 'reference', 'tracks_aac', 'unknown_sound', 'sound_alone');
    // Firefox saves everything to one folder, so one at a time there
    await Promise.all(Array.from({ length: fox ? 1 : 4 }, async () => { for (let n; (n = names.shift());) await test(n, cases[n]); }));
    problems.forEach(p => console.log('  FAIL ', p));
    fails += problems.length;
    if (!problems.length) console.log('no script errors, no blocked content, no foreign requests');
  }
} finally { await close(); }
console.log(fails ? `${fails} failed` : 'all passed');
process.exit(fails ? 1 : 0);
