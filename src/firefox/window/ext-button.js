"use strict";
/* An extension's button. There is nowhere to show it, so what it is told is
 * dropped, and it is never pressed. */
this.browserAction = class extends ExtensionAPIPersistent {
  PERSISTENT_EVENTS = {
    onClicked: () => ({ unregister() {}, convert() {} }),
    onUserSettingsChanged: () => ({ unregister() {}, convert() {} }),
  };

  getAPI(context) {
    const nothing = async () => {};
    const event = name => new EventManager({ context, module: "browserAction", event: name, extensionApi: this }).api();
    const button = {
      onClicked: event("onClicked"),
      onUserSettingsChanged: event("onUserSettingsChanged"),
      async isEnabled() { return true; },
      async getUserSettings() { return { isOnToolbar: false }; },
      async getTitle() { return ""; },
      async getPopup() { return ""; },
      async getBadgeText() { return ""; },
      async getBadgeBackgroundColor() { return [0, 0, 0, 255]; },
      async getBadgeTextColor() { return [255, 255, 255, 255]; },
      async openPopup() { throw new ExtensionError("There is no toolbar"); },
    };
    for (const name of ["enable", "disable", "setTitle", "setIcon", "setPopup", "setBadgeText", "setBadgeBackgroundColor", "setBadgeTextColor"]) button[name] = nothing;
    return { browserAction: button, action: button };
  }
};
