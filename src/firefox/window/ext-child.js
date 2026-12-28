"use strict";
/* The half of the tabs functions that runs beside the extension. */
extensions.registerModules({
  inkwellTabs: {
    url: "chrome://inkwell/content/ext-child-tabs.js",
    scopes: ["addon_child"],
    paths: [["tabs"]],
  },
});
