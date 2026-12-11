// Invoker commands (https://html.spec.whatwg.org/multipage/form-elements.html#attr-button-command): <button command="show-modal" commandfor="id"> does to the element it names
// what the command says, and the element is told first with a command event it can cancel.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof HTMLButtonElement !== "function") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const KNOWN = ["toggle-popover", "show-popover", "hide-popover", "show-modal", "close", "request-close"];

  class CommandEvent extends Event {
    #command; #source;
    constructor(type, init = {}) {
      super(type, init);
      this.#command = init.command === undefined ? "" : String(init.command);
      this.#source = init.source === undefined ? null : init.source;
    }
    get command() { return this.#command; }
    get source() { return this.#source; }
  }
  Object.defineProperty(CommandEvent.prototype, Symbol.toStringTag, { value: "CommandEvent", configurable: true });
  define(globalThis, "CommandEvent", CommandEvent);

  const commandOf = (button) => {
    const value = button.getAttribute("command") || "";
    if (value.startsWith("--")) return value;
    const lower = value.toLowerCase();
    return KNOWN.includes(lower) ? lower : "";
  };
  const targets = new WeakMap();
  const targetOf = (button) => {
    if (targets.has(button)) { const target = targets.get(button); return target.getRootNode() === button.getRootNode() ? target : null; }
    const id = button.getAttribute("commandfor");
    if (id === null) return null;
    const root = button.getRootNode();
    return typeof root.getElementById === "function" ? root.getElementById(id) : null;
  };
  Object.defineProperties(HTMLButtonElement.prototype, {
    command: { get() { return commandOf(this); }, set(v) { this.setAttribute("command", String(v)); }, enumerable: true, configurable: true },
    commandForElement: {
      get() { return targetOf(this); },
      set(value) {
        if (value === null || value === undefined) { targets.delete(this); this.removeAttribute("commandfor"); return; }
        if (!(value instanceof Element)) throw new TypeError("Failed to set the 'commandForElement' property: The provided value is not of type 'Element'.");
        this.setAttribute("commandfor", "");
        targets.set(this, value);
      },
      enumerable: true, configurable: true,
    },
  });

  const run = (target, command, source) => {
    if (command === "show-popover" && target.popover !== null) { if (!target.matches(":popover-open")) target.showPopover({ source }); }
    else if (command === "hide-popover" && target.popover !== null) { if (target.matches(":popover-open")) target.hidePopover(); }
    else if (command === "toggle-popover" && target.popover !== null) target.togglePopover({ source });
    else if (target instanceof HTMLDialogElement) {
      if (command === "show-modal") { if (!target.open) target.showModal(); }
      else if (command === "close") { if (target.open) target.close(source.hasAttribute("value") ? source.value : undefined); }
      else if (command === "request-close") { if (target.open) target.requestClose(source.hasAttribute("value") ? source.value : undefined); }
    }
  };
  document.addEventListener("click", (event) => {
    if (event.defaultPrevented) return;
    const path = event.composedPath();
    const button = path.find((node) => node instanceof HTMLButtonElement || node instanceof HTMLInputElement || node instanceof HTMLAnchorElement);
    if (!(button instanceof HTMLButtonElement) || button.matches(":disabled")) return;
    if (!button.hasAttribute("commandfor") && !button.hasAttribute("command")) return;
    const type = (button.getAttribute("type") || "").toLowerCase();
    // (A button with a command and no type is no submit button of its form.)
    if (type === "submit" || type === "reset") return;
    if (button.form) event.preventDefault();
    const target = targetOf(button), command = commandOf(button);
    if (!target || !command) return;
    const told = new CommandEvent("command", { command, source: button, cancelable: true, composed: true });
    if (target.dispatchEvent(told)) run(target, command, button);
  });
})();
