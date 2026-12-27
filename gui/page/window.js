// Joins the page to the window program (gui/). A browser never loads this file.
// The page's worker.js runs here as well, with engine.js next to this file in place of the WebAssembly engine. A worker cannot
// talk to the program by itself, so its messages pass through here.
const host = chrome.webview;
let runs = 0;

export function engine() {      // in place of new Worker(...)
  const w = new Worker('worker.js', { type: 'module' }), run = ++runs, send = w.postMessage.bind(w), end = w.terminate.bind(w);
  let files = [], named = false;
  const hear = ({ data }) => { if (data.run === run) send({ host: data.message }); };
  host.addEventListener('message', hear);
  w.addEventListener('message', e => {
    if (!e.data.native) return;
    e.stopImmediatePropagation();
    // The program gets the paths of files, not their content. One from the command line is no File: the program knows its path.
    host.postMessageWithAdditionalObjects([e.data.native, `run=${run}`, ...named ? ['given=1'] : []].join('\n'), files);
  });
  w.postMessage = m => {
    if (m.type === 'start') {
      files = [m.file, m.hints.reference].filter(f => f instanceof File);
      named = !(m.file instanceof File);
    }
    send(m);
  };
  w.terminate = () => {
    host.removeEventListener('message', hear);
    host.postMessage('stop');
    end();
  };
  return w;
}

export const show = (what, file) => host.postMessage(`${what}\nurl=${file.url}`);      // what: play or folder

// What the program says apart from a run
export function listen({ open, missing, noFolder }) {
  host.addEventListener('message', ({ data }) => {
    if (data.open) open({ name: data.open, size: data.size });
    else if (data.missing) missing(data.missing);
    else if (data.noFolder === runs) noFolder();
  });
  host.postMessage('hello');
}

export const texts = {
  noEngine: 'The recovery program could not be loaded. Please start it again.',
  big: 'This is a large file ({size}). I keep the computer awake until I am done.',
  noPlay: 'I cannot show this kind of file here. A player such as VLC can.',
  stopped: ['Stopped', 'Your file is unchanged. Nothing new was saved.'],
  noFolder: 'I need a folder where I may write the result, so I did not start. Your file is unchanged.',
  stored: 'Saved in {folder}: {list}',
  openFolder: 'Open folder',
  playFile: 'Play {name}'
};
