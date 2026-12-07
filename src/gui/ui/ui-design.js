// What the user made of the interface in the settings' editor (the "design" setting), and the style it comes to. The interface applies it to itself; the
// editor draws its preview from the same.
const solarDesign = (() => {
  const ITEMS = {
    back: { element: "#back", name: "Back" },
    forward: { element: "#forward", name: "Forward" },
    reload: { element: "#reload", name: "Reload" },
    home: { element: "#xhome", name: "Home", extra: true },
    field: { element: "#field", name: "Address field", fixed: true },
    bookmarks: { element: "#xbookmarks", name: "Bookmarks", extra: true },
    history: { element: "#xhistory", name: "History", extra: true },
    downloads: { element: "#dlbutton", name: "Downloads" },
    settings: { element: "#xsettings", name: "Settings", extra: true },
    menu: { element: "#menuButton", name: "Menu", fixed: true },
  };
  const USUAL = ["back", "forward", "reload", "field", "downloads", "menu"];
  // What can be changed of each part: [least, most, as it is in the layouts "top", "side" and "sidebar"].
  const NUMBERS = {
    tabRadius: [0, 18, 9, 8, 10], tabWidth: [100, 300, 220, 0, 0], tabHeight: [26, 52, 0, 36, 38],
    stripHeight: [32, 54, 38, 0, 0], barHeight: [36, 64, 42, 48, 0],
    fieldRadius: [0, 22, 9, 9, 12], fieldHeight: [26, 44, 32, 34, 40],
    buttonRadius: [0, 20, 7, 8, 8], buttonSize: [26, 40, 32, 34, 32],
    sideWidth: [190, 360, 0, 240, 272],
  };
  const COLORS = ["stripColor", "barColor", "fieldColor"];

  const parse = (text) => {
    let given = {};
    try { given = JSON.parse(text || "{}") || {}; } catch (e) { given = {}; }
    const design = {};
    for (const key in NUMBERS) if (typeof given[key] === "number") design[key] = Math.round(Math.max(NUMBERS[key][0], Math.min(NUMBERS[key][1], given[key])));
    for (const key of COLORS) if (/^#[0-9a-f]{6}$/i.test(given[key])) design[key] = given[key];
    if (Array.isArray(given.items)) {
      const items = given.items.filter((id, i) => ITEMS[id] && given.items.indexOf(id) === i);
      for (const id in ITEMS) if (ITEMS[id].fixed && !items.includes(id)) items.push(id);
      design.items = items;
    }
    return design;
  };

  const usual = (key, layout) => NUMBERS[key][layout === "side" ? 3 : layout === "sidebar" ? 4 : 2];
  const dark = (color) => (parseInt(color.slice(1, 3), 16) * 299 + parseInt(color.slice(3, 5), 16) * 587 + parseInt(color.slice(5, 7), 16) * 114) / 1000 < 128;

  // `layout`: "top", "side" or "sidebar" (which document it is); `at`: where the tabs are; `side`: which side the column is at.
  const css = (design, layout, at, side) => {
    let out = "";
    const rule = (selector, body) => { out += selector + " { " + body + " }\n"; };
    const px = (name, value) => name + ": " + value + "px !important; ";
    const has = (key) => design[key] !== undefined;
    const value = (key) => (has(key) ? design[key] : usual(key, layout));

    if (design.items) {
      for (const id in ITEMS) {
        const place = design.items.indexOf(id);
        if (place < 0) rule(ITEMS[id].element, "display: none !important;");
        else rule(ITEMS[id].element, "order: " + (place + 1) + " !important;" + (ITEMS[id].extra ? " display: flex !important;" : ""));
      }
      rule("#drag", "order: 89;");
      rule("#controls", "order: 90;");
    }

    // Colours, and a text that can be read on them.
    let vars = "";
    for (const [key, name] of [["stripColor", "--strip"], ["barColor", "--bar"], ["fieldColor", "--field"]]) if (has(key)) vars += name + ": " + design[key] + " !important; ";
    const ground = design.barColor || design.stripColor;
    if (ground) {
      vars += dark(ground)
        ? "--text: #eceef4 !important; --dim: #a4abbb !important; --icon: #d6dae4 !important; --icon-off: #59606f !important; --field-focus: #14161b !important; --tab-hover: rgba(255,255,255,0.08) !important; --button-hover: rgba(255,255,255,0.12) !important; --bar-edge: rgba(0,0,0,0.35) !important; "
        : "--text: #1d2026 !important; --dim: #5d6472 !important; --icon: #3d4351 !important; --icon-off: #b3b8c4 !important; --field-focus: #ffffff !important; --tab-hover: rgba(255,255,255,0.55) !important; --button-hover: rgba(30,40,70,0.09) !important; --bar-edge: rgba(0,0,0,0.12) !important; ";
      if (design.barColor && !has("fieldColor")) vars += "--field: " + (dark(ground) ? "rgba(255,255,255,0.09)" : "rgba(0,0,0,0.06)") + " !important; ";
    }
    if (vars) rule(":root, :root[data-colors]", vars);

    if (has("tabRadius")) rule(".tab", "border-radius: " + (layout !== "top" ? design.tabRadius + "px" : at === "bottom" ? "0 0 " + design.tabRadius + "px " + design.tabRadius + "px" : design.tabRadius + "px " + design.tabRadius + "px 0 0") + " !important;");
    if (layout === "top" && has("tabWidth")) rule(".tab:not(.pinned)", px("width", design.tabWidth) + px("flex-basis", design.tabWidth));
    if (layout !== "top" && has("tabHeight")) rule(".tab:not(.pinned)", px("height", design.tabHeight));
    if (has("fieldRadius")) rule("#field", px("border-radius", design.fieldRadius));
    const barButtons = "#bar > button, #sidehead > button, #foot > button";
    if (has("buttonRadius")) rule(barButtons, px("border-radius", design.buttonRadius));
    if (has("buttonSize")) rule(barButtons, px("width", design.buttonSize) + px("height", design.buttonSize));

    // The sizes that move the web page.
    const strip = layout === "top" ? value("stripHeight") : 0;
    const bar = layout === "sidebar" ? 0 : value("barHeight");
    if (has("fieldHeight")) rule("#field", px("height", bar ? Math.min(design.fieldHeight, bar - 4) : design.fieldHeight));
    if (layout === "top" && has("stripHeight")) {
      rule("#strip", px("height", strip));
      rule(".tab", px("height", strip - 6));
    }
    if (bar && has("barHeight")) rule("#bar", px("height", bar));
    if ((layout === "top" && (has("stripHeight") || has("barHeight"))) || (layout === "side" && has("barHeight"))) {
      const top = at === "bottom" ? bar : strip + bar;
      rule(":root:root", px("--page-top", top) + (at === "bottom" ? px("--page-bottom", strip) : ""));
      rule("#menu", px("top", top + 4));
      rule("#ask, #print", px("top", top));
      if (layout === "side") rule("#progress", px("top", top - 1));
    }
    if (layout !== "top" && has("sideWidth")) {
      const width = design.sideWidth, edge = side === "right" ? "right" : "left";
      rule("#side", px("width", width));
      rule(":root:root", px("--page-" + edge, width));
      if (layout === "side") rule("#bar", px(edge, width));
      rule("#ask, #print", px(edge, width));
    }
    return out;
  };

  return { ITEMS, USUAL, NUMBERS, parse, usual, css };
})();
