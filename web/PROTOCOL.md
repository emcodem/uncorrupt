# Page and engine

The engine runs in a Web Worker (`engine.js`, `engine.wasm`, `worker.js`). Files never leave the computer. Everything is a
`postMessage` object with a `type`. `mock-worker.js` speaks the same protocol with canned stories, for work on the page.

## Page to worker
- `{type:"start", file:File, hints:Hints, save?:{handle, name}}`: with `save` the output called `name` is written straight to that
  `FileSystemFileHandle`, chosen by the user before the start; it changes only when a complete file is there. `worker.js` is
  loaded as an ES module worker, a new one for every run, and the page may terminate it at any time.
- `{type:"answer", id, value}`: reply to a question; `value` null means "I don't know", which is the same as `suggested`.
- `{type:"cancel"}`

`Hints` are all optional; null or missing means "find out". A hint narrows the search. If the data contradicts it, the engine says
so and goes on without it.
- `videoOnly, soundOnly:bool`
- `container:string`: `mp4|mov|mkv`. Without it the new file is of the kind the name of the broken one says; if that says nothing,
  the page wants it chosen.
- `codec:string`: one of `ready.formats`, which lists the picture formats
- `width, height, fps, rate:number`
- `tracks:number`: how many sound tracks lie side by side; `channels:number`: of each of them
- `set:{name:number}`: decoder settings
- `reference:File`: a working file from the same camera or program; its settings are used only if they fit. The page shows this
  field only if `ready.hints` names it.

## Worker to page
- `{type:"ready", version, formats:[string], hints:[string]}`: once, after loading. The page sends `start` only after it. `hints` names the
  optional extra hints the engine understands.
- `{type:"progress", stage, done, total}`: `stage` is `scan|headers|size|picture|sound|write`; `total` 0 means unknown;
  the unit is the engine's own, only the ratio is shown.
- `{type:"found", key, value, sure, text}`: one finding. `key` is one of `copy|container|output|camera|video|size|settings|pictures|sound|fps|
  damage`; a later message with the same key replaces the earlier one. `sure` is `yes|likely|unsure`. `text` is a plain sentence.
- `{type:"note", text}`: a plain sentence that belongs to no finding, such as a hint that did not fit.
- `{type:"preview", key, label, width, height, rgba:ArrayBuffer}`: a picture to show, transferred.
- `{type:"question", id, topic, text, why, kind, options:[{value,label,detail?,preview?,audio?}], suggested}`:
  `kind` is `choice|number`; with `number` the options are only proposals. `preview` is `{width,height,rgba}`; `audio` is a WAV ArrayBuffer to listen to.
  The engine goes on with `suggested`, and a later answer makes it redo only what depends on it.
- `{type:"result", status:"recovered"|"partly"|"identified"|"nothing", report, files:[{name, mime, size, file:File, saved?:bool}], missing?}`
  `saved` files are where the user wanted them already. If that place could not be written, the file comes without it.
  `missing` is `sound` or `pictures` if that part is there but could not be solved (`status` is then `partly`). The page plays
  the first file it can. An answer that changes the value in use after `result` always leads to `progress` and a new `result`,
  even if the two crossed; any other answer does not. The files of the older result stop working with the new one.
  In `report`, `audio` is the first sound track; `more_audio` lists the others and is only there if there are any.
- `{type:"error", text, detail}`: `text` is for people, `detail` for a bug report.

Questions are only asked when the answer changes the result and the data does not decide it. Topics so far: `tracks`, `channels`, `rate`,
`fps`, `colour` (chroma_qp) and `contrast` (init_qp).

## In the Windows program
`gui/` shows this page at `https://uncorrupt.example/`, an address that only exists inside the program; `app.js` recognises it and
loads `window.js`. `worker.js` runs there unchanged, with `gui/page/engine.js` in place of the WebAssembly engine. `window.js` passes
its requests on to the program as lines of text (`start`, `again`, `stop`, then `name=value`), with the chosen files as WebView2
file objects, of which the program only takes the path. The answers are the messages above, wrapped as `{run, message}`; `rgba` and `audio` are
addresses to fetch instead of buffers, and `done` carries the report and the results. In `result`, `file` is `{size, url, folder}`.
