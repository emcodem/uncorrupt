// The browser's side of file access, for emcc's --js-library. Works inside a dedicated worker only.
// Input: File objects read in pieces with FileReaderSync. Output: a folder "/out" in Emscripten's file system whose files
// live in the browser's private storage (OPFS) or, where that is refused, in memory outside the WebAssembly heap. One of them
// can go straight to a place on the disk that the user has chosen (web/saver.js).
//
// Module.browserFiles (needs -sEXPORTED_RUNTIME_METHODS=browserFiles):
//   add(file)            number for BrowserFile in C++
//   await prepare(n)     before the C++ code runs: opens n places in private storage, as C++ code cannot wait for one.
//                        Returns how many it got. Files made in /out beyond that number go to memory
//   await aim(name, to)  after prepare(), for one run: the file of that name goes to `to`, a FileSystemFileHandle. False if this
//                        browser cannot do that; the file is then stored like the others
//   await finish(keep)   [{name, file, stored, saved}] of all files in /out; closes them. Then prepare() again for the next run.
//                        The files of the finish() before stop working. Without keep the chosen place stays as it was.
//                        `lost` on the array: the file at the chosen place could not be finished
//   await discard()      throws away everything written so far. Files from finish() stop working too
addToLibrary({
  $browserFiles__deps: ['$FS', '$OUT_FS'],
  $browserFiles__postset: "FS.mkdir('/out'); FS.mount(OUT_FS, {}, '/out');",
  $browserFiles: {
    inputs: new Map(),
    next: 1,
    reader: null,
    folder: null,               // of this worker in private storage
    release: null,
    count: 0,
    last: [],                   // names in private storage of what finish() returned
    add(file) {
      browserFiles.reader ??= new FileReaderSync();
      browserFiles.inputs.set(browserFiles.next, file);
      return browserFiles.next++;
    },
    async open() {
      // Folders of closed pages are removed. A page that is still there holds the lock with the folder's name.
      const root = await navigator.storage.getDirectory(), prefix = 'uncorrupt-';
      const held = new Set((await navigator.locks.query()).held.map(l => l.name));
      const old = [];
      for await (const name of root.keys()) if (name.startsWith(prefix) && !held.has(name)) old.push(name);
      for (const name of old) await root.removeEntry(name, { recursive: true }).catch(() => {});
      const name = prefix + crypto.randomUUID();
      await new Promise((ok, fail) => navigator.locks.request(name, () => new Promise(r => { browserFiles.release = r; ok(); })).catch(fail));
      browserFiles.folder = await root.getDirectoryHandle(name, { create: true });
    },
    async prepare(n) {
      try {
        if (!browserFiles.folder) await browserFiles.open();
        while (OUT_FS.free.length < n) {
          const handle = await browserFiles.folder.getFileHandle(String(browserFiles.count++), { create: true });
          OUT_FS.free.push(new OUT_FS.Stored(handle, await handle.createSyncAccessHandle()));
        }
      } catch (e) { console.warn('no private storage, results stay in memory:', e); }
      return OUT_FS.free.length;
    },
    async aim(name, to) {
      const place = new OUT_FS.Chosen(name, to);
      try { await place.open(await browserFiles.folder.getFileHandle('counter' + browserFiles.count++, { create: true })); } catch (e) {
        console.warn('cannot write to the chosen place:', e);
        place.close();
        return false;
      }
      OUT_FS.chosen = place;
      return true;
    },
    async finish(keep = true) {
      const out = [], old = browserFiles.last;
      browserFiles.last = [];
      if (OUT_FS.chosen) await OUT_FS.chosen.give();      // nothing was written to it
      OUT_FS.chosen = null;
      for (const [name, node] of Object.entries(OUT_FS.root.contents)) {
        const stored = node.store instanceof OUT_FS.Stored, saved = node.store instanceof OUT_FS.Chosen;
        if (saved && !keep) await node.store.give();
        else try { out.push({ name, file: await node.store.file(name), stored, saved }); } catch (e) {
          if (!saved) throw e;                              // for example another program holds the place
          console.warn('cannot finish the file at the chosen place:', e);
          await node.store.give();
          out.lost = true;
        }
        if (stored) browserFiles.last.push(node.store.handle.name);
        FS.destroyNode(node);
      }
      OUT_FS.root.contents = {};
      for (const name of old) await browserFiles.folder.removeEntry(name).catch(() => {});
      return out;
    },
    async discard() {
      for (const node of Object.values(OUT_FS.root.contents)) { node.store.close(); FS.destroyNode(node); }
      OUT_FS.root.contents = {};
      for (const s of OUT_FS.free.splice(0)) s.close();
      OUT_FS.chosen?.close();
      OUT_FS.chosen = null;
      if (!browserFiles.folder) return;
      const root = await navigator.storage.getDirectory(), name = browserFiles.folder.name;
      browserFiles.folder = null; browserFiles.last = [];
      browserFiles.release();
      await root.removeEntry(name, { recursive: true }).catch(() => {});
    },
  },

  $OUT_FS__deps: ['$FS'],
  $OUT_FS: {
    root: null,
    free: [],
    chosen: null,               // until the file it is meant for is made
    // Both kinds: size, read(view, at) and write(view, at) returning the number of bytes, resize(size), file(name), close()
    Stored: class {
      constructor(handle, access) { this.handle = handle; this.access = access; this.size = 0; }
      read(view, at) { return this.access.read(view, { at }); }
      write(view, at) { const n = this.access.write(view, { at }); this.size = Math.max(this.size, at + n); return n; }
      resize(size) { this.access.truncate(size); this.size = size; }
      async file(name) { this.access.flush(); this.access.close(); return new File([await this.handle.getFile()], name); }
      close() { this.access.close(); }
    },
    Memory: class {
      constructor() { this.parts = []; this.size = 0; }
      each(view, at, f) {
        const step = 1 << 22;
        for (let done = 0; done < view.length;) {
          const i = Math.floor((at + done) / step), from = (at + done) % step, n = Math.min(view.length - done, step - from);
          while (this.parts.length <= i) this.parts.push(new Uint8Array(step));
          f(this.parts[i].subarray(from, from + n), view.subarray(done, done + n));
          done += n;
        }
        return view.length;
      }
      read(view, at) { return this.each(view.subarray(0, Math.max(0, Math.min(view.length, this.size - at))), at, (part, v) => v.set(part)); }
      write(view, at) { this.each(view, at, (part, v) => part.set(v)); this.size = Math.max(this.size, at + view.length); return view.length; }
      resize(size) {
        const step = 1 << 22;
        if (size < this.size) { this.parts.length = Math.ceil(size / step); if (size % step) this.parts.at(-1).fill(0, size % step); }
        else if (size) this.each(new Uint8Array(1), size - 1, () => {});
        this.size = size;
      }
      async file(name) {
        const step = 1 << 22, n = Math.ceil(this.size / step);
        return new File(this.parts.slice(0, n).map((p, i) => i < n - 1 ? p : p.subarray(0, this.size - i * step)), name);
      }
      close() { this.parts = []; }
    },
    Chosen: class {
      constructor(name, to) { this.name = name; this.to = to; this.size = this.sent = this.start = this.fill = 0; }
      ask(m) {
        return new Promise((ok, fail) => {
          this.worker.onmessage = ({ data }) => data.error ? fail(Error(data.error)) : ok();
          this.worker.onerror = e => fail(Error(e.message || 'saver.js'));
          this.worker.postMessage(m);
        });
      }
      async open(file) {
        this.counter = await file.createSyncAccessHandle({ mode: 'readwrite-unsafe' });
        this.counter.write(new Float64Array(1), { at: 0 });
        this.worker = new Worker('saver.js', { type: 'module' });
        await this.ask({ type: 'open', to: this.to, counter: file });
      }
      done() {
        const n = new Float64Array(1);
        this.counter.read(n, { at: 0 });
        if (n[0] < 0) throw new DOMException('writing to the chosen place failed', 'QuotaExceededError');
        return n[0];
      }
      send() {
        if (!this.fill) return;
        const data = this.part.slice(0, this.fill);
        this.worker.postMessage({ type: 'write', at: this.start, data }, [data.buffer]);
        this.sent += this.fill;
        this.fill = 0;
        while (this.sent - this.done() > (64 << 20)) {}      // the disk is behind
      }
      read() { throw new DOMException('not for reading', 'NotSupportedError'); }
      write(view, at) {
        this.part ??= new Uint8Array(4 << 20);
        for (let i = 0; i < view.length;) {
          if (this.fill === this.part.length || at + i !== this.start + this.fill) this.send();
          if (!this.fill) this.start = at + i;
          const n = Math.min(view.length - i, this.part.length - this.fill);
          this.part.set(view.subarray(i, i + n), this.fill);
          this.fill += n; i += n;
        }
        this.size = Math.max(this.size, at + view.length);
        return view.length;
      }
      resize(size) { this.send(); this.worker.postMessage({ type: 'resize', size }); this.size = size; }
      async file() { this.send(); await this.ask({ type: 'close' }); const file = await this.to.getFile(); this.close(); return file; }
      async give() { await this.ask({ type: 'abort' }).catch(() => {}); this.close(); }
      close() { this.worker?.terminate(); this.counter?.close(); }
    },
    mount() {
      const node = FS.createNode(null, '/', {{{ cDefs.S_IFDIR | 0o777 }}}, 0);
      node.node_ops = OUT_FS.node_ops; node.stream_ops = {}; node.contents = {};
      return OUT_FS.root = node;
    },
    guard(f) {
      try { return f(); } catch (e) {
        console.error('private storage:', e);
        throw new FS.ErrnoError(e.name === 'QuotaExceededError' ? {{{ cDefs.ENOSPC }}} : {{{ cDefs.EIO }}});
      }
    },
    node_ops: {
      getattr(node) {
        const size = node.store ? node.store.size : 4096, time = new Date(node.mtime);
        return { dev: 1, ino: node.id, mode: node.mode, nlink: 1, uid: 0, gid: 0, rdev: 0, size, atime: time, mtime: time, ctime: time, blksize: 4096, blocks: Math.ceil(size / 4096) };
      },
      setattr(node, attr) {
        if (attr.mode != null) node.mode = attr.mode;
        if (attr.size != null && node.store) OUT_FS.guard(() => node.store.resize(attr.size));
      },
      lookup() { throw new FS.ErrnoError({{{ cDefs.ENOENT }}}); },
      mknod(parent, name, mode) {
        if (!FS.isFile(mode)) throw new FS.ErrnoError({{{ cDefs.EPERM }}});
        const node = FS.createNode(parent, name, mode, 0);
        node.node_ops = OUT_FS.node_ops; node.stream_ops = OUT_FS.stream_ops; node.mtime = Date.now();
        if (OUT_FS.chosen?.name === name) { node.store = OUT_FS.chosen; OUT_FS.chosen = null; }
        else node.store = OUT_FS.free.shift() || new OUT_FS.Memory();
        return parent.contents[name] = node;
      },
      rename(node, folder, name) {
        const there = folder.contents[name];
        if (there && there !== node) OUT_FS.drop(there.store);
        delete node.parent.contents[node.name];
        folder.contents[name] = node;
        node.name = name;
      },
      unlink(parent, name) { OUT_FS.drop(parent.contents[name].store); delete parent.contents[name]; },
      rmdir() { throw new FS.ErrnoError({{{ cDefs.EPERM }}}); },
      symlink() { throw new FS.ErrnoError({{{ cDefs.EPERM }}}); },
      readdir(node) { return ['.', '..', ...Object.keys(node.contents)]; },
    },
    drop(store) {               // a place in private storage can be used again at once
      if (store instanceof OUT_FS.Stored) { OUT_FS.guard(() => store.resize(0)); OUT_FS.free.push(store); } else store.close();
    },
    stream_ops: {
      read(stream, buffer, offset, length, position) {
        return OUT_FS.guard(() => stream.node.store.read(buffer.subarray(offset, offset + length), position));
      },
      write(stream, buffer, offset, length, position) {
        stream.node.mtime = Date.now();
        return OUT_FS.guard(() => stream.node.store.write(buffer.subarray(offset, offset + length), position));
      },
      llseek(stream, offset, whence) {
        const at = offset + (whence === {{{ cDefs.SEEK_CUR }}} ? stream.position : whence === {{{ cDefs.SEEK_END }}} ? stream.node.store.size : 0);
        if (at < 0) throw new FS.ErrnoError({{{ cDefs.EINVAL }}});
        return at;
      },
    },
  },

  browser_file_size__deps: ['$browserFiles'],
  browser_file_size: id => browserFiles.inputs.get(id)?.size ?? -1,
  // Number of bytes read, -1 on an error: the file may be gone or changed since it was chosen
  browser_file_read__deps: ['$browserFiles'],
  browser_file_read: (id, at, to, n) => {
    try {
      const b = browserFiles.reader.readAsArrayBuffer(browserFiles.inputs.get(id).slice(at, at + n));
      HEAPU8.set(new Uint8Array(b), to);
      return b.byteLength;
    } catch (e) { console.error('reading the input:', e); return -1; }
  },
});
