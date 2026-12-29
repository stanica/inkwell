/* The part of the Firefox app that runs beside the page. Positions are in the
 * page's pixels. */
const active = doc => {
  let e = doc.activeElement;
  while (e?.openOrClosedShadowRoot?.activeElement) e = e.openOrClosedShadowRoot.activeElement;
  return e;
};
const oneLine = s => (s || "").replace(/\s+/g, " ").trim();
let select = null;
/* Whether the page is still waiting for something it asked its site for. */
function fetching(win) {
  try { return win.docShell.QueryInterface(Ci.nsIDocumentLoader).loadGroup.requests.hasMoreElements() ? 1 : 0; } catch (e) { return 0; }
}

const commands = {
  /* scroll, with a picture of what is on the screen then. All in one, as a
   * busy page can take seconds to get to each thing it is asked. Nothing while
   * a page that is loading has nothing to show: measuring it before that makes
   * Firefox lay it out without its styles. */
  look(win, doc, [to, by, early]) {
    if (early && doc.readyState !== "complete" && !win.performance.getEntriesByName("first-contentful-paint").length) return null;
    const place = commands.scroll(win, doc, [to, by]);
    const scale = win.devicePixelRatio;
    const canvas = doc.createElementNS("http://www.w3.org/1999/xhtml", "canvas");
    const width = canvas.width = Math.round(win.innerWidth * scale);
    const height = canvas.height = Math.round(win.innerHeight * scale);
    const c = canvas.getContext("2d", { willReadFrequently: true, alpha: false });
    c.scale(scale, scale);
    c.drawWindow(win, 0, 0, win.innerWidth, win.innerHeight, "white", c.DRAWWINDOW_DRAW_VIEW | c.DRAWWINDOW_ASYNC_DECODE_IMAGES);
    return { place, width, height, pixels: new Uint8Array(c.getImageData(0, 0, width, height).data) };
  },
  /* Scrolls to row `to` if it isn't below 0, or by `by` when a box in the
   * page is what scrolls. Whether a box does, and the page's place and height. */
  scroll(win, doc, [to, by]) {
    const root = doc.scrollingElement || doc.documentElement;
    if (root.scrollHeight > win.innerHeight + 2) {
      if (to >= 0) win.scrollTo({ left: 0, top: to, behavior: "instant" });
      return [0, root.scrollTop, root.scrollHeight, fetching(win)].join(" ");
    }
    let e = doc.elementFromPoint(win.innerWidth / 2, win.innerHeight / 2);
    while (e && e !== root && !(e.scrollHeight > e.clientHeight + 20 && e.clientHeight > win.innerHeight / 3 &&
        /auto|scroll/.test(win.getComputedStyle(e).overflowY))) e = e.parentElement;
    const box = e && e !== root;
    if (box && by) e.scrollBy({ top: by, behavior: "instant" });
    return [box ? 1 : 0, 0, win.innerHeight, fetching(win)].join(" ");
  },
  /* The choices of the drop-down list at a point, one a line. */
  options(win, doc, [x, y]) {
    select = doc.elementFromPoint(x, y)?.closest("select");
    if (!select || select.disabled) return "";
    return [...select.options].slice(0, 200).map(o => oneLine(o.text) || "-").join("\n");
  },
  pick(win, doc, [i]) {
    if (!select) return;
    select.selectedIndex = i;
    for (const type of ["input", "change"]) select.dispatchEvent(new win.Event(type, { bubbles: true }));
  },
  tap(win, doc, [x, y]) {
    const mouse = (type, buttons) => win.synthesizeMouseEvent(type, x, y,
      { button: 0, buttons, clickCount: type === "mousemove" ? 0 : 1, modifiers: 0, inputSource: win.MouseEvent.MOZ_SOURCE_MOUSE },
      { isDOMEventSynthesized: false, isWidgetEventSynthesized: false, isAsyncEnabled: false });
    mouse("mousemove", 0);
    mouse("mousedown", 1);
    mouse("mouseup", 0);
  },
  /* The text field a tap at a point went into: whether it is a password, or a
   * search, its label and its text. */
  field(win, doc, [x, y]) {
    const e = active(doc);
    if (!e || e.disabled || e.readOnly) return "";
    const input = e.localName === "input" &&
      !/^(button|submit|reset|checkbox|radio|range|color|file|image|hidden|date|time|month|week|datetime-local)$/.test(e.type);
    if (!input && e.localName !== "textarea" && !e.isContentEditable) return "";
    const r = e.getBoundingClientRect();
    if (x < r.left - 30 || x > r.right + 30 || y < r.top - 30 || y > r.bottom + 30) return "";
    const search = e.type === "search" || /search/.test(e.getAttribute("role") || "") || /^(q|query|search|s)$/i.test(e.name || "") || e.enterKeyHint === "search";
    const label = oneLine(e.getAttribute("aria-label") || e.placeholder || e.labels?.[0]?.textContent || e.name).slice(0, 60);
    return [e.type === "password" ? 1 : 0, search ? 1 : 0, label, e.isContentEditable ? "" : (e.value || "").slice(0, 400).replace(/\n/g, " ")].join("\n");
  },
  type(win, doc, [text]) {
    const e = active(doc);
    if (!e) return;
    if (e.select) e.select(); else doc.execCommand("selectAll");
    doc.execCommand(text ? "insertText" : "delete", false, text);
  },
  enter(win) {
    const keys = Cc["@mozilla.org/text-input-processor;1"].createInstance(Ci.nsITextInputProcessor);
    if (!keys.beginInputTransactionForTests(win)) return;
    const key = new win.KeyboardEvent("", { key: "Enter", code: "Enter", keyCode: win.KeyboardEvent.DOM_VK_RETURN });
    keys.keydown(key);
    keys.keyup(key);
  },
};

export class InkwellChild extends JSWindowActorChild {
  receiveMessage({ name, data }) {
    return commands[name](this.contentWindow, this.document, data);
  }
}
