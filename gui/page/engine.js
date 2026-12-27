// The window program's engine with the face of the WebAssembly one that worker.js expects. It runs in the program, one request at a time.
let emit, done, files = [], order = Promise.resolve();

const lines = o => Object.entries(o).flatMap(([k, v]) => v == null || v === false || v === '' || v instanceof File ? []
  : k === 'set' ? Object.entries(v).map(([name, n]) => `set.${name}=${n}`) : [`${k}=${v === true ? 1 : v}`]);
const ask = (what, told) => new Promise(answer => {
  done = answer;
  postMessage({ native: [what, ...lines(told)].join('\n') });
});

// Pictures and sounds come as addresses, which is much faster than text
async function filled(m) {
  for (const o of [m, ...(m.options ?? []).flatMap(o => [o, o.preview ?? {}])])
    for (const k of ['rgba', 'audio']) if (o[k]) o[k] = await (await fetch(o[k])).arrayBuffer();
  return m;
}

addEventListener('message', ({ data: { host: m } }) => {
  if (m) order = order.then(async () => {
    if (m.type !== 'done') return emit(await filled(m));
    files = m.files.map(({ name, ...file }) => ({ name, file }));
    done(m.report);
  }).catch(e => setTimeout(() => { throw e; }));      // reaches the page's onerror
});

export default async () => ({
  browserFiles: { prepare() {}, add: () => 0, finish: () => files },      // the program has the files already
  Engine: class {
    constructor(file, reference, name, told, to) { this.told = told; emit = to; }
    run() { return ask('start', this.told); }
    again(told) { return ask('again', told); }
  }
});
