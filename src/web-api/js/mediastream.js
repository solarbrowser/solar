// navigator.mediaDevices (https://w3c.github.io/mediacapture-main/): getUserMedia asks the user (permissions.js) and the browser opens the camera or microphone. A camera's pictures
// are shown by a video element whose srcObject is the stream (and can be drawn into a canvas from it); a microphone's sound is heard through Web Audio's createMediaStreamSource.
// Without the natives (the tests' programs) the stub of the window script stays: there are no devices.
(() => {
  "use strict";
  const openCamera = globalThis.__solarCameraOpen, listCameras = globalThis.__solarCameraList, show = globalThis.__solarCameraShow, sizeOf = globalThis.__solarCameraSize, closeCamera = globalThis.__solarCameraClose;
  const openMicrophone = globalThis.__solarMicOpen, enableMicrophone = globalThis.__solarMicEnable;
  for (const name of ["__solarCameraOpen", "__solarCameraList", "__solarCameraShow", "__solarCameraSize", "__solarCameraClose", "__solarMicOpen", "__solarMicEnable"]) delete globalThis[name];
  if (typeof openCamera !== "function" || typeof document === "undefined") return;

  const token = Symbol("media");
  const handlers = (proto, names) => {
    for (const name of names) {
      const slot = Symbol("on" + name);
      Object.defineProperty(proto, "on" + name, {
        get() { return this[slot] || null; },
        set(f) {
          if (this[slot] === undefined) this.addEventListener(name, (e) => { if (typeof this[slot] === "function") this[slot](e); });
          this[slot] = typeof f === "function" ? f : null;
        },
        enumerable: true, configurable: true,
      });
    }
  };
  const uuid = () => crypto.randomUUID ? crypto.randomUUID() : String(Math.random()).slice(2);

  class MediaStreamTrack extends EventTarget {
    #kind; #stream; #id = uuid(); #state = "live"; #label; #enabled = true;
    constructor(t, kind, stream, label) { if (t !== token) throw new TypeError("Illegal constructor"); super(); this.#kind = kind; this.#stream = stream; this.#label = label; this.contentHint = ""; }
    get kind() { return this.#kind; }
    get id() { return this.#id; }
    get label() { return this.#label; }
    get readyState() { return this.#state; }
    get muted() { return false; }
    get enabled() { return this.#enabled; }
    set enabled(value) {
      this.#enabled = !!value;
      if (this.#kind === "audio" && this.#state === "live") enableMicrophone(this.#stream, this.#enabled);
    }
    get _stream() { return this.#stream; }
    stop() {
      if (this.#state === "ended") return;
      this.#state = "ended";
      closeCamera(this.#stream);
    }
    clone() { return new MediaStreamTrack(token, this.#kind, this.#stream, this.#label); }
    getSettings() {
      if (this.#kind === "audio") return { sampleRate: 48000, sampleSize: 16, channelCount: 1, echoCancellation: false, noiseSuppression: false, autoGainControl: false, deviceId: "" };
      const [width, height] = sizeOf(this.#stream);
      return { width, height, aspectRatio: height ? width / height : undefined, frameRate: 30, deviceId: "", facingMode: "user" };
    }
    getCapabilities() { return {}; }
    getConstraints() { return {}; }
    applyConstraints() { return Promise.resolve(); }
  }
  handlers(MediaStreamTrack.prototype, ["ended", "mute", "unmute"]);

  class MediaStream extends EventTarget {
    #id = uuid(); #tracks;
    constructor(from) {
      super();
      const list = from instanceof MediaStream ? from.getTracks() : Array.isArray(from) ? from : [];
      this.#tracks = list.filter((t) => t instanceof MediaStreamTrack);
    }
    get id() { return this.#id; }
    get active() { return this.#tracks.some((t) => t.readyState === "live"); }
    getTracks() { return this.#tracks.slice(); }
    getVideoTracks() { return this.#tracks.filter((t) => t.kind === "video"); }
    getAudioTracks() { return this.#tracks.filter((t) => t.kind === "audio"); }
    getTrackById(id) { return this.#tracks.find((t) => t.id === id) || null; }
    addTrack(track) { if (!this.#tracks.includes(track)) this.#tracks.push(track); }
    removeTrack(track) { this.#tracks = this.#tracks.filter((t) => t !== track); }
    clone() { return new MediaStream(this.#tracks.map((t) => t.clone())); }
  }
  handlers(MediaStream.prototype, ["addtrack", "removetrack"]);

  const parse = (list) => String(list).split("\n").filter(Boolean).map((line) => {
    const [kind, id, label] = line.split("\t");
    return { kind, id, label: label || "" };
  });
  const devices = () => new Promise((resolve) => listCameras((list) => resolve(parse(list))));
  const wantedDevice = (c) => c.deviceId && (typeof c.deviceId === "string" ? c.deviceId : c.deviceId.exact || c.deviceId.ideal) || "";
  // One device, allowed by the user and opened by the browser: its track.
  const capture = (kind, constraints) => {
    const wanted = wantedDevice(constraints);
    let request = String(wanted);
    if (kind === "video") {
      // (The size asked for is the most that is sent: 640 by 480 where none is asked, as browsers give.)
      const ideal = (c) => Math.round(Number(typeof c === "object" && c !== null ? c.exact || c.ideal || c.max || c.min : c) || 0);
      let width = ideal(constraints.width), height = ideal(constraints.height);
      if (!width && !height) { width = 640; height = 480; }
      else { width = width || 1920; height = height || 1080; }
      request = wanted + " " + width + " " + height;
    }
    const permissions = globalThis.__solarPermissions;
    const name = kind === "video" ? "camera" : "microphone";
    return Promise.resolve(permissions ? permissions.request(name) : "denied").then((state) => new Promise((resolve, reject) => {
      if (state !== "granted") { reject(new DOMException("Permission denied", "NotAllowedError")); return; }
      (kind === "video" ? openCamera : openMicrophone)(request, (text, ok) => {
        if (!ok) { reject(new DOMException(text === "NotAllowedError" ? "Permission denied" : "Requested device not found", String(text) || "NotFoundError")); return; }
        const stream = Number(text);
        if (kind === "audio") enableMicrophone(stream, true);
        devices().then((list) => {
          const ofKind = list.filter((d) => d.kind === kind + "input");
          const named = ofKind.find((d) => d.id === String(wanted)) || ofKind[0];
          resolve(new MediaStreamTrack(token, kind, stream, named ? named.label : name));
        });
      });
    }));
  };
  const getUserMedia = (constraints) => {
    if (!constraints || (!constraints.video && !constraints.audio)) return Promise.reject(new TypeError("Failed to execute 'getUserMedia' on 'MediaDevices': At least one of audio and video must be requested"));
    if (!isSecureContext) return Promise.reject(new DOMException("Only secure origins are allowed.", "NotAllowedError"));
    const of = (value) => typeof value === "object" ? value : {};
    const video = constraints.video ? capture("video", of(constraints.video)) : Promise.resolve(null);
    // (One question after the other; what was opened is closed where the second is refused.)
    return video.then((picture) => (constraints.audio ? capture("audio", of(constraints.audio)) : Promise.resolve(null)).then(
      (sound) => new MediaStream([sound, picture].filter(Boolean)),
      (error) => { if (picture) picture.stop(); throw error; }));
  };

  class MediaDevices extends EventTarget {
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); super(); }
    getUserMedia(constraints) { return getUserMedia(constraints); }
    enumerateDevices() { return devices().then((list) => list.map((d) => ({ deviceId: d.label ? d.id : "", groupId: "", kind: d.kind, label: d.label, toJSON() { return { deviceId: this.deviceId, groupId: this.groupId, kind: this.kind, label: this.label }; } }))); }
    getSupportedConstraints() { return { width: true, height: true, deviceId: true, facingMode: true, frameRate: true, aspectRatio: true, sampleRate: true, channelCount: true, echoCancellation: true }; }
    getDisplayMedia() { return Promise.reject(new DOMException("Screen capture is not available.", "NotSupportedError")); }
  }
  handlers(MediaDevices.prototype, ["devicechange"]);

  for (const Interface of [MediaStreamTrack, MediaStream, MediaDevices]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
  Object.defineProperty(navigator, "mediaDevices", { value: new MediaDevices(token), enumerable: true, configurable: true });
  Object.defineProperty(navigator, "getUserMedia", { value: (c, ok, fail) => { getUserMedia(c).then(ok, fail); }, writable: true, configurable: true });

  // ---- A video element that shows a stream ----
  const shown = new WeakMap();  // element -> { stream, number, size, timer }
  const media = HTMLMediaElement.prototype, video = HTMLVideoElement.prototype;
  const was = {};
  for (const [proto, name] of [[media, "srcObject"], [media, "readyState"], [media, "paused"], [video, "videoWidth"], [video, "videoHeight"]]) was[name] = Object.getOwnPropertyDescriptor(proto, name);
  const wasPlay = media.play, wasPause = media.pause;
  const live = (element) => shown.get(element);
  const fire = (element, type) => element.dispatchEvent(new Event(type));
  const detach = (element) => {
    const state = live(element);
    if (!state) return;
    clearInterval(state.timer);
    show(element, 0);
    shown.delete(element);
  };
  Object.defineProperty(media, "srcObject", { enumerable: true, configurable: true,
    get() { const state = live(this); return state ? state.stream : was.srcObject.get.call(this); },
    set(value) {
      detach(this);
      if (!(value instanceof MediaStream)) { was.srcObject.set.call(this, value); return; }
      const track = value.getVideoTracks()[0];
      const state = { stream: value, number: track ? track._stream : 0, size: [0, 0], paused: !this.autoplay, timer: 0 };
      shown.set(this, state);
      if (!(this instanceof HTMLVideoElement) || !state.number) return;
      show(this, state.number);
      // The first pictures are looked for: the events of a video that has loaded come then.
      state.timer = setInterval(() => {
        if (!track || track.readyState === "ended") { clearInterval(state.timer); show(this, 0); return; }
        const [width, height] = sizeOf(state.number);
        if (!width || (width === state.size[0] && height === state.size[1])) return;
        const first = !state.size[0];
        state.size = [width, height];
        // (The element takes the size of its pictures.)
        show(this, state.number);
        this.dispatchEvent(new Event("resize"));
        if (first) {
          for (const type of ["loadedmetadata", "loadeddata", "canplay", "canplaythrough"]) fire(this, type);
          if (this.autoplay) state.paused = false;
          if (!state.paused) { fire(this, "play"); fire(this, "playing"); }
        }
      }, 100);
    },
  });
  Object.defineProperty(media, "readyState", { enumerable: true, configurable: true, get() { const s = live(this); return s ? (s.size[0] ? 4 : 0) : was.readyState.get.call(this); } });
  Object.defineProperty(media, "paused", { enumerable: true, configurable: true, get() { const s = live(this); return s ? s.paused : was.paused.get.call(this); } });
  Object.defineProperty(video, "videoWidth", { enumerable: true, configurable: true, get() { const s = live(this); return s ? s.size[0] : was.videoWidth.get.call(this); } });
  Object.defineProperty(video, "videoHeight", { enumerable: true, configurable: true, get() { const s = live(this); return s ? s.size[1] : was.videoHeight.get.call(this); } });
  media.play = function play() {
    const s = live(this);
    if (!s) return wasPlay.apply(this, arguments);
    if (s.paused) { s.paused = false; if (s.size[0]) setTimeout(() => { fire(this, "play"); fire(this, "playing"); }, 0); }
    return Promise.resolve();
  };
  media.pause = function pause() {
    const s = live(this);
    if (!s) return wasPause.apply(this, arguments);
    if (!s.paused) { s.paused = true; setTimeout(() => fire(this, "pause"), 0); }
  };
})();
