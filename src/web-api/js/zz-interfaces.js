// The interfaces a window has in every browser that Solar had as plain objects or not at all: the type names Object.prototype.toString gives (history, location, performance and crypto were
// "[object Object]"), Location, SpeechSynthesis, VisualViewport, NetworkInformation, screen.orientation, navigator.credentials and navigator.mediaCapabilities. A page that asks what its window is
// made of finds what it would in another browser. It runs after the other scripts of the interface.
(() => {
  "use strict";
  if (typeof window === "undefined" || typeof navigator === "undefined") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const tag = (C, name) => {
    if (typeof C === "function" && C.prototype && !Object.prototype.hasOwnProperty.call(C.prototype, Symbol.toStringTag)) Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  };
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  // An interface whose objects the program makes: the class is there (named, with no constructor to call) and the object is of it.
  const interfaceOf = (name, parent) => {
    const C = { [name]: class extends (parent || Object) { constructor() { illegal(); } } }[name];
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
    return C;
  };

  tag(globalThis.History, "History");
  tag(globalThis.Performance, "Performance");
  // (Crypto and SubtleCrypto are tagged by crypto.js, which a window runs when crypto is first used: reading them here ran it at every window.)

  if (typeof globalThis.Location !== "function" && typeof location === "object") {
    const Location = interfaceOf("Location");
    Object.setPrototypeOf(location, Location.prototype);
  }
  // (The window's getter is not called here: it asks for the size of the window, which is not settled while the scripts of the interface run. Each object it gives is made of the interface.)
  const viewportOwn = Object.getOwnPropertyDescriptor(globalThis, "visualViewport");
  if (typeof globalThis.VisualViewport !== "function" && viewportOwn && typeof viewportOwn.get === "function") {
    const VisualViewport = interfaceOf("VisualViewport", EventTarget);
    const give = viewportOwn.get;
    Object.defineProperty(globalThis, "visualViewport", { get: Object.getOwnPropertyDescriptor({ get visualViewport() { const v = give.call(this); try { Object.setPrototypeOf(v, VisualViewport.prototype); } catch (e) { /* (not for it) */ } return v; } }, "visualViewport").get, set: viewportOwn.set, enumerable: viewportOwn.enumerable, configurable: true });
  }
  if (navigator.connection && typeof globalThis.NetworkInformation !== "function") {
    const NetworkInformation = interfaceOf("NetworkInformation", EventTarget);
    try { Object.setPrototypeOf(navigator.connection, NetworkInformation.prototype); } catch (e) { /* (the object is not for it) */ }
  }

  // screen.orientation: a landscape window of a computer.
  if (typeof screen === "object" && !("orientation" in screen)) {
    const ScreenOrientation = interfaceOf("ScreenOrientation", EventTarget);
    const make = () => {
      const o = Object.create(ScreenOrientation.prototype);
      return o;
    };
    const orientation = make();
    const notSupported = () => Promise.reject(new DOMException("screen.orientation.lock() is not available on this device.", "NotSupportedError"));
    const accessors = {
      get type() { return screen.width >= screen.height ? "landscape-primary" : "portrait-primary"; },
      get angle() { return 0; },
      onchange: null,
    };
    for (const name of ["type", "angle"]) Object.defineProperty(ScreenOrientation.prototype, name, { get: Object.getOwnPropertyDescriptor(accessors, name).get, enumerable: true, configurable: true });
    define(ScreenOrientation.prototype, "lock", function lock() { return notSupported(); });
    define(ScreenOrientation.prototype, "unlock", function unlock() {});
    let handler = null;
    Object.defineProperty(ScreenOrientation.prototype, "onchange", { get() { return handler; }, set(f) { handler = typeof f === "function" ? f : null; }, enumerable: true, configurable: true });
    Object.defineProperty(Object.getPrototypeOf(screen) || Object.prototype, "orientation", { get: Object.getOwnPropertyDescriptor({ get orientation() { return orientation; } }, "orientation").get, enumerable: true, configurable: true });
  }

  // speechSynthesis: there are no voices.
  if (typeof globalThis.SpeechSynthesis !== "function") {
    const SpeechSynthesis = interfaceOf("SpeechSynthesis", EventTarget);
    class SpeechSynthesisVoice { constructor() { illegal(); } get default() { return false; } get lang() { return ""; } get localService() { return true; } get name() { return ""; } get voiceURI() { return ""; } }
    Object.defineProperty(SpeechSynthesisVoice.prototype, Symbol.toStringTag, { value: "SpeechSynthesisVoice", configurable: true });
    define(globalThis, "SpeechSynthesisVoice", SpeechSynthesisVoice);
    class SpeechSynthesisUtterance extends EventTarget {
      constructor(text = "") { super(); this.text = String(text); this.lang = ""; this.voice = null; this.volume = 1; this.rate = 1; this.pitch = 1; }
    }
    Object.defineProperty(SpeechSynthesisUtterance.prototype, Symbol.toStringTag, { value: "SpeechSynthesisUtterance", configurable: true });
    define(globalThis, "SpeechSynthesisUtterance", SpeechSynthesisUtterance);
    const synth = Object.create(SpeechSynthesis.prototype);
    const readonly = (name, value) => Object.defineProperty(SpeechSynthesis.prototype, name, { get: Object.getOwnPropertyDescriptor({ get [name]() { return value; } }, name).get, enumerable: true, configurable: true });
    readonly("paused", false);
    readonly("pending", false);
    readonly("speaking", false);
    define(SpeechSynthesis.prototype, "getVoices", function getVoices() { return []; });
    define(SpeechSynthesis.prototype, "speak", function speak(utterance) {
      if (!(utterance instanceof SpeechSynthesisUtterance)) throw new TypeError("Failed to execute 'speak' on 'SpeechSynthesis': parameter 1 is not of type 'SpeechSynthesisUtterance'.");
      setTimeout(() => { const e = new Event("error"); Object.defineProperty(e, "error", { value: "synthesis-unavailable" }); utterance.dispatchEvent(e); }, 0);
    });
    for (const name of ["cancel", "pause", "resume"]) define(SpeechSynthesis.prototype, name, { [name]() {} }[name]);
    let voicesChanged = null;
    Object.defineProperty(SpeechSynthesis.prototype, "onvoiceschanged", { get() { return voicesChanged; }, set(f) { voicesChanged = typeof f === "function" ? f : null; }, enumerable: true, configurable: true });
    Object.defineProperty(globalThis, "speechSynthesis", { get: Object.getOwnPropertyDescriptor({ get speechSynthesis() { return synth; } }, "speechSynthesis").get, set: undefined, enumerable: true, configurable: true });
  }

  // navigator.credentials: no passwords are kept for a page, and there is no authenticator.
  if (!("credentials" in navigator) && typeof globalThis.CredentialsContainer !== "function") {
    const CredentialsContainer = interfaceOf("CredentialsContainer");
    const Credential = interfaceOf("Credential");
    const PublicKeyCredential = interfaceOf("PublicKeyCredential", Credential);
    define(PublicKeyCredential, "isUserVerifyingPlatformAuthenticatorAvailable", function isUserVerifyingPlatformAuthenticatorAvailable() { return Promise.resolve(false); });
    define(PublicKeyCredential, "isConditionalMediationAvailable", function isConditionalMediationAvailable() { return Promise.resolve(false); });
    const container = Object.create(CredentialsContainer.prototype);
    define(CredentialsContainer.prototype, "get", function get() { return Promise.resolve(null); });
    define(CredentialsContainer.prototype, "store", function store(credential) { return Promise.resolve(credential); });
    define(CredentialsContainer.prototype, "create", function create() { return Promise.reject(new DOMException("The operation either timed out or was not allowed.", "NotAllowedError")); });
    define(CredentialsContainer.prototype, "preventSilentAccess", function preventSilentAccess() { return Promise.resolve(); });
    Object.defineProperty(Object.getPrototypeOf(navigator), "credentials", { get: Object.getOwnPropertyDescriptor({ get credentials() { return container; } }, "credentials").get, enumerable: true, configurable: true });
  }

  // navigator.mediaCapabilities: what the media element says it can play.
  if (!("mediaCapabilities" in navigator) && typeof globalThis.MediaCapabilities !== "function") {
    const MediaCapabilities = interfaceOf("MediaCapabilities");
    const capabilities = Object.create(MediaCapabilities.prototype);
    const info = (configuration, kind) => {
      if (configuration === null || typeof configuration !== "object") return Promise.reject(new TypeError("Failed to execute 'decodingInfo' on 'MediaCapabilities': The provided value is not of type 'MediaDecodingConfiguration'."));
      if (typeof configuration.type !== "string" || !["file", "media-source", "webrtc", "transmission"].includes(configuration.type)) return Promise.reject(new TypeError("Failed to execute '" + kind + "' on 'MediaCapabilities': Failed to read the 'type' property: The provided value is not a valid enum value."));
      if (!configuration.video && !configuration.audio) return Promise.reject(new TypeError("Failed to execute '" + kind + "' on 'MediaCapabilities': The configuration dictionary has neither 'video' nor 'audio' specified."));
      let supported = true;
      for (const part of [configuration.video, configuration.audio]) {
        if (!part) continue;
        const type = typeof part.contentType === "string" ? part.contentType : "";
        const element = document.createElement(part === configuration.video ? "video" : "audio");
        if (type === "" || element.canPlayType(type) === "") supported = false;
        if (configuration.type === "media-source" && typeof MediaSource === "function" && !MediaSource.isTypeSupported(type)) supported = false;
      }
      return Promise.resolve({ supported, smooth: supported, powerEfficient: false });
    };
    define(MediaCapabilities.prototype, "decodingInfo", function decodingInfo(configuration) { return info(configuration, "decodingInfo"); });
    define(MediaCapabilities.prototype, "encodingInfo", function encodingInfo(configuration) { return info(configuration, "encodingInfo"); });
    Object.defineProperty(Object.getPrototypeOf(navigator), "mediaCapabilities", { get: Object.getOwnPropertyDescriptor({ get mediaCapabilities() { return capabilities; } }, "mediaCapabilities").get, enumerable: true, configurable: true });
  }

  // document.designMode and document.dir.
  if (typeof Document === "function" && !("designMode" in Document.prototype)) {
    let mode = "off";
    Object.defineProperty(Document.prototype, "designMode", { get() { return mode; }, set(v) { v = String(v).toLowerCase(); if (v === "on" || v === "off") mode = v; }, enumerable: true, configurable: true });
  }
  if (typeof Document === "function" && !("dir" in Document.prototype)) {
    Object.defineProperty(Document.prototype, "dir", { get() { return document.documentElement ? document.documentElement.dir : ""; }, set(v) { if (document.documentElement) document.documentElement.dir = v; }, enumerable: true, configurable: true });
  }
})();
