/* The Firefox app's window: one page and nothing else. It stands in for
 * Firefox's own window, whose toolbars, tabs and services took most of a
 * start that this app never showed. It connects to the app over a socket and
 * does what it is asked. Messages are "length:json", [0,id,command,arguments]
 * in and [1,id,error,{value}] back. */
"use strict";
const { SafeBrowsing } = ChromeUtils.importESModule("resource://gre/modules/SafeBrowsing.sys.mjs");
const { RemoteSecuritySettings } = ChromeUtils.importESModule("resource://gre/modules/psm/RemoteSecuritySettings.sys.mjs");

let page, out;

/* Extensions ask for these (see ext-parent.js): who wants to hear how the
 * page is loading. */
const pageListeners = window.pageListeners = new Set();
const tellAll = (name, args) => { for (const l of pageListeners) try { l[name]?.(page, ...args); } catch (e) { console.error(e); } };
const progress = {
  onStateChange(...args) { tellAll("onStateChange", args); },
  onLocationChange(...args) { tellAll("onLocationChange", args); },
  QueryInterface: ChromeUtils.generateQI(["nsIWebProgressListener", "nsISupportsWeakReference"]),
};

/* uBlock Origin, from Mozilla's site. Firefox checks its signature. */
const UBLOCK = "uBlock0@raymondhill.net";
const UBLOCK_FROM = "https://addons.mozilla.org/firefox/downloads/latest/ublock-origin/latest.xpi";
let wired = false;
/* One change at a time: the one from starting may still be busy. */
let changing = Promise.resolve();
function ublock(on) {
  const change = changing.then(() => setUblock(on));
  changing = change.catch(() => {});
  return change;
}
async function setUblock(on) {
  if (!wired) {
    /* How extensions and Firefox talk, which its own window would set up. */
    wired = true;
    ChromeUtils.registerProcessActor("ExtensionContent", {
      child: { esModuleURI: "resource://gre/modules/ExtensionContent.sys.mjs" },
      includeParent: true,
    });
    ChromeUtils.registerWindowActor("Conduits", {
      parent: { esModuleURI: "resource://gre/modules/ConduitsParent.sys.mjs" },
      child: { esModuleURI: "resource://gre/modules/ConduitsChild.sys.mjs" },
      allFrames: true,
    });
    /* It says so when its window is up: extensions wait for these. */
    Services.obs.notifyObservers(window, "browser-delayed-startup-finished");
    Services.obs.notifyObservers(null, "extensions-late-startup");
  }
  const { AddonManager } = ChromeUtils.importESModule("resource://gre/modules/AddonManager.sys.mjs");
  let addon = await AddonManager.getAddonByID(UBLOCK);
  if (on && !addon) {
    const install = await AddonManager.getInstallForURL(UBLOCK_FROM, { telemetryInfo: { source: "inkwell" } });
    /* A download that stands still for 20 seconds has failed. */
    let still, failed;
    const stuck = new Promise((_, reject) => { failed = reject; });
    const wait = () => {
      clearTimeout(still);
      still = setTimeout(() => { failed(new Error("uBlock Origin's download stopped")); install.cancel(); }, 20000);
    };
    install.addListener({
      onDownloadProgress: wait,
      onDownloadEnded(i) { clearTimeout(still); return i.addon?.id === UBLOCK; },
    });
    wait();
    try { addon = await Promise.race([install.install(), stuck]); }
    finally { clearTimeout(still); }
  }
  if (addon && on === addon.userDisabled) await (on ? addon.enable() : addon.disable());
  Services.prefs.setBoolPref("inkwell.ublock.here", !!addon);
  return addon?.isActive ? 1 : 0;
}

/* The page stays until the one it was sent to takes its place. Until then, or
 * until nothing came of that, the app is told about the new one only. */
let leaving = null;
const here = () => page.browsingContext.currentWindowGlobal?.innerWindowId;
function left() {
  if (leaving && (here() !== leaving.id || (!page.webProgress.isLoadingDocument && Date.now() - leaving.since > 3000))) leaving = null;
  return !leaving;
}
/* An address as it can be shown: without a name and password to log in with. */
function shown(uri) { try { return Services.io.createExposableURI(uri).spec; } catch (e) { return uri?.spec ?? ""; } }
const inPage = (name, args) => page.browsingContext.currentWindowGlobal.getActor("Inkwell").sendQuery(name, args);

/* Light pages: scripts are off, but for the sites someone turned them on for.
 * That is settled as each page is asked for, redirects too. */
