// Picture-in-Picture (https://w3c.github.io/picture-in-picture/): one video of the browser is shown in a small window over the others, which the program makes (__solarPip). What
// is done there (closed, clicked, resized) comes back. Without the native (the tests' programs) there is none: pictureInPictureEnabled stays false.
(() => {
  "use strict";
  const pip = globalThis.__solarPip, register = globalThis.__solarPipRegister;
  delete globalThis.__solarPip;
  delete globalThis.__solarPipRegister;
  if (typeof pip !== "function" || typeof document === "undefined" || typeof HTMLVideoElement !== "function") return;

  const token = Symbol("pip");
  let element = null, view = null, usedActivation = null, watching = null;

  class PictureInPictureWindow extends EventTarget {
    #width = 0; #height = 0; #onresize = null;
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); super(); }
    get width() { return this === view ? this.#width : 0; }
    get height() { return this === view ? this.#height : 0; }
    get onresize() { return this.#onresize; }
    set onresize(f) {
      if (!this.#onresize) this.addEventListener("resize", (e) => { if (this.#onresize) this.#onresize(e); });
      this.#onresize = typeof f === "function" ? f : null;
    }
    static size(target, width, height) { const changed = target.#width !== width || target.#height !== height; target.#width = width; target.#height = height; return changed; }
  }
  class PictureInPictureEvent extends Event {
    #window;
    constructor(type, init) {
      if (!init || !(init.pictureInPictureWindow instanceof PictureInPictureWindow)) throw new TypeError("Failed to construct 'PictureInPictureEvent': required member pictureInPictureWindow is undefined.");
      super(type, init);
      this.#window = init.pictureInPictureWindow;
    }
    get pictureInPictureWindow() { return this.#window; }
  }

  const leave = () => {
    if (!element) return;
    const left = element, window_ = view;
    element = null;
    view = null;
    clearInterval(watching);
    left.removeEventListener("loadstart", again);
    pip(null);
    setTimeout(() => left.dispatchEvent(new PictureInPictureEvent("leavepictureinpicture", { bubbles: true, pictureInPictureWindow: window_ })), 0);
  };
  const again = () => { if (element) pip(element, heard); };
  const heard = (what, width, height) => {
    if (!element) return;
    if (what === "close") { const closed = element; leave(); closed.pause(); }
    else if (what === "back") leave();
    else if (what === "mute") element.muted = !element.muted;
    else if (what === "seek") { if (Number.isFinite(element.duration)) element.currentTime = element.duration * width / 1000; }
    else if (what === "toggle") { if (element.paused) element.play().catch(() => {}); else element.pause(); }
    else if (what === "resize" && PictureInPictureWindow.size(view, width, height)) view.dispatchEvent(new Event("resize"));
  };

  const request = (video) => {
    const refused = (why, name) => Promise.reject(new DOMException("Failed to execute 'requestPictureInPicture' on 'HTMLVideoElement': " + why, name));
    if (video.hasAttribute("disablepictureinpicture")) return refused("\"disablePictureInPicture\" attribute is present.", "InvalidStateError");
    if (video.readyState === 0) return refused("Metadata for the video element are not loaded yet.", "InvalidStateError");
    if (!video.videoWidth) return refused("The video element has no video track.", "InvalidStateError");
    if (video === element) return Promise.resolve(view);
    // (A user's own action, and one for each window opened; a page that already has one may move it.)
    if (!element) {
      const did = document[Symbol.for("solar.activation")];
      if (typeof did !== "number" || performance.now() - did > 5000 || did === usedActivation) return refused("Must be handling a user gesture.", "NotAllowedError");
      usedActivation = did;
    }
    leave();
    if (!pip(video, heard, video.videoWidth, video.videoHeight, document.title)) return refused("The window could not be made.", "NotSupportedError");
    element = video;
    view = new PictureInPictureWindow(token);
    // (As the window opens: its longer side 480. The program says what it came to.)
    const shape = video.videoHeight / video.videoWidth;
    if (shape > 1) PictureInPictureWindow.size(view, Math.round(480 / shape), 480);
    else PictureInPictureWindow.size(view, 480, Math.round(480 * shape));
    video.addEventListener("loadstart", again);
    // (A video taken out of the document leaves the window.)
    watching = setInterval(() => { if (element && !element.isConnected) leave(); }, 250);
    const window_ = view;
    return Promise.resolve().then(() => {
      video.dispatchEvent(new PictureInPictureEvent("enterpictureinpicture", { bubbles: true, pictureInPictureWindow: window_ }));
      return window_;
    });
  };

  // The button the program shows over a video under the pointer, whatever the page has drawn over it (a site with controls of its own has no way to the window else).
  if (typeof register === "function" && window === window.top) {
    let found = null;
    const takes = (video) => video.readyState > 0 && video.videoWidth > 0 && video !== element && !video.hasAttribute("disablepictureinpicture");
    const videoAt = (root, x, y) => {
      for (const at of root.elementsFromPoint(x, y)) {
        if (at.localName === "video") return at;
        if (at.shadowRoot && at.shadowRoot !== root && at.shadowRoot.elementsFromPoint) {
          const inside = videoAt(at.shadowRoot, x, y);
          if (inside) return inside;
        }
      }
      return null;
    };
    register((op, x, y) => {
      if (op === 1) {
        if (!found || !takes(found)) return null;
        // (The press of the program's button is the user's own.)
        document[Symbol.for("solar.activation")] = performance.now();
        found.requestPictureInPicture().catch(() => {});
        return null;
      }
      found = null;
      const video = videoAt(document, x, y);
      if (!video || !takes(video)) return null;
      const r = video.getBoundingClientRect();
      const left = Math.max(0, r.left), top = Math.max(0, r.top), width = Math.min(innerWidth, r.right) - left, height = Math.min(innerHeight, r.bottom) - top;
      // (Not for the small ones: a thumbnail that plays, a decoration.)
      if (width < 200 || height < 140) return null;
      found = video;
      return [left, top, width, height];
    });
  }

  const define = (target, name, descriptor) => Object.defineProperty(target, name, { enumerable: true, configurable: true, ...descriptor });
  define(HTMLVideoElement.prototype, "requestPictureInPicture", { value: function requestPictureInPicture() { return request(this); }, writable: true });
  define(HTMLVideoElement.prototype, "disablePictureInPicture", {
    get() { return this.hasAttribute("disablepictureinpicture"); },
    set(v) { this.toggleAttribute("disablepictureinpicture", !!v); if (v && this === element) leave(); },
  });
  for (const name of ["enterpictureinpicture", "leavepictureinpicture"]) {
    const slot = Symbol(name);
    define(HTMLVideoElement.prototype, "on" + name, {
      get() { return this[slot] || null; },
      set(f) {
        if (this[slot] === undefined) this.addEventListener(name, (e) => { if (this[slot]) this[slot](e); });
        this[slot] = typeof f === "function" ? f : null;
      },
    });
  }
  define(Document.prototype, "pictureInPictureEnabled", { get() { return true; } });
  define(Document.prototype, "pictureInPictureElement", { get() { return element && element.ownerDocument === this ? element : null; } });
  if (typeof ShadowRoot === "function") define(ShadowRoot.prototype, "pictureInPictureElement", { get() { return element && element.getRootNode() === this ? element : null; } });
  define(Document.prototype, "exitPictureInPicture", {
    value: function exitPictureInPicture() {
      if (!element) return Promise.reject(new DOMException("There is no Picture-in-Picture element in this document.", "InvalidStateError"));
      leave();
      return Promise.resolve();
    }, writable: true,
  });
  for (const Interface of [PictureInPictureWindow, PictureInPictureEvent]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
