// The attributes of document that are the body element's presentational ones under an older name, and the collections that are always empty.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof Document !== "function") return;
  const proto = Document.prototype;
  const add = (name, get, set) => { if (!(name in proto)) Object.defineProperty(proto, name, { get, set, enumerable: true, configurable: true }); };
  for (const [name, attribute] of [["bgColor", "bgcolor"], ["fgColor", "text"], ["linkColor", "link"], ["vlinkColor", "vlink"], ["alinkColor", "alink"]]) {
    add(name, function () { return (this.body && this.body.getAttribute(attribute)) || ""; }, function (value) { if (this.body) this.body.setAttribute(attribute, value === null ? "" : String(value)); });
  }
  // (applets has been empty since applets were taken out.)
  add("applets", function () { return this.getElementsByTagName("solar-no-applet"); });
})();