const LIGHT = "inkwell.light", FULL = "inkwell.full";
const fullSites = () => Services.prefs.getStringPref(FULL, "").split(" ").filter(Boolean);
function site(uri) {
  if (!uri?.schemeIs("http") && !uri?.schemeIs("https")) return "";
  try { return Services.eTLD.getBaseDomain(uri); } catch (e) { return uri.host; } /* an address in numbers */
}
/* 0: the setting is off, or this isn't a site. 1: a light page. 2: a site with its scripts. */
function light(uri) {
  const s = Services.prefs.getBoolPref(LIGHT, false) && site(uri);
  return s ? (fullSites().includes(s) ? 2 : 1) : 0;
}
/* The page asked its site for something since it was last looked at. */
let asked = false;
function withAsked(place) {
  const more = asked;
  asked = false;
  return more ? place.replace(/0$/, "1") : place;
}
const onRequest = {
  observe(channel) {
    const { loadInfo, URI } = channel.QueryInterface(Ci.nsIHttpChannel);
    if (loadInfo?.browsingContext?.top === page.browsingContext) asked = true;
    if (loadInfo?.externalContentPolicyType !== Ci.nsIContentPolicy.TYPE_DOCUMENT || loadInfo.browsingContext !== page.browsingContext) return;
    const allow = light(URI) !== 1;
    if (page.browsingContext.allowJavascript !== allow) page.browsingContext.allowJavascript = allow;
  },
};

const commands = {
  /* Loading, whether there is a page to go back to and if it is a light one,
   * address, title, and why it couldn't be shown. */
  state() {
    if (!left()) return ["1", (page.canGoBack ? "1" : "0") + light(URL.parse(leaving.url)?.URI), (shown(URL.parse(leaving.url)?.URI) || leaving.url).slice(0, 2000), "", ""].join("\n");
    const at = page.browsingContext.currentWindowGlobal?.documentURI?.spec || "";
    const bad = /^about:(neterror|certerror|blocked)\?(?:.*&)?e=([^&]*)/.exec(at);
    return [
      page.webProgress.isLoadingDocument ? 1 : 0,
      (page.canGoBack ? "1" : "0") + light(page.currentURI),
      shown(page.currentURI).slice(0, 2000),
      page.contentTitle.slice(0, 200).replace(/\s+/g, " "),
      bad ? bad[1] + " " + bad[2] : "",
    ].join("\n");
  },
  go([url]) {
    /* Going back skips pages nobody used, so that a site can't trap anyone.
     * Whoever types an address did use the one they were on. */
    const past = page.browsingContext.sessionHistory;
    if (past?.count) past.getEntryAtIndex(past.index).hasUserInteraction = true;
    leaving = { id: here(), url, since: Date.now() };
    page.fixupAndLoadURIString(url, { triggeringPrincipal: Services.scriptSecurityManager.createNullPrincipal({}) });
  },
  back() { page.goBack(); },
  stop() { leaving = null; page.stop(); },
  reload() { page.reload(); },
  zoom([z]) { page.fullZoom = z; },
  /* The settings that can change while it runs. Whether uBlock Origin is on. */
  prefs(list) { for (const [name, value] of list) (typeof value === "string" ? Services.prefs.setStringPref : Services.prefs.setBoolPref)(name, value); },
  /* Scripts on or off for the site that is open. */
  full([on]) {
    const s = site(page.currentURI);
    if (!s) return;
    const others = fullSites().filter(x => x !== s);
    Services.prefs.setStringPref(FULL, (on ? [...others, s] : others).slice(-300).join(" "));
    Services.prefs.savePrefFile(null);
    page.reload();
  },
  ublock([on]) { return ublock(!!on); },
  /* A picture of the page from row y on, n rows, at zoom z. Rows are in the
   * page's pixels; 0 rows is what is on Firefox's own screen. */
  async shot([y, n, z]) {
    if (page.fullZoom !== z) page.fullZoom = z;
    const rect = n ? new DOMRect(0, y, innerWidth / z, n) : null;
    const m = await page.browsingContext.currentWindowGlobal.drawSnapshot(rect, devicePixelRatio * z, "white");
    const { width, height } = m;
    const x = new OffscreenCanvas(width, height).getContext("2d", { willReadFrequently: true });
    x.drawImage(m, 0, 0);
    m.close();
    await IOUtils.write("/dev/shm/page.raw", new Uint8Array(x.getImageData(0, 0, width, height).data.buffer));
    return width + " " + height;
  },
  /* What the page's look() says, with the picture in the file. */
  async look(a) {
    const seen = left() && await inPage("look", a);
    if (!seen) return "";
    await IOUtils.write("/dev/shm/page.raw", seen.pixels);
    return withAsked(seen.place) + " " + seen.width + " " + seen.height;
  },
  async scroll(a) { return withAsked(await inPage("scroll", a)); },
  options: a => inPage("options", a),
  pick: a => inPage("pick", a),
  tap: a => inPage("tap", a),
  field: a => inPage("field", a),
  type: a => inPage("type", a),
  enter: a => inPage("enter", a),
  quit() { setTimeout(quit, 0); },
};

