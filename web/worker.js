// The engine of the page: speaks PROTOCOL.md and runs core/web/engine.cpp.
import createEngine from './engine.js';

const VERSION = 'development';                  // build.sh puts the real one in
const TYPES = { mp4: 'video/mp4', mkv: 'video/x-matroska', mov: 'video/quicktime', m4a: 'audio/mp4', mka: 'audio/x-matroska', wav: 'audio/wav', gpmf: 'application/octet-stream' };
const send = (type, data, transfer = []) => postMessage({ type, ...data }, transfer);

const CODECS = { 'H.264': 'h264', HEVC: 'hevc', ProRes: 'prores', MJPEG: 'mjpeg', 'MPEG-4 Part 2': 'mpeg4', 'H.263': 'h263', VP9: 'vp9', VP8: 'vp8', AV1: 'av1' };
let module, engine, file, hints, save;          // engine: once the search has run
let found = new Map();                          // the latest finding of each kind
const questions = new Map();                    // by id: { topic, setting, suggested, value }; value null: not known
let busy = false, changed = false;

function emit(m) {
  if (m.type === 'found') found.set(m.key, m.value);
  if (m.type === 'question') {
    m.id = m.topic;                             // each topic is asked once
    questions.set(m.id, { topic: m.topic, setting: m.setting, suggested: m.suggested, value: null });
  }
  postMessage(m, [m.rgba, ...(m.options ?? []).flatMap(o => [o.preview?.rgba, o.audio])].filter(Boolean));
}

// What the user said at the start, and the answers since then
function told() {
  const h = { ...hints, set: { ...hints.set } };
  h.codec = CODECS[h.codec] ?? '';
  for (const q of questions.values()) if (q.value != null) (q.setting ? h.set : h)[q.setting || q.topic] = q.value;
  return h;
}

// Hints the engine had to drop, as sentences
function dropped({ video, audio, more_audio = [] }) {
  const out = [], h = hints;
  const check = (told, real, what, unit = '') => {
    if (told && real && Math.abs(told / real - 1) > .002) out.push(`You told me ${what} is ${told}${unit}. The file does not fit that, so I used ${+real.toFixed(3)}${unit}.`);
  };
  if (h.codec && video && video.codec !== CODECS[h.codec]) out.push(`You told me to look for ${h.codec}. I found something else and went on with that.`);
  check(h.width, video?.width, 'the width');
  check(h.height, video?.height, 'the height');
  check(h.fps, video?.fps, 'the number of pictures per second');
  check(h.tracks, audio && 1 + more_audio.length, 'the number of sound tracks');
  check(h.channels, audio?.channels, 'the number of sound channels');
  check(h.rate, audio?.rate, 'the sample rate of the sound', ' Hz');
  if (video?.stored && Object.keys(h.set ?? {}).length) out.push('I did not need your decoder settings: complete ones that fit were there already.');
  else if (video) for (const [name, value] of Object.entries(h.set ?? {})) if (video.config[name] !== value) out.push(`I could not use your setting ${name}=${value}: there is no such setting, or it cannot have that value.`);
  return out;
}

const PROBLEMS = [
  [/not enough memory|out of memory/i, 'There was not enough memory. Closing other programs and browser tabs may help.'],
  [/became shorter|input file/, 'I can no longer read the file. It may have been moved or changed, or the disk was unplugged.'],
  [/writ/, 'The new file could not be stored. Probably there is no space left: free some disk space and try again.']
];
const problem = detail => send('error', { text: PROBLEMS.find(([p]) => p.test(detail))?.[1] ?? 'The recovery stopped at a place in the file that I could not handle.', detail });

async function work() {
  if (busy) return;
  busy = true;
  const first = !engine;
  try {
    let report, files;
    do {
      send('progress', { stage: engine ? 'write' : 'scan', done: 0, total: 0 });
      // main file and what may lie beside it. The window program has a disk and returns nothing
      const places = await module.browserFiles.prepare(2), direct = save && await module.browserFiles.aim(save.name, save.handle);
      if (places === 0 && !direct && first && file.size > 5e8) send('note', { text: 'This browser window does not let me store anything on the disk, so the new file has to fit into memory. For a file of this size, a normal window instead of a private one is safer.' });
      changed = false;
      engine ??= new module.Engine(module.browserFiles.add(file), hints.reference ? module.browserFiles.add(hints.reference) : -1, file.name, told(), emit);
      report = JSON.parse(report || !first ? await engine.again(told()) : await engine.run());      // waits only in the window program
      files = await module.browserFiles.finish(report.status === 'recovered');
      if (files.lost) { save = null; changed = true; }      // the engine still knows everything: once more, into private storage
      // Answers given while the code ran are still in the queue. Let them in before a result goes out that they would change.
      await new Promise(done => { const c = new MessageChannel(); c.port1.onmessage = () => setTimeout(done); c.port2.postMessage(0); });
    } while (changed && report.status !== 'failed');
    if (report.status === 'failed') return problem(report.error);
    result(report, files, first);
  } catch (e) { problem(String(e?.stack ?? e)); } finally { busy = false; }
}

function result(report, files, first) {
  const { video, audio } = report;
  if (first) for (const text of dropped(report)) send('note', { text });
  const missing = video && !audio && !hints.videoOnly && found.get('sound') === 'unknown' ? 'sound'
    : audio && !video && !hints.soundOnly && report.missing === 'pictures' ? 'pictures' : undefined;
  if (first && video && !audio && !hints.videoOnly && !missing) send('note', { text: 'I found no sound in this file, only pictures.' });
  const status = report.status !== 'recovered' ? found.has('container') ? 'identified' : 'nothing' : missing ? 'partly' : 'recovered';
  send('result', {
    status, missing, report: { version: VERSION, ...report },
    files: files.map(({ name, file, saved }) => {
      const mime = TYPES[name.split('.').pop()] ?? 'application/octet-stream';
      return { name: saved ? file.name : name, mime, size: file.size, saved, file: file.url ? file : new File([file], name, { type: mime }) };
    })
  });
}

onmessage = ({ data: m }) => {
  if (m.type === 'start') {                     // one run per worker: the page makes a new one each time
    ({ file, hints, save } = m);
    work();
  } else if (m.type === 'answer') {
    const q = questions.get(m.id), before = q.value ?? q.suggested;
    q.value = m.value;
    if ((m.value ?? q.suggested) !== before) { changed = true; work(); }
  } else if (m.type === 'cancel') close();
};

try {
  module = await createEngine();
  send('ready', { version: VERSION, formats: Object.keys(CODECS), hints: ['reference'] });
} catch (e) { setTimeout(() => { throw e; }); }  // a rejected module alone would not reach the page's onerror
