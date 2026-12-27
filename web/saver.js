// Writes the new file straight to where the user wants it. The browser only offers this with waiting, which the engine's worker
// cannot do while it runs, so it happens here. `counter` is a small private file that both have open: the bytes taken care of,
// or -1 after an error. By it the engine sees how far this is and does not send more than fits in memory.
let counter, out, done = 0, failed = false, order = Promise.resolve();
const count = () => counter.write(new Float64Array([failed ? -1 : done]), { at: 0 });

const steps = {
  async open(m) {
    counter = await m.counter.createSyncAccessHandle({ mode: 'readwrite-unsafe' });
    out = await m.to.createWritable();                     // changes nothing until close()
  },
  async write({ at, data }) { await out.write({ type: 'write', position: at, data }); done += data.byteLength; count(); },
  async resize({ size }) { await out.truncate(size); },
  async close() { await out.close(); },
  async abort() { await out?.abort(); }
};

onmessage = ({ data: m }) => {
  order = order.then(async () => {
    if (failed && m.type !== 'abort') throw Error('an earlier step failed');
    await steps[m.type](m);
    if (['open', 'close', 'abort'].includes(m.type)) postMessage({});
  }).catch(e => {
    console.error('saving:', e);
    failed = true;
    if (counter) count();
    postMessage({ error: String(e) });
  });
};