function quit() { Services.startup.quit(Services.startup.eForceQuit); }

function send(message) {
  const bytes = new TextEncoder().encode(JSON.stringify(message));
  let s = bytes.length + ":";
  for (let i = 0; i < bytes.length; i += 8192) s += String.fromCharCode(...bytes.subarray(i, i + 8192));
  try { out.writeBytes(s, s.length); } catch (e) { quit(); }
}

async function obey([, id, name, args]) {
  try {
    if (!Object.hasOwn(commands, name)) throw new Error("no command " + name);
    send([1, id, null, { value: String((await commands[name](args)) ?? "") }]);
  } catch (e) {
    send([1, id, String(e).slice(0, 200), null]);
  }
}

function connect() {
  const file = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
  file.initWithPath("/run/inkwell.sock");
  const transport = Cc["@mozilla.org/network/socket-transport-service;1"]
    .getService(Ci.nsISocketTransportService).createUnixDomainTransport(file);
  out = Cc["@mozilla.org/binaryoutputstream;1"].createInstance(Ci.nsIBinaryOutputStream);
  out.setOutputStream(transport.openOutputStream(Ci.nsITransport.OPEN_BLOCKING, 0, 0));
  const pump = Cc["@mozilla.org/network/input-stream-pump;1"].createInstance(Ci.nsIInputStreamPump);
  pump.init(transport.openInputStream(0, 0, 0), 0, 0, false);
  let had = "";
  pump.asyncRead({
    onStartRequest() {},
    onDataAvailable(request, stream, offset, count) {
      const bytes = Cc["@mozilla.org/binaryinputstream;1"].createInstance(Ci.nsIBinaryInputStream);
      bytes.setInputStream(stream);
      had += bytes.readBytes(count);
      for (;;) {
        const colon = had.indexOf(":"), n = parseInt(had, 10);
        if (colon < 0 || had.length < colon + 1 + n) break;
        const body = Uint8Array.from(had.substr(colon + 1, n), c => c.charCodeAt(0));
        had = had.slice(colon + 1 + n);
        obey(JSON.parse(new TextDecoder().decode(body)));
      }
    },
    onStopRequest() { quit(); }, /* the app is gone */
  });
}

window.addEventListener("load", () => {
  page = document.getElementById("page");
  ChromeUtils.registerWindowActor("Inkwell", { child: { esModuleURI: "chrome://inkwell/content/child.sys.mjs" }, messageManagerGroups: ["browsers"] });
  /* Without its page there is nothing left to show: the app starts it again. */
  page.addEventListener("oop-browser-crashed", quit);
  /* Nobody can see a dialog, and the page would wait for it for ever. */
  Services.ww.registerNotification((win, topic) => {
    if (topic === "domwindowopened" && win !== window) win.addEventListener("load", () => win.close(), { once: true });
  });
  page.addProgressListener(progress, Ci.nsIWebProgress.NOTIFY_ALL);
  Services.obs.addObserver(onRequest, "http-on-modify-request");
  page.focus();
  connect();
  /* Someone may have changed it while Firefox wasn't running. */
  const want = Services.prefs.getBoolPref("inkwell.ublock", false);
  if (want || Services.prefs.getBoolPref("inkwell.ublock.here", false)) ublock(want).catch(console.error);
  /* Firefox's own window would start these: the lists of trackers and of
   * deceptive and harmful sites, and the updates of revoked certificates. */
  SafeBrowsing.init();
  ChromeUtils.idleDispatch(async () => {
    RemoteSecuritySettings.init();
    /* The first list of those is large. If Firefox was closed before it was
     * here it would try again in a day: make that now. */
    if (!(await IOUtils.exists(PathUtils.join(PathUtils.profileDir, "security_state", "crlite.filter"))))
      Services.prefs.clearUserPref("app.update.lastUpdateTime.services-settings-poll-changes");
  });
}, { once: true });
