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
  const COLORS = ["stripColor", "barColor", "fieldColor", "accentColor"];  // (in the order a theme has them)
  // The shapes to choose from. The first of each is what a layout has by itself (for tabs: "joined" along the top and bottom, "floating" in a column).
  const STYLES = {
    tabStyle: ["joined", "floating", "underline", "blocks"],
    fieldStyle: ["soft", "pill", "square", "outline", "line"],
    buttonStyle: ["plain", "filled", "round", "outline"],
  };

  const parse = (text) => {
    let given = {};
    try { given = JSON.parse(text || "{}") || {}; } catch (e) { given = {}; }
    const design = {};
    for (const key in NUMBERS) if (typeof given[key] === "number") design[key] = Math.round(Math.max(NUMBERS[key][0], Math.min(NUMBERS[key][1], given[key])));
    for (const key of COLORS) if (/^#[0-9a-f]{6}$/i.test(given[key])) design[key] = given[key];
    for (const key in STYLES) if (STYLES[key].includes(given[key])) design[key] = given[key];
    if (Array.isArray(given.items)) {
      const items = given.items.filter((id, i) => ITEMS[id] && given.items.indexOf(id) === i);
      for (const id in ITEMS) if (ITEMS[id].fixed && !items.includes(id)) items.push(id);
      design.items = items;
    }
    return design;
  };

  const usual = (key, layout) => NUMBERS[key][layout === "side" ? 3 : layout === "sidebar" ? 4 : 2];
  const dark = (color) => (parseInt(color.slice(1, 3), 16) * 299 + parseInt(color.slice(3, 5), 16) * 587 + parseInt(color.slice(5, 7), 16) * 114) / 1000 < 140;
  // The four colours of the theme in use (null: the light or dark theme's own).
  const palette = (themes, name) => {
    const found = (themes || []).find((t) => t.name === name);
    return found ? found.colors : null;
  };
  // The colours in force: the theme's, and over it what was picked by hand.
  const colorsOf = (design, theme) => COLORS.map((key, i) => design[key] || (theme ? theme[i] : ""));
  // A text that can be read on a colour.
  const inks = (ground) => (dark(ground)
    ? "--text: #eef0f6 !important; --dim: rgba(238, 240, 246, 0.72) !important; --icon: #dde0ea !important; --icon-off: rgba(238, 240, 246, 0.32) !important; --tab-hover: rgba(255, 255, 255, 0.09) !important; --button-hover: rgba(255, 255, 255, 0.13) !important; --button-down: rgba(255, 255, 255, 0.2) !important; "
    : "--text: #1b1e25 !important; --dim: rgba(27, 30, 37, 0.68) !important; --icon: #333845 !important; --icon-off: rgba(27, 30, 37, 0.3) !important; --tab-hover: rgba(255, 255, 255, 0.45) !important; --button-hover: rgba(20, 28, 55, 0.1) !important; --button-down: rgba(20, 28, 55, 0.17) !important; ");

  // `layout`: "top", "side" or "sidebar" (which document it is); `at`: where the tabs are; `side`: which side the column is at.
  // With a `scope` the rules are for the picture of the browser inside that element (the editor's), and not for a whole document.
  const css = (design, layout, at, side, scope, theme) => {
    let out = "";
    const scoped = (selector) => selector.split(", ").map((one) => (one.startsWith(":root") ? scope : scope + " " + one)).join(", ");
    const rule = (selector, body) => { out += (scope ? scoped(selector) : selector) + " { " + body + " }\n"; };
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

    // Colours, and over each a text that can be read on it.
    const [strip_, bar_, field_, accent] = colorsOf(design, theme);
    let vars = "";
    if (strip_) vars += "--strip: " + strip_ + " !important; ";
    if (accent) vars += "--accent: " + accent + " !important; ";
    const ground = bar_ || strip_;
    if (ground) {
      if (bar_) vars += "--bar: " + bar_ + " !important; ";
      vars += inks(ground) + "--bar-edge: " + (dark(ground) ? "rgba(0, 0, 0, 0.35)" : "rgba(0, 0, 0, 0.13)") + " !important; --field-focus: " + (dark(ground) ? "#14161b" : "#ffffff") + " !important; ";
    }
    const fill = field_ || (ground ? (dark(ground) ? "rgba(255, 255, 255, 0.09)" : "rgba(0, 0, 0, 0.06)") : "");
    if (fill) vars += "--field: " + fill + " !important; --field-hover: " + fill + " !important; ";
    if (vars) rule(":root", vars);
    if (strip_) {
      rule("#strip, #side", inks(strip_) + "color: var(--text);");
      if (bar_) rule(".tab.active", inks(bar_) + "color: var(--text) !important;");
    }
    if (field_) rule("#field", inks(field_));
    if (field_) rule("#field.focused", inks(dark(ground || field_) ? "#000000" : "#ffffff"));

    const horizontal = layout === "top", below = at === "bottom";
    const pad = layout === "sidebar" ? 10 : 8;  // (what the column leaves at the sides of its tabs)
    const radius = has("tabRadius") ? design.tabRadius : usual("tabRadius", layout);
    const stripHeight = horizontal ? value("stripHeight") : 0;
    const tabStyle = design.tabStyle || (horizontal ? "joined" : "floating");
    if (design.tabStyle && horizontal) {
      if (tabStyle === "floating") {
        rule("#tabs", "gap: 4px !important;");
        rule(".tab", px("height", stripHeight - 10) + px("border-radius", radius) + px(below ? "margin-top" : "margin-bottom", 5));
        rule(".tab.active", "box-shadow: 0 1px 3px rgba(10, 16, 36, 0.22) !important;");
      } else if (tabStyle === "underline") {
        rule(".tab", px("height", stripHeight) + "border-radius: 0 !important; ");
        rule(".tab.active", "background: transparent !important; box-shadow: inset 0 " + (below ? "2px" : "-2px") + " 0 var(--accent) !important;");
      } else if (tabStyle === "blocks") {
        rule("#strip", "padding-left: 0 !important;");
        rule("#tabs", "gap: 0 !important;");
        rule(".tab", px("height", stripHeight) + "border-radius: 0 !important; border-right: 1px solid var(--bar-edge) !important;");
      }
    } else if (design.tabStyle) {
      if (tabStyle === "joined") {
        // (The tab in front reaches the page's side of the column.)
        const edge = side === "right" ? "left" : "right";
        rule(".tab.active:not(.pinned)", "box-shadow: none !important; width: calc(100% + " + pad + "px) !important; " + px("margin-" + edge, -pad)
          + "border-radius: " + (side === "right" ? "0 " + radius + "px " + radius + "px 0" : radius + "px 0 0 " + radius + "px") + " !important;");
      } else if (tabStyle === "underline") {
        rule(".tab", "border-radius: 0 !important;");
        rule(".tab.active", "background: transparent !important; box-shadow: inset 3px 0 0 var(--accent) !important;");
      } else if (tabStyle === "blocks") {
        rule(".tab:not(.pinned)", "width: calc(100% + " + 2 * pad + "px) !important; " + px("margin-left", -pad) + px("margin-right", -pad) + px("margin-bottom", 0)
          + "border-radius: 0 !important; border-bottom: 1px solid var(--bar-edge) !important;");
        rule(".tab.active", "box-shadow: none !important;");
      }
    }

    const barButtons = "#bar > button, #sidehead > button, #foot > button";
    const field = design.fieldStyle;
    if (field === "pill") rule("#field", "border-radius: 99px !important;");
    else if (field === "square") rule("#field", "border-radius: 0 !important;");
    else if (field === "outline") rule("#field:not(.focused)", "background: transparent !important; box-shadow: inset 0 0 0 1px rgba(128, 134, 150, 0.55) !important;");
    else if (field === "line") {
      rule("#field", "border-radius: 0 !important;");
      rule("#field:not(.focused)", "background: transparent !important; box-shadow: inset 0 -1px 0 rgba(128, 134, 150, 0.7) !important;");
    }
    if (design.buttonStyle === "filled") rule(barButtons, "background: var(--field) !important;");
    else if (design.buttonStyle === "round") rule(barButtons, "background: var(--field) !important; border-radius: 99px !important;");
    else if (design.buttonStyle === "outline") rule(barButtons, "box-shadow: inset 0 0 0 1px rgba(128, 134, 150, 0.45) !important;");

    if (has("tabRadius") && (tabStyle === "joined" || tabStyle === "floating") && !(design.tabStyle === "joined" && !horizontal)) rule(".tab", "border-radius: " + (layout !== "top" || design.tabStyle === "floating" ? design.tabRadius + "px" : at === "bottom" ? "0 0 " + design.tabRadius + "px " + design.tabRadius + "px" : design.tabRadius + "px " + design.tabRadius + "px 0 0") + " !important;");
    if (layout === "top" && has("tabWidth")) rule(".tab:not(.pinned)", px("width", design.tabWidth) + px("flex-basis", design.tabWidth));
    if (layout !== "top" && has("tabHeight")) rule(".tab:not(.pinned)", px("height", design.tabHeight));
    if (has("fieldRadius")) rule("#field", px("border-radius", design.fieldRadius));
    if (has("buttonRadius")) rule(barButtons, px("border-radius", design.buttonRadius));
    if (has("buttonSize")) rule(barButtons, px("width", design.buttonSize) + px("height", design.buttonSize));

    // The sizes that move the web page.
    const strip = layout === "top" ? value("stripHeight") : 0;
    const bar = layout === "sidebar" ? 0 : value("barHeight");
    if (has("fieldHeight")) rule("#field", px("height", bar ? Math.min(design.fieldHeight, bar - 4) : design.fieldHeight));
    if (layout === "top" && has("stripHeight")) {
      rule("#strip", px("height", strip));
      if (!design.tabStyle || design.tabStyle === "joined") rule(".tab", px("height", strip - 6));
    }
    if (bar && has("barHeight")) rule("#bar", px("height", bar));
    if (!scope && ((layout === "top" && (has("stripHeight") || has("barHeight"))) || (layout === "side" && has("barHeight")))) {
      const top = at === "bottom" ? bar : strip + bar;
      rule(":root:root", px("--page-top", top) + (at === "bottom" ? px("--page-bottom", strip) : ""));
      rule("#menu", px("top", top + 4));
      rule("#ask, #print", px("top", top));
      if (layout === "side") rule("#progress", px("top", top - 1));
    }
    if (layout !== "top" && has("sideWidth")) {
      const width = design.sideWidth, edge = side === "right" ? "right" : "left";
      rule("#side", px("width", width));
      if (!scope) rule(":root:root", px("--page-" + edge, width));
      if (layout === "side") rule("#bar", px(edge, width));
      rule("#ask, #print", px(edge, width));
    }
    return out;
  };

  return { ITEMS, USUAL, NUMBERS, STYLES, COLORS, parse, usual, palette, colorsOf, css };
})();
