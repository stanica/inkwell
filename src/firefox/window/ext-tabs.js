"use strict";
/* The tabs functions for the one page there is (see ext-parent.js). What
 * would need another tab is refused. */
/* global tabTracker, windowTracker */
this.tabs = class extends ExtensionAPIPersistent {
  PERSISTENT_EVENTS = {
    /* No tab is ever opened, closed or switched to. */
    onCreated: () => ({ unregister() {}, convert() {} }),
    onRemoved: () => ({ unregister() {}, convert() {} }),
    onActivated: () => ({ unregister() {}, convert() {} }),
    onUpdated({ fire }) {
      const { tabManager } = this.extension;
      const tell = (page, changed) => {
        const tab = tabManager.getWrapper(page);
        if (tab) fire.async(tab.id, changed, tab.convert());
      };
      const status = ({ browser, status, url }) => tell(browser, url && tabManager.getWrapper(browser)?.hasTabPermission ? { status, url } : { status });
      windowTracker.addListener("status", status);
      return { unregister() { windowTracker.removeListener("status", status); }, convert(f) { fire = f; } };
    },
  };

  getAPI(context) {
    const { extension } = context;
    const { tabManager } = extension;
    const page = id => tabTracker.getTab(id ?? tabTracker.getId(tabTracker.activeTab));
    const event = name => new EventManager({ context, module: "tabs", event: name, extensionApi: this }).api();
    const script = async (id, details, method) => {
      const tab = tabManager.getWrapper(page(id));
      return tab[method](context, details);
    };
    const go = (tab, url) => {
      url = context.uri.resolve(url);
      if (!context.checkLoadURL(url, { dontReportErrors: true })) throw new ExtensionError(`Illegal URL: ${url}`);
      tab.fixupAndLoadURIString(url, { triggeringPrincipal: context.principal });
    };
    return {
      tabs: {
        onCreated: event("onCreated"),
        onRemoved: event("onRemoved"),
        onActivated: event("onActivated"),
        onUpdated: event("onUpdated"),
        async get(id) { return tabManager.get(id).convert(); },
        async getCurrent() { return undefined; },
        async query(info) { return Array.from(tabManager.query(info, context), tab => tab.convert()); },
        async create() { throw new ExtensionError("There is only one tab"); },
        async update(id, { url }) {
          const tab = page(id);
          if (url !== null) go(tab, url);
          return tabManager.convert(tab);
        },
        async reload(id, options) {
          page(id).reloadWithFlags(options?.bypassCache ? Ci.nsIWebNavigation.LOAD_FLAGS_BYPASS_CACHE : Ci.nsIWebNavigation.LOAD_FLAGS_NONE);
        },
        async remove() {},
        executeScript: (id, details) => script(id, details, "executeScript"),
        insertCSS: (id, details) => script(id, details, "insertCSS"),
        removeCSS: (id, details) => script(id, details, "removeCSS"),
      },
    };
  }
};
