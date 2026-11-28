// The origin private file system (https://fs.spec.whatwg.org/): navigator.storage.getDirectory and its handles. Its entries are kept in an IndexedDB database of the origin,
// one record each by their path (a file's bytes as an ArrayBuffer: the database keeps no Blob on disk), so they are there the next time. A handle cannot be sent in a message or stored.
(() => {
  "use strict";
  if (typeof indexedDB === "undefined" || typeof StorageManager !== "function" || !isSecureContext || typeof globalThis.FileSystemHandle === "function") return;

  const DATABASE = "__solar-opfs";
  let opening = null;
  const database = () => opening || (opening = new Promise((resolve, reject) => {
    const request = indexedDB.open(DATABASE, 1);
    request.onupgradeneeded = () => request.result.createObjectStore("e");
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => { opening = null; reject(request.error); };
  }));
  const store = async (mode, run) => {
    const transaction = (await database()).transaction("e", mode);
    return new Promise((resolve, reject) => {
      const request = run(transaction.objectStore("e"));
      transaction.oncomplete = () => resolve(request && request.result);
      transaction.onerror = transaction.onabort = () => reject(transaction.error);
    });
  };
  const get = (path) => store("readonly", (s) => s.get(path));
  const put = (path, entry) => store("readwrite", (s) => s.put(entry, path));
  const under = (path) => IDBKeyRange.bound(path + "/", path + "0", false, true);  // ("0" is the character after "/")
  const keysUnder = (path) => store("readonly", (s) => s.getAllKeys(under(path)));

  // (One change at a time, in the order asked.)
  let queue = Promise.resolve();
  const inTurn = (run) => {
    const result = queue.then(run, run);
    queue = result.catch(() => {});
    return result;
  };

  const gone = () => new DOMException("A requested file or directory could not be found at the time an operation was processed.", "NotFoundError");
  const mismatch = () => new DOMException("The path supplied exists, but was not an entry of requested type.", "TypeMismatchError");
  const locked = () => new DOMException("An attempt was made to modify an object where modifications are not allowed.", "NoModificationAllowedError");
  const named = (name) => {
    const text = String(name);
    if (text === "" || text === "." || text === ".." || text.includes("/") || text.includes("\\")) throw new TypeError("Name is not allowed.");
    return text;
  };
  const locks = new Map();  // path -> the writables ("shared") or the one access handle ("exclusive") open on it
  const lockedAt = (path) => Array.from(locks.keys()).some((held) => held === path || held.startsWith(path + "/"));
  const lock = (path, kind) => {
    const held = locks.get(path);
    if (held && (kind === "exclusive" || held.kind === "exclusive")) throw locked();
    if (held) held.count++;
    else locks.set(path, { kind, count: 1 });
    return () => { const now = locks.get(path); if (now && --now.count === 0) locks.delete(path); };
  };

  const token = Symbol("opfs");
  const paths = new WeakMap();
  const pathOf = (handle) => {
    const path = paths.get(handle);
    if (path === undefined) throw new TypeError("Illegal invocation");
    return path;
  };
  const nameOf = (path) => path.slice(path.lastIndexOf("/") + 1);
  const exists = async (path, kind) => {
    if (path === "") return { kind: "directory" };
    const entry = await get(path);
    if (!entry) throw gone();
    if (kind && entry.kind !== kind) throw mismatch();
    return entry;
  };

  const handle = (Interface, path) => {
    const made = new Interface(token);
    paths.set(made, path);
    return made;
  };

  class FileSystemHandle {
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); }
    get kind() { return this instanceof FileSystemDirectoryHandle ? "directory" : "file"; }
    get name() { return nameOf(pathOf(this)); }
    async isSameEntry(other) { return other instanceof FileSystemHandle && pathOf(other) === pathOf(this) && other.kind === this.kind; }
    async queryPermission() { return "granted"; }
    async requestPermission() { return "granted"; }
    remove(options) { return removeAt(pathOf(this), !!(options && options.recursive), this.kind); }
    // move(name), move(directory) or move(directory, name): the entry, and what is in it, goes to its new place, and the handle with it.
    move(first, second) {
      let from, to, parent;
      try {
        from = pathOf(this);
        const directory = first instanceof FileSystemDirectoryHandle;
        parent = directory ? pathOf(first) : from.slice(0, from.lastIndexOf("/"));
        const name = directory ? (second === undefined ? nameOf(from) : named(second)) : named(first);
        to = parent + "/" + name;
        if (from === "") throw locked();
      } catch (e) { return Promise.reject(e); }
      const kind = this.kind;
      return inTurn(async () => {
        const entry = await exists(from, kind);
        await exists(parent, "directory");
        if (to === from) return;
        if (to.startsWith(from + "/")) throw new DOMException("A directory cannot be moved into itself.", "InvalidModificationError");
        if (lockedAt(from) || lockedAt(to)) throw locked();
        const there = await get(to);
        if (there && (there.kind !== "file" || kind !== "file")) throw new DOMException("There is an entry of that name already.", "InvalidModificationError");
        const inside = await keysUnder(from);
        const entries = [];
        for (const key of inside) entries.push([key, await get(key)]);
        await store("readwrite", (s) => {
          s.put(entry, to);
          for (const [key, value] of entries) { s.put(value, to + key.slice(from.length)); s.delete(key); }
          return s.delete(from);
        });
        paths.set(this, to);
      });
    }
  }

  const removeAt = (path, recursive, kind) => inTurn(async () => {
    if (path !== "") await exists(path, kind);
    if (lockedAt(path) || (path === "" && locks.size)) throw locked();
    const inside = await keysUnder(path);
    if (inside.length && !recursive) throw new DOMException("The object can not be modified in this way.", "InvalidModificationError");
    await store("readwrite", (s) => { s.delete(under(path)); return path === "" ? null : s.delete(path); });
  });

  const child = (directory, name, create, kind) => {
    let parent, checked;
    try { parent = pathOf(directory); checked = named(name); } catch (e) { return Promise.reject(e); }
    const path = parent + "/" + checked;
    return inTurn(async () => {
      await exists(parent, "directory");
      const entry = await get(path);
      if (entry && entry.kind !== kind) throw mismatch();
      if (!entry) {
        if (!create) throw gone();
        await put(path, kind === "file" ? { kind, data: new ArrayBuffer(0), modified: Date.now() } : { kind });
      }
      return handle(kind === "file" ? FileSystemFileHandle : FileSystemDirectoryHandle, path);
    });
  };

  class FileSystemDirectoryHandle extends FileSystemHandle {
    getFileHandle(name, options) { return child(this, name, !!(options && options.create), "file"); }
    getDirectoryHandle(name, options) { return child(this, name, !!(options && options.create), "directory"); }
    removeEntry(name, options) {
      let path;
      try { path = pathOf(this) + "/" + named(name); } catch (e) { return Promise.reject(e); }
      return removeAt(path, !!(options && options.recursive));
    }
    async resolve(other) {
      const base = pathOf(this), at = pathOf(other);
      if (at === base) return [];
      return at.startsWith(base + "/") ? at.slice(base.length + 1).split("/") : null;
    }
    async *entries() {
      const base = pathOf(this);
      await exists(base, "directory");
      for (const key of await keysUnder(base)) {
        const rest = key.slice(base.length + 1);
        if (rest.includes("/")) continue;
        const entry = await get(key);
        if (entry) yield [rest, handle(entry.kind === "file" ? FileSystemFileHandle : FileSystemDirectoryHandle, key)];
      }
    }
    async *keys() { for await (const [name] of this.entries()) yield name; }
    async *values() { for await (const [, value] of this.entries()) yield value; }
  }
  Object.defineProperty(FileSystemDirectoryHandle.prototype, Symbol.asyncIterator, { value: FileSystemDirectoryHandle.prototype.entries, writable: true, configurable: true });

  const typeOf = (name) => {
    const types = { txt: "text/plain", html: "text/html", css: "text/css", js: "text/javascript", json: "application/json", png: "image/png", jpg: "image/jpeg", jpeg: "image/jpeg", gif: "image/gif", webp: "image/webp", svg: "image/svg+xml", pdf: "application/pdf", mp3: "audio/mpeg", mp4: "video/mp4", webm: "video/webm", wasm: "application/wasm" };
    const dot = name.lastIndexOf(".");
    return dot < 0 ? "" : types[name.slice(dot + 1).toLowerCase()] || "";
  };

  class FileSystemFileHandle extends FileSystemHandle {
    async getFile() {
      const path = pathOf(this), entry = await inTurn(() => exists(path, "file"));
      return new File([entry.data], nameOf(path), { type: typeOf(path), lastModified: entry.modified });
    }
    async createWritable(options) {
      const path = pathOf(this), entry = await inTurn(() => exists(path, "file"));
      const release = lock(path, "shared");
      let data = new Uint8Array(options && options.keepExistingData ? entry.data.slice(0) : 0), position = 0;
      const resize = (size) => {
        const next = new Uint8Array(size);
        next.set(data.subarray(0, Math.min(size, data.length)));
        data = next;
      };
      const index = (value, what) => {
        const n = Number(value);
        if (!Number.isFinite(n) || n < 0) throw new TypeError("A bad " + what + ".");
        return Math.trunc(n);
      };
      const syntax = (why) => new DOMException(why, "SyntaxError");
      const write = async (chunk) => {
        if (chunk === null || chunk === undefined) throw new TypeError("There is nothing to write.");
        if (typeof chunk === "object" && !(chunk instanceof Blob) && !(chunk instanceof ArrayBuffer) && !ArrayBuffer.isView(chunk)) {
          if (chunk.type === "seek") {
            if (chunk.position === undefined || chunk.position === null) throw syntax("seek needs a position.");
            position = index(chunk.position, "position");
            return;
          }
          if (chunk.type === "truncate") {
            if (chunk.size === undefined || chunk.size === null) throw syntax("truncate needs a size.");
            const size = index(chunk.size, "size");
            resize(size);
            position = Math.min(position, size);
            return;
          }
          if (chunk.type !== "write") throw new TypeError("A bad write type.");
          if (chunk.data === undefined) throw syntax("write needs data.");
          if (chunk.data === null) throw new TypeError("The data is null.");
          if (chunk.position !== undefined && chunk.position !== null) position = index(chunk.position, "position");
          chunk = chunk.data;
        }
        const bytes = chunk instanceof Blob ? new Uint8Array(await chunk.arrayBuffer())
          : chunk instanceof ArrayBuffer ? new Uint8Array(chunk.slice(0))
          : ArrayBuffer.isView(chunk) ? new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength)
          : new TextEncoder().encode(String(chunk));
        if (position + bytes.length > data.length) resize(position + bytes.length);
        data.set(bytes, position);
        position += bytes.length;
      };
      return new FileSystemWritableFileStream(token, {
        write: (chunk) => write(chunk).catch((e) => { release(); throw e; }),
        close: () => inTurn(async () => {
          try {
            await exists(path, "file");
            await put(path, { kind: "file", data: data.slice().buffer, modified: Date.now() });
          } finally { release(); }
        }),
        abort: () => release(),
      });
    }
  }

  class FileSystemWritableFileStream extends WritableStream {
    constructor(t, sink) {
      if (t !== token) throw new TypeError("Illegal constructor");
      super(sink);
    }
    #through(chunk) {
      let writer;
      try { writer = this.getWriter(); } catch (e) { return Promise.reject(e); }
      const done = writer.write(chunk);
      writer.releaseLock();
      return done;
    }
    write(data) { return this.#through(data); }
    seek(position) { return this.#through({ type: "seek", position }); }
    truncate(size) { return this.#through({ type: "truncate", size }); }
  }

  // The synchronous handle (a dedicated worker's): the file is held in memory while it is open, and written back at flush and close.
  if (typeof DedicatedWorkerGlobalScope === "function" && globalThis instanceof DedicatedWorkerGlobalScope) {
    class FileSystemSyncAccessHandle {
      #data; #size; #at = 0; #path; #release; #closed = false; #changed = false;
      constructor(t, path, bytes, release) {
        if (t !== token) throw new TypeError("Illegal constructor");
        this.#path = path; this.#data = bytes; this.#size = bytes.length; this.#release = release;
      }
      #open() { if (this.#closed) throw new DOMException("The access handle was already closed.", "InvalidStateError"); }
      #room(size) {
        if (size <= this.#data.length) return;
        const next = new Uint8Array(Math.max(size, this.#data.length * 2, 4096));
        next.set(this.#data.subarray(0, this.#size));
        this.#data = next;
      }
      #view(buffer) { return ArrayBuffer.isView(buffer) ? new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength) : new Uint8Array(buffer); }
      read(buffer, options) {
        this.#open();
        const to = this.#view(buffer), from = options && options.at !== undefined ? Number(options.at) : this.#at;
        const count = Math.max(0, Math.min(to.length, this.#size - from));
        to.set(this.#data.subarray(from, from + count));
        this.#at = from + count;
        return count;
      }
      write(buffer, options) {
        this.#open();
        const bytes = this.#view(buffer), from = options && options.at !== undefined ? Number(options.at) : this.#at;
        this.#room(from + bytes.length);
        this.#data.set(bytes, from);
        this.#size = Math.max(this.#size, from + bytes.length);
        this.#at = from + bytes.length;
        this.#changed = true;
        return bytes.length;
      }
      truncate(size) {
        this.#open();
        const next = Number(size);
        this.#room(next);
        if (next < this.#size) this.#data.fill(0, next, this.#size);
        this.#size = next;
        this.#at = Math.min(this.#at, next);
        this.#changed = true;
      }
      getSize() { this.#open(); return this.#size; }
      #save() {
        if (!this.#changed) return Promise.resolve();
        this.#changed = false;
        const bytes = this.#data.slice(0, this.#size).buffer;
        return inTurn(() => put(this.#path, { kind: "file", data: bytes, modified: Date.now() }));
      }
      flush() { this.#open(); this.#save(); }
      close() {
        if (this.#closed) return;
        this.#closed = true;
        this.#save().finally(this.#release);
      }
    }
    Object.defineProperty(FileSystemFileHandle.prototype, "createSyncAccessHandle", {
      value: async function createSyncAccessHandle() {
        const path = pathOf(this), entry = await inTurn(() => exists(path, "file"));
        const release = lock(path, "exclusive");
        return new FileSystemSyncAccessHandle(token, path, new Uint8Array(entry.data.slice(0)), release);
      },
      writable: true, configurable: true,
    });
    Object.defineProperty(globalThis, "FileSystemSyncAccessHandle", { value: FileSystemSyncAccessHandle, writable: true, configurable: true });
  }

  Object.defineProperty(StorageManager.prototype, "getDirectory", { value: function getDirectory() { return Promise.resolve(handle(FileSystemDirectoryHandle, "")); }, writable: true, configurable: true });
  for (const Interface of [FileSystemHandle, FileSystemDirectoryHandle, FileSystemFileHandle, FileSystemWritableFileStream]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
