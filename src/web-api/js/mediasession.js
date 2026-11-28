// Media Session (https://w3c.github.io/mediasession/): what a page says it is playing and what it can be asked to do. The program keeps it and shows it nowhere yet: no media keys
// or system player are told of it.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof navigator === "undefined" || typeof globalThis.MediaMetadata === "function") return;

  const ACTIONS = ["play", "pause", "seekbackward", "seekforward", "previoustrack", "nexttrack", "skipad", "stop", "seekto", "togglemicrophone", "togglecamera", "togglescreenshare", "hangup", "previousslide", "nextslide", "enterpictureinpicture", "voiceactivity"];
  const states = new WeakMap();
  const of = (object) => {
    const s = states.get(object);
    if (!s) throw new TypeError("Illegal invocation");
    return s;
  };
  const dictionary = (value, what) => {
    if (value === undefined || value === null) return {};
    if (typeof value !== "object" && typeof value !== "function") throw new TypeError(what + " is not an object.");
    return value;
  };

  const images = (list) => {
    if (list === undefined) return Object.freeze([]);
    return Object.freeze(Array.from(list, (item) => {
      const image = dictionary(item, "An artwork");
      if (image.src === undefined) throw new TypeError("An artwork needs a src.");
      let src;
      try { src = new URL(String(image.src), document.baseURI).href; } catch (e) { throw new TypeError("Invalid artwork URL: " + image.src); }
      return Object.freeze({ src, sizes: image.sizes === undefined ? "" : String(image.sizes), type: image.type === undefined ? "" : String(image.type) });
    }));
  };

  class ChapterInformation {
    constructor(token, init) {
      const chapter = dictionary(init, "A chapter");
      const startTime = chapter.startTime === undefined ? 0 : Number(chapter.startTime);
      if (!Number.isFinite(startTime) || startTime < 0) throw new TypeError("A chapter's startTime must be a number from 0.");
      states.set(this, { title: chapter.title === undefined ? "" : String(chapter.title), startTime, artwork: images(chapter.artwork) });
      Object.freeze(this);
    }
    get title() { return of(this).title; }
    get startTime() { return of(this).startTime; }
    get artwork() { return of(this).artwork; }
  }

  class MediaMetadata {
    constructor(init) {
      const m = dictionary(init, "MediaMetadata's init");
      const text = (v) => (v === undefined ? "" : String(v));
      states.set(this, {
        album: text(m.album), artist: text(m.artist), artwork: images(m.artwork),
        chapterInfo: Object.freeze(m.chapterInfo === undefined ? [] : Array.from(m.chapterInfo, (c) => new ChapterInformation(null, c))), title: text(m.title),
      });
    }
    get title() { return of(this).title; }
    set title(v) { of(this).title = String(v); }
    get artist() { return of(this).artist; }
    set artist(v) { of(this).artist = String(v); }
    get album() { return of(this).album; }
    set album(v) { of(this).album = String(v); }
    get artwork() { return of(this).artwork; }
    set artwork(v) { of(this).artwork = images(v); }
    get chapterInfo() { return of(this).chapterInfo; }
  }

  const token = Symbol("mediasession");
  class MediaSession {
    constructor(t) {
      if (t !== token) throw new TypeError("Illegal constructor");
      states.set(this, { metadata: null, playbackState: "none", handlers: new Map(), position: null });
    }
    get metadata() { return of(this).metadata; }
    set metadata(v) {
      if (v !== null && !(v instanceof MediaMetadata)) throw new TypeError("metadata is not a MediaMetadata.");
      of(this).metadata = v;
    }
    get playbackState() { return of(this).playbackState; }
    set playbackState(v) { if (v === "none" || v === "paused" || v === "playing") of(this).playbackState = v; }
    setActionHandler(action, handler) {
      if (arguments.length < 2) throw new TypeError("setActionHandler needs an action and a handler.");
      if (!ACTIONS.includes(String(action))) throw new TypeError("The action " + action + " is not one there is.");
      if (handler !== null && typeof handler !== "function") throw new TypeError("The handler is not a function.");
      const s = of(this);
      if (handler) s.handlers.set(String(action), handler);
      else s.handlers.delete(String(action));
    }
    setPositionState(state) {
      const s = of(this);
      const p = dictionary(state, "The position state");
      if (!Object.keys(p).length && p.duration === undefined) { s.position = null; return; }
      if (p.duration === undefined) throw new TypeError("A position state needs a duration.");
      const duration = Number(p.duration), position = p.position === undefined ? 0 : Number(p.position), rate = p.playbackRate === undefined ? 1 : Number(p.playbackRate);
      if (Number.isNaN(duration) || duration < 0) throw new TypeError("The duration must be a number from 0.");
      if (!Number.isFinite(position) || position < 0 || position > duration) throw new TypeError("The position must be from 0 to the duration.");
      if (!Number.isFinite(rate) || rate === 0) throw new TypeError("The playback rate must be a number other than 0.");
      s.position = { duration, position, playbackRate: rate };
    }
    setMicrophoneActive() { return Promise.resolve(); }
    setCameraActive() { return Promise.resolve(); }
  }

  const session = new MediaSession(token);
  Object.defineProperty(navigator, "mediaSession", { get: () => session, enumerable: true, configurable: true });
  for (const Interface of [MediaMetadata, MediaSession, ChapterInformation]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
