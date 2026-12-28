"use strict";
/* What extensions need to know about a browser's windows and tabs. Firefox
 * keeps that with its own window; here there is one window with one page in
 * it, which is tab 1. The rest of the extension support is Firefox's. */
/* global TabBase, TabTrackerBase, TabManagerBase, WindowBase, WindowTrackerBase, WindowManagerBase */
var { ExtensionError } = ExtensionUtils;
var { defineLazyGetter } = ExtensionCommon;

const TAB = 1;
const thePage = () => Services.wm.getMostRecentWindow("navigator:browser")?.document.getElementById("page") ?? null;

class TabTracker extends TabTrackerBase {
  init() {}
  getId(page) { return page === thePage() ? TAB : -1; }
  getTab(id, otherwise = undefined) {
    const page = id === TAB ? thePage() : null;
    if (page) return page;
    if (otherwise !== undefined) return otherwise;
    throw new ExtensionError(`Invalid tab ID: ${id}`);
  }
  getTabForBrowser(browser) { return browser === thePage() ? browser : null; }
  getBrowserData(browser) {
    const page = browser === thePage();
    return { tabId: page ? TAB : -1, windowId: page ? windowTracker.getId(browser.documentGlobal) : -1 };
  }
  get activeTab() { return thePage(); }
}

class WindowTracker extends WindowTrackerBase {
  addProgressListener(window, listener) { window.pageListeners.add(listener); }
  removeProgressListener(window, listener) { window.pageListeners.delete(listener); }
}

const windowTracker = new WindowTracker();
const tabTracker = new TabTracker();
Object.assign(global, { tabTracker, windowTracker });

class Tab extends TabBase {
  get _favIconUrl() { return null; }
  get attention() { return false; }
  get audible() { return false; }
  get autoDiscardable() { return false; }
  get browser() { return this.nativeTab; }
  get discarded() { return false; }
  get hidden() { return false; }
  get sharingState() { return { screen: undefined, camera: false, microphone: false }; }
  get cookieStoreId() { return getCookieStoreIdForTab(this, this.nativeTab); }
  get openerTabId() { return null; }
  get height() { return this.nativeTab.clientHeight; }
  get width() { return this.nativeTab.clientWidth; }
  get index() { return 0; }
  get mutedInfo() { return { muted: false }; }
  get lastAccessed() { return Date.now(); }
  get pinned() { return false; }
  get active() { return true; }
  get highlighted() { return true; }
  get status() { return this.nativeTab.webProgress?.isLoadingDocument ? "loading" : "complete"; }
  get window() { return this.nativeTab.documentGlobal; }
  get windowId() { return windowTracker.getId(this.window); }
  get isArticle() { return false; }
  get isInReaderMode() { return false; }
  get successorTabId() { return -1; }
  get groupId() { return -1; }
  get splitViewId() { return -1; }
}

class Window extends WindowBase {
  get _title() { return ""; }
  get focused() { return true; }
  get top() { return 0; }
  get left() { return 0; }
  get width() { return this.window.innerWidth; }
  get height() { return this.window.innerHeight; }
  get incognito() { return false; }
  get alwaysOnTop() { return false; }
  get isLastFocused() { return true; }
  get state() { return "normal"; }
  *getTabs() { yield this.activeTab; }
  *getHighlightedTabs() { yield this.activeTab; }
  get activeTab() { return this.extension.tabManager.getWrapper(thePage()); }
  getTabAtIndex(i) { return i === 0 ? this.activeTab : undefined; }
}
Object.assign(global, { Tab, Window });

class TabManager extends TabManagerBase {
  get(id, otherwise = undefined) {
    const page = tabTracker.getTab(id, otherwise);
    return page ? this.getWrapper(page) : otherwise;
  }
  canAccessTab() { return true; }
  wrapTab(page) { return new Tab(this.extension, page, tabTracker.getId(page)); }
}

class WindowManager extends WindowManagerBase {
  get(id, context) { return this.getWrapper(windowTracker.getWindow(id, context)); }
  *getAll(context) {
    for (const window of windowTracker.browserWindows()) if (this.canAccessWindow(window, context)) yield this.getWrapper(window);
  }
  wrapWindow(window) { return new Window(this.extension, window, windowTracker.getId(window)); }
}

extensions.on("startup", (type, extension) => {
  defineLazyGetter(extension, "tabManager", () => new TabManager(extension));
  defineLazyGetter(extension, "windowManager", () => new WindowManager(extension));
});
