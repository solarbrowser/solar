(() => {
  "use strict";
{{include:design}}
  const $ = (id) => document.getElementById(id);
  const send = (text) => { if (typeof __solarUiSend === "function") __solarUiSend(text); };
  const field = $("field"), address = $("address"), shown = $("shown"), site = $("site");
  const lock = '{{icon:security}}';
  const open = '{{icon:security-off}}';
  const globe = site.innerHTML;
  let state = { url: "", title: "", back: false, forward: false, loading: false, tabs: [], active: 0, controls: false, maximized: false };
  const esc = (t) => t.replace(/[&<>]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;" }[c]));

  // The tabs: an icon with the first letter of the site, the title (or the site), a button to close it.
  const tabsBox = $("tabs");
  const nameOf = (t) => {
    if (/^solar:\/\/newtab/.test(t.url) || (!t.url && !t.title)) return "New tab";
    if (t.title && !t.title.startsWith("Solar - ")) return t.title;
    const m = /^[a-z]+:\/\/([^\/?#]*)/.exec(t.url);
    return m ? m[1].replace(/^www\./, "") : t.url;
  };
  const cross = '{{icon:close}}';
  const speaker = '{{icon:volume-high}}';
  const cameraIcon = '{{icon:video}}';
  const microphoneIcon = '{{icon:microphone}}';
  // The pictures the browser fetched for the tabs: kept for the site the tab is on, dropped when the tab goes to another.
  const icons = {}, iconSite = {};
  const siteOf = (url) => { const m = /^[a-z]+:\/\/([^\/?#]*)/.exec(url || ""); return m ? m[1] : ""; };
  // A tab that has no picture of its own (or not yet) has the globe.
  const tabGlobe = '{{icon:public}}';
  let lastTabs = "";
  const renderTabs = () => {
    for (const t of state.tabs) { if (icons[t.id] && iconSite[t.id] !== siteOf(t.url)) { delete icons[t.id]; delete iconSite[t.id]; } }
    for (const id of Object.keys(icons)) { if (!state.tabs.some((t) => String(t.id) === id)) { delete icons[id]; delete iconSite[id]; } }
    const key = JSON.stringify([state.tabs, state.groups, state.active, Object.keys(icons).map((id) => id + ":" + icons[id].length)]);
    if (key === lastTabs) return;
    lastTabs = key;
    let html = "", last = 0;
    const groups = {};
    for (const g of state.groups || []) groups[g.id] = g;
    for (const t of state.tabs) {
      const g = groups[t.group];
      if (g && t.group !== last) html += '<button class="group c' + g.color + (g.name ? "" : " empty") + (g.collapsed ? " shut" : "") + '" data-group="' + g.id + '" title="' + (g.name ? esc(g.name).replace(/"/g, "&quot;") : "Group") + '">' + esc(g.name) + "</button>";
      last = t.group;
      const grouped = g ? " grouped c" + g.color + (g.collapsed && t.id !== state.active ? " folded" : "") : "";
      const blank = /^solar:\/\/newtab/.test(t.url) || !t.url;
      const name = nameOf(t);
      html += '<div class="tab' + (t.id === state.active ? " active" : "") + (t.loading ? " loading" : "") + (blank ? " blank" : "") + (t.pinned ? " pinned" : "") + grouped + '" data-id="' + t.id + '" title="' + esc(name).replace(/"/g, "&quot;") + '">' + (icons[t.id] && !blank ? '<img class="icon" src="' + icons[t.id] + '">' : '<span class="icon">' + tabGlobe + "</span>") + (t.camera ? '<span class="sound" title="Using the camera">' + cameraIcon + "</span>" : "") + (t.microphone ? '<span class="sound" title="Using the microphone">' + microphoneIcon + "</span>" : "") + (t.audible ? '<span class="sound" title="Playing sound">' + speaker + "</span>" : "") + '<span class="label">' + esc(name) + '</span><button class="close" data-id="' + t.id + '">' + cross + "</button></div>";
    }
    tabsBox.innerHTML = html;
  };
  let lastDrag = "";
  const reportDrag = () => {
    const r = $("drag").getBoundingClientRect();
    const text = Math.round(r.left) + "," + Math.round(r.right) + "," + Math.round(r.bottom) + "," + Math.round(r.top);
    if (text !== lastDrag) { lastDrag = text; send("drag\t" + text); }
  };
  // Where the page goes is what the style says (--page-top and the three others): the browser is told, whoever wrote the style.
  let lastInsets = "";
  const reportInsets = () => {
    const style = getComputedStyle(document.documentElement);
    const side = (name) => Math.round(parseFloat(style.getPropertyValue("--page-" + name)) || 0);
    barTop = side("top");
    const text = side("top") + "," + side("right") + "," + side("bottom") + "," + side("left");
    if (text !== lastInsets) { lastInsets = text; send("insets\t" + text); }
  };
  // (With the tabs along the bottom the window's buttons and its place to drag it by are in the bar of the address.)
  const placeControls = () => {
    const strip = $("strip");
    if (!strip) return;
    const into = state.tabsAt === "bottom" ? $("bar") : strip;
    if ($("controls").parentNode === into) return;
    into.appendChild($("drag"));
    into.appendChild($("controls"));
  };
  // The design made in the settings' editor, under the user's own style sheet where there is one.
  let lastDesign = null, lastRows = "";
  // (The sidebar has two rows of buttons, over the address and at the bottom: the design's list says which a button is in by being before or after the field.)
  const arrangeSidebar = (items) => {
    if (!$("fieldrow") || !items || items.join() === lastRows) return;
    lastRows = items.join();
    const field = items.indexOf("field");
    items.forEach((id, i) => {
      const button = document.querySelector(solarDesign.ITEMS[id].element);
      if (!button || id === "field") return;
      if (i < field) $("sidehead").insertBefore(button, $("drag"));
      else $("foot").appendChild(button);
    });
  };
  const applyDesign = () => {
    const design = solarDesign.parse(state.settings && state.settings.design);
    arrangeSidebar(design.items || (lastRows ? solarDesign.USUAL : null));
    const text = solarDesign.css(design, $("strip") ? "top" : $("fieldrow") ? "sidebar" : "side", state.tabsAt, state.side, "", solarDesign.palette(state.themes, state.settings && state.settings.palette));
    if (text === lastDesign) return;
    lastDesign = text;
    let style = $("design");
    if (!style) { style = document.createElement("style"); style.id = "design"; document.head.insertBefore(style, $("usercss")); }
    style.textContent = text;
  };
  const userStyle = (text) => {
    let style = $("usercss");
    if (!style) { style = document.createElement("style"); style.id = "usercss"; document.head.appendChild(style); }
    style.textContent = text;
  };

  // The address as it is shown when it is not being edited: the host in the text colour, the rest dimmed, the scheme left out for the web.
  const render = () => {
    const url = state.url;
    let kind = "";
    let html = "";
    if (!url || /^solar:\/\/newtab/.test(url)) {
      html = "Search or enter an address";
    } else {
      const m = /^(https?):\/\/([^\/?#]*)([^]*)$/.exec(url);
      if (m) {
        kind = m[1] === "https" ? "secure" : "insecure";
        const host = m[2].replace(/^www\./, "");
        const rest = m[3] === "/" ? "" : m[3];
        html = (m[1] === "http" ? "<i>http://</i>" : "") + "<b>" + esc(host) + "</b><i>" + esc(rest) + "</i>";
      } else {
        html = "<b>" + esc(url) + "</b>";
      }
    }
    shown.innerHTML = html;
    field.className = (field.classList.contains("focused") ? "focused " : "") + kind;
    site.innerHTML = kind === "secure" ? lock : kind === "insecure" ? open : globe;
    if (!field.classList.contains("focused")) address.value = /^solar:\/\/newtab/.test(url) ? "" : url;
    $("wmax").innerHTML = state.maximized ? restoreIcon : maxIcon;
    $("wmax").title = state.maximized ? "Restore" : "Maximize";
    $("zoomchip").textContent = (state.zoom || 100) + "%";
    $("menuzoom").textContent = (state.zoom || 100) + "%";
    $("zoomchip").className = state.zoom && state.zoom !== 100 ? "on" : "";
    renderTabs();
    document.documentElement.className = state.controls ? "controlled" : "";
    document.body.className = (state.loading ? "loading " : "") + (state.controls ? "controlled" : "");
    if (state.tabsAt) {
      document.documentElement.setAttribute("data-tabs", state.tabsAt);
      document.documentElement.setAttribute("data-side", state.side);
      placeControls();
      applyDesign();
      reportInsets();
    }
    reportDrag();
    $("back").disabled = !state.back;
    $("forward").disabled = !state.forward;
    $("progress").className = state.loading ? "on" : "";
  };

  const shownUrl = () => (/^solar:\/\/newtab/.test(state.url) ? "" : state.url);
  globalThis.__solarUiState = (next) => {
    if (next.userCss !== undefined) { userStyle(next.userCss); if (state.tabsAt) reportInsets(); reportDrag(); return; }
    if (next.bookmarked !== undefined && $("star")) $("star").className = next.bookmarked === null ? "none" : next.bookmarked ? "marked" : "";
    if (next.openFind) { globalThis.__solarFindUi.open(); return; }
    if (next.find) { globalThis.__solarFindUi.show(next.find); return; }
    if (next.icon) {
      const t = state.tabs.find((x) => x.id === next.icon.tab);
      if (t) { icons[t.id] = next.icon.data; iconSite[t.id] = siteOf(t.url); renderTabs(); }
      return;
    }
    if (next.printPreview) { if (globalThis.__solarPrintPreview) globalThis.__solarPrintPreview(next.printPreview); return; }
    if (next.downloads && globalThis.__solarDownloads) globalThis.__solarDownloads(next.downloads);
    if (next.print !== undefined && globalThis.__solarPrintUi) globalThis.__solarPrintUi(next.print);
    if (next.drm !== undefined && globalThis.__solarDrmUi) globalThis.__solarDrmUi(next.drm);
    if (next.dialog !== undefined && globalThis.__solarAskUi) globalThis.__solarAskUi(next.dialog);
    const before = state.active;
    state = Object.assign(state, next);
    render();
    // (Another tab: what was being typed is for the tab it was typed in.)
    if (next.active !== undefined && next.active !== before) { address.value = shownUrl(); if (globalThis.__solarFindUi) globalThis.__solarFindUi.close(); }
    if (next.focusAddress) edit();
    if (next.blur) address.blur();
  };

  const edit = () => { if (!field.classList.contains("focused")) { field.classList.add("focused"); send("focus\t1"); address.value = shownUrl(); } address.focus(); address.select(); };
  const leave = () => { if (field.classList.contains("focused")) { field.classList.remove("focused"); send("focus\t0"); render(); } };

  field.addEventListener("mousedown", () => { if (!field.classList.contains("focused")) setTimeout(edit, 0); });
  address.addEventListener("focus", () => { if (!field.classList.contains("focused")) { field.classList.add("focused"); send("focus\t1"); } });
  address.addEventListener("blur", leave);
  address.addEventListener("keydown", (e) => {
    if (e.key === "Enter") { const text = address.value; leave(); address.blur(); send("go\t" + text); }
    else if (e.key === "Escape") { address.value = shownUrl(); leave(); address.blur(); }
  });
  // (A picture that cannot be shown goes: the letter is there instead.)
  tabsBox.addEventListener("error", (e) => {
    const tab = e.target && e.target.closest ? e.target.closest(".tab") : null;
    if (tab) { delete icons[tab.dataset.id]; lastTabs = ""; renderTabs(); }
  }, true);
  // A tab is dragged along the row (or the column): it follows the pointer, the ones it passes move aside, and where it is let go is where it stays.
  const vertical = document.body.dataset.axis === "y";
  const GAP = 2;
  let drag = null;
  const pointer = (e) => (vertical ? e.clientY : e.clientX);
  const startOf = (r) => (vertical ? r.top : r.left);
  const sizeOf = (r) => (vertical ? r.height : r.width);
  tabsBox.addEventListener("mousedown", (e) => {
    const chip = e.target.closest ? e.target.closest(".group") : null;
    if (chip) {
      const group = Number(chip.dataset.group), at = { clientX: e.clientX, clientY: e.clientY };
      if (e.button === 2) setTimeout(() => showGroupMenu(group, at), 0);
      else if (e.button === 0) send("group\ttoggle\t" + group);
      return;
    }
    const close = e.target.closest ? e.target.closest(".close") : null;
    const tab = e.target.closest ? e.target.closest(".tab") : null;
    if (close) { send("close\t" + close.dataset.id); return; }
    if (!tab) return;
    if (e.button === 2) { const at = { clientX: e.clientX, clientY: e.clientY }; setTimeout(() => showTabMenu(tab, at), 0); return; }
    send("activate\t" + tab.dataset.id);
    if (e.button !== 0 || tab.classList.contains("pinned")) return;
    const els = Array.from(tabsBox.querySelectorAll(".tab:not(.folded)"));
    drag = { id: Number(tab.dataset.id), els, rects: els.map((el) => el.getBoundingClientRect()), from: els.indexOf(tab), to: els.indexOf(tab), at: pointer(e), moved: false };
  });
  document.addEventListener("mousemove", (e) => {
    if (!drag) return;
    const delta = pointer(e) - drag.at;
    if (!drag.moved && Math.abs(delta) < 6) return;
    drag.moved = true;
    const mine = drag.rects[drag.from], size = sizeOf(mine) + GAP;
    // (It stays inside the row.)
    const lowest = startOf(drag.rects[0]) - startOf(mine);
    const last = drag.rects[drag.rects.length - 1];
    const highest = startOf(last) + sizeOf(last) - startOf(mine) - sizeOf(mine);
    const d = Math.max(lowest, Math.min(highest, delta));
    const centre = startOf(mine) + sizeOf(mine) / 2 + d;
    let to = 0;
    // (One after it is passed when the centres meet: the drag stops at the row's end, where the last one's centre is.)
    drag.rects.forEach((r, j) => { const middle = startOf(r) + sizeOf(r) / 2; if (j !== drag.from && (j > drag.from ? middle <= centre + 0.5 : middle < centre)) to++; });
    to = Math.max(to, drag.els.filter((el) => el.classList.contains("pinned")).length);
    drag.to = to;
    drag.els.forEach((el, j) => {
      let shift = 0;
      if (j === drag.from) shift = d;
      else if (drag.from < j && j <= to) shift = -size;
      else if (to <= j && j < drag.from) shift = size;
      el.style.transform = (vertical ? "translateY(" : "translateX(") + shift + "px)";
    });
    drag.els[drag.from].style.zIndex = "5";
  });
  document.addEventListener("mouseup", () => {
    if (!drag) return;
    const done = drag;
    drag = null;
    for (const el of done.els) { el.style.transform = ""; el.style.zIndex = ""; }
    if (done.moved && done.to !== done.from) {
      // (The order is changed here at once, and the browser keeps it.)
      const place = (el) => state.tabs.findIndex((t) => String(t.id) === el.dataset.id);
      const from = place(done.els[done.from]), to = place(done.els[done.to]);
      const moved = state.tabs.splice(from, 1)[0];
      state.tabs.splice(to, 0, moved);
      lastTabs = "";
      renderTabs();
      send("move\t" + done.id + "\t" + to);
    }
  });
  $("newtab").addEventListener("click", () => send("newtab"));
  for (const [id, does] of [["xhome", "go\tsolar://newtab/"], ["xbookmarks", "bookmarks-page"], ["xhistory", "history-page"], ["xsettings", "settings"]]) {
    if ($(id)) $(id).addEventListener("click", () => send(does));
  }
  $("zoomchip").addEventListener("click", () => send("zoom\t0"));
  // The menu comes down over the page: the browser makes this page taller for as long as it is open.
  const menu = $("menu");
  let menuOpen = false;
  // The tab's menu (the right button on a tab): pin or unpin it, close it, a new tab.
  const tabMenu = document.createElement("div");
  tabMenu.id = "tabmenu";
  document.body.appendChild(tabMenu);
  let tabMenuFor = 0, tabMenuHeight = 0, lastOverlay = "0";
  let barTop = Number(document.body.dataset.top || 80);
  const FIND_WIDTH = 372;
  let findOpen = false, dlOpen = false, dlOverlay = 0;
  // What the page in front asks of the user (an alert, a confirm, a prompt, or a permission): a box under the address the browser has for it.
  let asking = null;
  const ask = document.createElement("div");
  ask.id = "ask";
  ask.innerHTML = '<div class="box"><div class="who"></div><div class="what"></div><input type="text" spellcheck="false" autocomplete="off"><div class="buttons"><button class="no"></button><button class="yes"></button></div></div>';
  document.body.appendChild(ask);
  const askPart = (selector) => ask.querySelector(selector);
  const PERMISSIONS = { geolocation: "know your location", notifications: "show notifications", camera: "use your camera", microphone: "use your microphone", "clipboard-read": "read what you have copied" };
  const answer = (ok) => {
    if (!asking) return;
    send("dialog\t" + asking.id + "\t" + (ok ? "1" : "0") + "\t" + (asking.kind === 2 && ok ? askPart("input").value : ""));
  };
  const showDialog = (next) => {
    if ((next && next.id) === (asking && asking.id)) return;
    asking = next;
    ask.className = asking ? "open" : "";
    if (asking) {
      const host = asking.origin.replace(/^https?:\/\//, "") || "This page";
      const permission = asking.kind === 3;
      askPart(".who").textContent = permission ? host + " wants to" : host + " says";
      askPart(".what").textContent = permission ? (PERMISSIONS[asking.text] || "use " + asking.text) : asking.text;
      askPart("input").style.display = asking.kind === 2 ? "block" : "none";
      askPart("input").value = asking.value;
      askPart(".no").style.display = asking.kind === 0 ? "none" : "";
      askPart(".no").textContent = permission ? "Block" : "Cancel";
      askPart(".yes").textContent = permission ? "Allow" : "OK";
      setTimeout(() => (asking && asking.kind === 2 ? askPart("input") : askPart(".yes")).focus(), 0);
    }
    syncOverlay();
  };
  askPart(".yes").addEventListener("click", () => answer(true));
  askPart(".no").addEventListener("click", () => answer(false));
  ask.addEventListener("keydown", (e) => {
    if (e.key === "Escape") { e.preventDefault(); answer(false); }
    else if (e.key === "Enter") { e.preventDefault(); answer(e.target !== askPart(".no")); }
  });
  globalThis.__solarAskUi = showDialog;
  // The print panel: the pages as they will be on the left, what can be chosen on the right. Every choice asks for the pictures again.
  let printJob = null, printTimer = 0;
  const printPanel = document.createElement("div");
  printPanel.id = "print";
  const choose = (name, label, options) => '<label class="row"><span>' + label + '</span><select name="' + name + '">' + options.map(([v, t]) => '<option value="' + v + '">' + t + "</option>").join("") + "</select></label>";
  const check = (name, label, on) => '<label class="check"><input name="' + name + '" type="checkbox"' + (on ? " checked" : "") + "><span>" + label + "</span></label>";
  const group = (label, inside) => '<div class="group"><div class="name">' + label + "</div>" + inside + "</div>";
  printPanel.innerHTML = '<div class="box" tabindex="-1"><div class="sheets"></div><div class="side"><div class="head"><b>Print</b><span class="count"></span></div><div class="settings">' +
    group("Orientation", '<div class="turn"><button data-turn="portrait" class="on">Portrait</button><button data-turn="landscape">Landscape</button></div>') +
    group("Pages", '<select name="which"><option value="">All</option><option value="odd">Odd</option><option value="even">Even</option><option value="custom">Custom</option></select><input name="pages" type="text" spellcheck="false" autocomplete="off" placeholder="1-3, 5">') +
    group("Color mode", '<select name="color"><option value="color">Color</option><option value="gray">Black and white</option></select>') +
    '<button class="more"><span>More settings</span>{{icon:chevron-right}}</button><div class="extra">' +
    choose("paper", "Paper", [["a4", "A4"], ["a5", "A5"], ["a3", "A3"], ["letter", "Letter"], ["legal", "Legal"]]) +
    choose("margin", "Margins", [["default", "Default"], ["minimum", "Minimum"], ["none", "None"]]) +
    choose("scale", "Scale", [["100", "100%"], ["50", "50%"], ["75", "75%"], ["90", "90%"], ["125", "125%"], ["150", "150%"], ["200", "200%"]]) +
    group("Header and footer", check("title", "Title", true) + check("date", "Date and time", true) + check("address", "Address", true) + check("number", "Page numbers", true)) +
    group("Options", check("backgrounds", "Background graphics", false)) +
    '</div></div><div class="buttons"><button class="no">Cancel</button><button class="yes">Save as PDF</button></div></div></div>';
  document.body.appendChild(printPanel);
  const printPart = (selector) => printPanel.querySelector(selector);
  const printField = (name) => printPart("[name=" + name + "]");
  let turned = "portrait";
  const printOptions = () => {
    const which = printField("which").value;
    const pages = which === "custom" ? printField("pages").value : which;
    return ["paper=" + printField("paper").value, "orientation=" + turned, "margin=" + printField("margin").value, "scale=" + printField("scale").value, "color=" + printField("color").value,
      "pages=" + pages.replace(/[&\t]/g, "")].concat(["backgrounds", "title", "date", "address", "number"].map((name) => name + "=" + (printField(name).checked ? "1" : "0"))).join("&");
  };
  const custom = () => { printField("pages").style.display = printField("which").value === "custom" ? "block" : "none"; };
  const turn = (to) => { turned = to; for (const button of printPanel.querySelectorAll("[data-turn]")) button.className = button.dataset.turn === to ? "on" : ""; };
  const preview = () => { clearTimeout(printTimer); printPart(".count").textContent = "Preparing the preview..."; send("print\tpreview\t" + printOptions()); };
  const showPrint = (next) => {
    if ((next && next.id) === (printJob && printJob.id)) return;
    printJob = next;
    printPanel.className = printJob ? "open" : "";
    if (printJob) {
      printPart(".sheets").textContent = "";
      printField("which").value = "";
      printField("pages").value = "";
      custom();
      preview();
      setTimeout(() => printPart(".box").focus(), 0);
    }
    syncOverlay();
  };
  const showPreview = (made) => {
    if (!printJob || made.id !== printJob.id) return;
    const sheets = printPart(".sheets");
    sheets.textContent = "";
    for (const data of made.images) {
      const image = document.createElement("img");
      image.src = data;
      sheets.appendChild(image);
    }
    printPart(".count").textContent = (made.chosen === 1 ? "1 page" : made.chosen + " pages") + (made.chosen < made.total ? " of " + made.total : "");
  };
  printPanel.addEventListener("change", (e) => { custom(); if (e.target !== printField("pages")) preview(); });
  printField("pages").addEventListener("input", () => { clearTimeout(printTimer); printTimer = setTimeout(preview, 600); });
  for (const button of printPanel.querySelectorAll("[data-turn]")) button.addEventListener("click", () => { if (turned !== button.dataset.turn) { turn(button.dataset.turn); preview(); } });
  printPart(".more").addEventListener("click", () => { const more = printPart(".side"); more.className = more.className === "side open" ? "side" : "side open"; });
  printPart(".yes").addEventListener("click", () => { clearTimeout(printTimer); printPart(".count").textContent = "Saving..."; send("print\tsave\t" + printOptions()); });
  printPart(".no").addEventListener("click", () => send("print\tcancel"));
  printPanel.addEventListener("keydown", (e) => { if (e.key === "Escape") { e.preventDefault(); send("print\tcancel"); } });
  globalThis.__solarPrintUi = showPrint;
  globalThis.__solarPrintPreview = showPreview;
  // The notice that a site wants DRM, which Solar has no license for.
  let drmShown = "";
  const drmBar = document.createElement("div");
  drmBar.id = "drmbar";
  drmBar.innerHTML = '<span class="text">Solar has no Widevine license, so protected (DRM) video and music on this site cannot be played.</span><button class="never">Don\'t show again</button><button class="shut" title="Close">{{icon:close}}</button>';
  document.body.appendChild(drmBar);
  const drmWidth = () => Math.min(720, window.innerWidth - 16);
  const drmLeft = () => Math.max(0, Math.round((window.innerWidth - drmWidth()) / 2));
  const showDrm = (origin) => {
    const next = origin || "";
    if (next === drmShown) return;
    drmShown = next;
    drmBar.className = drmShown ? "open" : "";
    if (drmShown) drmBar.setAttribute("style", "top:" + (barTop + 8) + "px;left:" + drmLeft() + "px;width:" + drmWidth() + "px");
    syncOverlay();
  };
  drmBar.querySelector(".never").addEventListener("click", () => send("drm\tnever"));
  drmBar.querySelector(".shut").addEventListener("click", () => send("drm\tclose"));
  globalThis.__solarDrmUi = showDrm;
  const syncOverlay = () => {
    // (A menu or a question has the window; the find box has only the place it is in. A question darkens all of the page.)
    let wanted = asking || printJob ? "full" : menuOpen ? menu.offsetHeight + 36 : tabMenuFor ? tabMenuHeight : dlOpen ? dlOverlay : findOpen || drmShown ? 62 : 0;
    // (A strip at the top takes only its own place of the page: the find box, or the notice, or both.)
    const alone = !asking && !printJob && !menuOpen && !tabMenuFor && !dlOpen;
    const place = !alone ? "" : findOpen && !drmShown ? "\t" + Math.max(0, window.innerWidth - FIND_WIDTH - 16) + "\t" + (window.innerWidth - 8)
      : drmShown && !findOpen ? "\t" + drmLeft() + "\t" + (drmLeft() + drmWidth()) : "";
    const key = wanted + place;
    if (key !== lastOverlay) { lastOverlay = key; send("overlay\t" + wanted + place); }
  };
  let editing = 0, editColor = 0;  // the group whose menu is open
  const hideTabMenu = () => {
    if (!tabMenuFor) return;
    if (editing) { send("group\tedit\t" + editing + "\t" + editColor + "\t" + tabMenu.querySelector("input").value); send("focus\t0"); editing = 0; }
    tabMenuFor = 0;
    tabMenu.className = "";
    syncOverlay();
  };
  const item = (does, text) => '<button class="item" data-do="' + does + '"><span>' + text + "</span></button>";
  // It opens where the click was: above it where there is no room below.
  const openMenu = (html, e) => {
    tabMenu.innerHTML = html;
    tabMenu.className = "open";
    const height = tabMenu.offsetHeight, bottom = state.tabsAt === "bottom";
    const up = bottom || (vertical && e.clientY + height + 12 > window.innerHeight);
    const top = Math.max(4, up ? e.clientY - height - 6 : e.clientY + 6);
    tabMenu.setAttribute("style", "left:" + Math.max(4, Math.min(e.clientX, window.innerWidth - 220)) + "px;top:" + top + "px");
    tabMenuHeight = Math.max(20, bottom ? height : top + height + 34 - barTop);
    syncOverlay();
  };
  const showTabMenu = (tab, e) => {
    const id = Number(tab.dataset.id), pinned = tab.classList.contains("pinned");
    const mine = (state.tabs.find((t) => t.id === id) || {}).group;
    tabMenuFor = id;
    let html = item("newtab", "New tab") + item("duplicate\t" + id, "Duplicate") + item("pin\t" + id + "\t" + (pinned ? "0" : "1"), pinned ? "Unpin" : "Pin") + "<hr>";
    if (!pinned) {
      html += item("group\ttab\t" + id + "\t0", "Add to a new group");
      for (const g of (state.groups || []).slice(0, 6)) if (g.id !== mine) html += item("group\ttab\t" + id + "\t" + g.id, '<i class="dot c' + g.color + '"></i>Move to ' + (g.name ? esc(g.name) : "group"));
      if (mine) html += item("group\ttab\t" + id + "\t-1", "Remove from group");
      html += "<hr>";
    }
    html += item("close\t" + id, "Close") + item("others\t" + id, "Close other tabs");
    openMenu(html, e);
  };
  const showGroupMenu = (id, e) => {
    const g = (state.groups || []).find((x) => x.id === id);
    if (!g) return;
    tabMenuFor = -id;
    editing = id;
    editColor = g.color;
    let dots = "";
    for (let c = 0; c < 6; c++) dots += '<button class="dot c' + c + (c === g.color ? " on" : "") + '" data-color="' + c + '"></button>';
    openMenu('<input type="text" spellcheck="false" autocomplete="off" maxlength="40" placeholder="Name this group"><div class="dots">' + dots + "</div><hr>" + item("group\tungroup\t" + id, "Ungroup") + item("group\tclose\t" + id, "Close group"), e);
    const input = tabMenu.querySelector("input");
    input.value = g.name;
    send("focus\t1");
    setTimeout(() => input.focus(), 0);
    input.addEventListener("input", () => send("group\tedit\t" + id + "\t" + editColor + "\t" + input.value));
    input.addEventListener("keydown", (k) => { if (k.key === "Enter") hideTabMenu(); });
  };
  tabMenu.addEventListener("click", (e) => {
    const dot = e.target.closest ? e.target.closest("[data-color]") : null;
    if (dot) {
      editColor = Number(dot.dataset.color);
      for (const d of tabMenu.querySelectorAll("[data-color]")) d.className = "dot c" + d.dataset.color + (d === dot ? " on" : "");
      send("group\tedit\t" + editing + "\t" + editColor + "\t" + tabMenu.querySelector("input").value);
      return;
    }
    const chosen = e.target.closest ? e.target.closest(".item") : null;
    if (!chosen) return;
    const does = chosen.dataset.do;
    hideTabMenu();
    if (does.startsWith("others\t")) {
      const keep = Number(does.slice(7));
      for (const t of state.tabs) if (t.id !== keep && !t.pinned) send("close\t" + t.id);
    } else send(does);
  });
  // The find box (Ctrl+F): over the page, at the top right; what is typed is looked for in the page, Enter goes to the next match, Shift+Enter to the one before, Escape closes it.
  const findBar = document.createElement("div");
  findBar.id = "findbar";
  findBar.innerHTML = '<input type="text" spellcheck="false" autocomplete="off" placeholder="Find in page"><span class="count"></span><button class="prev" title="Previous">{{icon:chevron-left}}</button><button class="next" title="Next">{{icon:chevron-right}}</button><button class="shut" title="Close">{{icon:close}}</button>';
  document.body.appendChild(findBar);
  const findInput = findBar.querySelector("input"), findCount = findBar.querySelector(".count");
  const findAsk = (what) => send("find\t" + findInput.value + "\t" + what);
  const showFind = (result) => {
    if (!findInput.value) { findCount.textContent = ""; findCount.className = "count"; return; }
    findCount.textContent = result && result.count ? result.index + "/" + result.count : "0/0";
    findCount.className = "count" + (result && result.count ? "" : " none");
  };
  const closeFind = () => {
    if (!findOpen) return;
    findOpen = false;
    findBar.className = "";
    send("find\t\t3");
    syncOverlay();
  };
  const openFind = () => {
    findBar.setAttribute("style", "top:" + (barTop + 8) + "px;left:" + Math.max(0, window.innerWidth - FIND_WIDTH - 16) + "px");
    if (!findOpen) { findOpen = true; findBar.className = "open"; syncOverlay(); }
    findInput.focus();
    findInput.select();
    if (findInput.value) findAsk(0);
  };
  findInput.addEventListener("input", () => { if (findInput.value) findAsk(0); else { send("find\t\t3"); showFind(null); } });
  findInput.addEventListener("keydown", (e) => {
    if (e.key === "Enter") findAsk(e.shiftKey ? 2 : 1);
    else if (e.key === "Escape") closeFind();
  });
  findBar.querySelector(".prev").addEventListener("click", () => findAsk(2));
  findBar.querySelector(".next").addEventListener("click", () => findAsk(1));
  findBar.querySelector(".shut").addEventListener("click", closeFind);
  globalThis.__solarFindUi = { open: () => setTimeout(openFind, 0), show: showFind, close: closeFind, isOpen: () => findOpen };
  // The downloads: a button that is there while there is something in the list, and the list (a file is opened by pressing it, a download that goes on is stopped by its cross).
  const dlPanel = document.createElement("div");
  dlPanel.id = "dlpanel";
  document.body.appendChild(dlPanel);
  const dlButton = $("dlbutton");
  let downloads = [], seenDownload = 0;
  const bytes = (n) => (n < 1024 ? n + " B" : n < 1048576 ? (n / 1024).toFixed(0) + " KB" : n < 1073741824 ? (n / 1048576).toFixed(1) + " MB" : (n / 1073741824).toFixed(2) + " GB");
  const renderDownloads = () => {
    let html = '<div class="head"><span>Downloads</span>' + (downloads.some((d) => d.state !== "running") ? '<button data-do="dl-clear">Clear</button>' : "") + "</div>";
    if (!downloads.length) html += '<div class="none">Nothing has been downloaded.</div>';
    for (const d of downloads) {
      let meta = "", bar = "", action = "";
      if (d.asking) {
        meta = "Choose where to keep it";
        action = '<button data-do="dl-cancel\t' + d.id + '" title="Cancel">{{icon:close}}</button>';
      } else if (d.state === "running") {
        meta = d.total ? bytes(d.received) + " of " + bytes(d.total) : bytes(d.received);
        bar = '<div class="bar"><i style="width:' + (d.total ? Math.min(100, Math.round(100 * d.received / d.total)) : 30) + '%"></i></div>';
        action = '<button data-do="dl-cancel\t' + d.id + '" title="Cancel">{{icon:close}}</button>';
      } else if (d.state === "done") {
        meta = bytes(d.total || d.received);
        action = '<button data-do="dl-folder\t' + d.id + '" title="Show in folder">{{icon:open-in-new}}</button>';
      } else {
        meta = d.state === "failed" ? "Failed" : "Cancelled";
      }
      html += '<div class="file" data-open="' + (d.state === "done" ? d.id : 0) + '"><div class="info"><div class="name">' + esc(d.name) + '</div><div class="meta' + (d.state === "failed" ? " failed" : "") + '">' + meta + "</div>" + bar + "</div>" + action + "</div>";
    }
    html += '<button class="all" data-do="downloads-page">Show all downloads</button>';
    dlPanel.innerHTML = html;
    // (How tall the interface is to be while the list is open: the list, and room around it.)
    dlOverlay = 4 + 44 + Math.max(1, downloads.length) * 56 + 50 + (document.body.dataset.axis === "y" ? 88 - barTop : 0);
  };
  const placeDownloads = () => {
    // (Under the button, at the right; in the column that has everything, above its foot.)
    if (barTop === 0) dlPanel.setAttribute("style", "left:10px;bottom:56px");
    else dlPanel.setAttribute("style", "right:10px;top:" + (barTop + 4) + "px");
  };
  const setDownloads = (open) => {
    if (open === dlOpen) return;
    dlOpen = open;
    dlPanel.className = open ? "open" : "";
    if (open) { renderDownloads(); placeDownloads(); }
    syncOverlay();
  };
  // The button goes to the page of the downloads; the list that comes down is what shows when a download begins.
  dlButton.addEventListener("click", () => { setDownloads(false); send("downloads-page"); });
  dlPanel.addEventListener("mousedown", (e) => {
    const act = e.target.closest ? e.target.closest("button") : null;
    const file = e.target.closest ? e.target.closest(".file") : null;
    if (act && act.dataset.do) { send(act.dataset.do); if (act.dataset.do === "downloads-page") setDownloads(false); return; }
    if (file && Number(file.dataset.open) > 0) send("dl-open\t" + file.dataset.open);
  });
  dlPanel.addEventListener("click", (e) => {
    const act = e.target.closest ? e.target.closest("button") : null;
    if (act && act.dataset.do === "dl-clear") send("dl-clear");
  });
  globalThis.__solarDownloads = (list) => {
    downloads = list;
    const running = list.some((d) => d.state === "running");
    dlButton.className = list.length ? "on" + (running ? " busy" : "") : "";
    // A download that is new has its list shown.
    const newest = list.reduce((m, d) => Math.max(m, d.id), 0);
    if (newest > seenDownload) { seenDownload = newest; setTimeout(() => setDownloads(true), 0); }
    if (dlOpen) renderDownloads();
    if (dlOpen && !list.length) setTimeout(() => setDownloads(false), 0);
  };
  const setMenu = (open) => {
    if (open === menuOpen) return;
    menuOpen = open;
    menu.className = open ? "open" : "";
    syncOverlay();
  };
  $("menuButton").addEventListener("click", () => setMenu(!menuOpen));
  // (The star is inside the address field, which a click anywhere else on begins to edit.)
  if ($("star")) $("star").addEventListener("mousedown", (e) => { e.preventDefault(); e.stopPropagation(); send("bookmark"); });
  menu.addEventListener("click", (e) => {
    // (The zoom is changed with the menu left open, so that it can be changed again.)
    const zoom = e.target.closest ? e.target.closest("[data-zoom]") : null;
    if (zoom) { send("zoom\t" + zoom.dataset.zoom); return; }
    const item = e.target.closest ? e.target.closest(".item") : null;
    if (!item || !item.dataset.do) return;
    setMenu(false);
    if (item.dataset.do === "downloads") send("downloads-page");
    else if (item.dataset.do === "taskmanager") send("taskmanager-page");
    else if (item.dataset.do === "find") globalThis.__solarFindUi.open();
    else send(item.dataset.do);
  });
  document.addEventListener("mousedown", (e) => {
    if (menuOpen && !(e.target.closest && (e.target.closest("#menu") || e.target.closest("#menuButton")))) setMenu(false);
    if (tabMenuFor && !(e.target.closest && e.target.closest("#tabmenu"))) hideTabMenu();
    if (dlOpen && !(e.target.closest && (e.target.closest("#dlpanel") || e.target.closest("#dlbutton")))) setDownloads(false);
  });
  document.addEventListener("keydown", (e) => { if (e.key === "Escape") { if (menuOpen) setMenu(false); hideTabMenu(); setDownloads(false); } });
  $("wmin").addEventListener("click", () => send("min"));
  $("wmax").addEventListener("click", () => send("max"));
  // The buttons of the window are drawn alike (one line, one weight), not taken from the set of icons, whose signs for them are of different weights.
  const stroke = (shapes) => '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round">' + shapes + "</svg>";
  const minIcon = stroke('<path d="M3.5 8h9"/>');
  const maxIcon = stroke('<rect x="3.5" y="3.5" width="9" height="9" rx="1.8"/>');
  const restoreIcon = stroke('<rect x="3.5" y="6" width="6.5" height="6.5" rx="1.5"/><path d="M6 6V5a1.5 1.5 0 0 1 1.5-1.5H11A1.5 1.5 0 0 1 12.5 5v3.5A1.5 1.5 0 0 1 11 10h-1"/>');
  $("wmin").innerHTML = minIcon;
  $("wmax").innerHTML = maxIcon;
  $("wclose").innerHTML = stroke('<path d="M4.2 4.2l7.6 7.6M11.8 4.2l-7.6 7.6"/>');
  $("wclose").addEventListener("click", () => send("quit"));
  window.addEventListener("resize", reportDrag);
  $("back").addEventListener("click", () => send("back"));
  $("forward").addEventListener("click", () => send("forward"));
  $("reload").addEventListener("click", () => send("reload"));
  render();
  send("ready");
})();
