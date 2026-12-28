"use strict";
this.inkwellTabs = class extends ExtensionAPI {
  getAPI(context) {
    return {
      tabs: {
        connect(tabId, options) {
          const { frameId = null, name = "", documentId = null } = options || {};
          return context.messenger.connect({ name, tabId, frameId, documentId });
        },
        sendMessage(tabId, message, options, callback) {
          return context.messenger.sendRuntimeMessage({
            tabId, frameId: options?.frameId, documentId: options?.documentId, message, callback,
          });
        },
      },
    };
  }
};
