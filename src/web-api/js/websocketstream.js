// WebSocketStream (https://websockets.spec.whatwg.org/#websocketstream): a WebSocket whose messages are streams. (The socket gives no way to hold the server back: what is not
// read yet waits in the stream.)
(() => {
  "use strict";
  if (typeof WebSocket !== "function" || typeof ReadableStream !== "function" || "WebSocketStream" in globalThis) return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });

  class WebSocketError extends DOMException {
    constructor(message = "", init = {}) {
      super(message, "WebSocketError");
      let code = init.closeCode === undefined ? null : Number(init.closeCode);
      const reason = init.reason === undefined ? "" : String(init.reason);
      if (reason && code === null) code = 1000;
      Object.defineProperties(this, { closeCode: { value: code, enumerable: true }, reason: { value: reason, enumerable: true } });
    }
  }
  class WebSocketStream {
    #socket; #url; #opened; #closed;
    constructor(url, options = {}) {
      if (options.signal && options.signal.aborted) {
        this.#url = String(url);
        this.#opened = Promise.reject(options.signal.reason);
        this.#closed = Promise.reject(options.signal.reason);
        this.#opened.catch(() => {}); this.#closed.catch(() => {});
        return;
      }
      const socket = this.#socket = new WebSocket(url, options.protocols || []);
      socket.binaryType = "arraybuffer";
      this.#url = socket.url;
      let opened, openFailed, closed, closeFailed, input, done = false;
      this.#opened = new Promise((resolve, reject) => { opened = resolve; openFailed = reject; });
      this.#closed = new Promise((resolve, reject) => { closed = resolve; closeFailed = reject; });
      this.#opened.catch(() => {}); this.#closed.catch(() => {});
      const abort = () => socket.close();
      if (options.signal) options.signal.addEventListener("abort", abort, { once: true });
      const readable = new ReadableStream({
        start: (controller) => { input = controller; },
        cancel: () => this.close(),
      });
      socket.onmessage = (event) => { if (!done) input.enqueue(typeof event.data === "string" ? event.data : new Uint8Array(event.data)); };
      socket.onopen = () => {
        if (options.signal) options.signal.removeEventListener("abort", abort);
        const writable = new WritableStream({
          write: (chunk) => { socket.send(typeof chunk === "string" || ArrayBuffer.isView(chunk) || chunk instanceof ArrayBuffer ? chunk : String(chunk)); },
          close: () => this.close(),
          abort: () => this.close(),
        });
        opened({ readable, writable, extensions: socket.extensions, protocol: socket.protocol });
      };
      socket.onclose = (event) => {
        done = true;
        const error = new WebSocketError("WebSocket connection closed", { closeCode: event.code === 1005 || event.code === 1006 ? undefined : event.code, reason: event.reason });
        if (event.wasClean) { try { input.close(); } catch (e) { /* cancelled */ } closed({ closeCode: event.code, reason: event.reason }); }
        else { try { input.error(error); } catch (e) { /* cancelled */ } closeFailed(error); }
        openFailed(options.signal && options.signal.aborted ? options.signal.reason : error);
      };
    }
    get url() { return this.#url; }
    get opened() { return this.#opened; }
    get closed() { return this.#closed; }
    close(info = {}) { if (this.#socket) this.#socket.close(info.closeCode === undefined ? (info.reason ? 1000 : undefined) : info.closeCode, info.reason); }
  }
  for (const [name, C] of [["WebSocketError", WebSocketError], ["WebSocketStream", WebSocketStream]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  }
})();
