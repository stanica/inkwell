// Firefox's settings for the Kindle, copied into its profile at every start.
// What isn't here is as Firefox ships it.
user_pref("toolkit.defaultChromeURI", "chrome://inkwell/content/main.xhtml");
// One content process for all sites, for want of memory: Firefox usually keeps
// each site in its own (Fission). No background services, nothing that moves.
user_pref("dom.ipc.processCount", 1);
user_pref("dom.ipc.processPrelaunch.enabled", false);
user_pref("fission.autostart", false);
user_pref("browser.sessionhistory.max_total_viewers", 0);
user_pref("browser.cache.memory.capacity", 16384);
user_pref("browser.cache.disk.capacity", 51200);
user_pref("browser.cache.disk.smart_size.enabled", false);
// The panel is 300 dpi: two of its pixels for each of the page's.
user_pref("layout.css.devPixelsPerPx", "2.0");
user_pref("gfx.webrender.software", true);
user_pref("layers.acceleration.disabled", true);
user_pref("image.animation_mode", "none");
user_pref("general.smoothScroll", false);
user_pref("ui.prefersReducedMotion", 1);
user_pref("toolkit.cosmeticAnimations.enabled", false);
user_pref("media.autoplay.default", 5);
user_pref("media.hardware-video-decoding.enabled", false);
user_pref("ui.caretBlinkTime", 0);
// Trackers and most ads cost seconds a page here.
user_pref("privacy.trackingprotection.enabled", true);
user_pref("privacy.trackingprotection.socialtracking.enabled", true);
user_pref("dom.push.enabled", false);
user_pref("dom.push.connection.enabled", false);
user_pref("dom.webnotifications.enabled", false);
user_pref("geo.enabled", false);
user_pref("permissions.default.desktop-notification", 2);
user_pref("permissions.default.geo", 2);
user_pref("permissions.default.camera", 2);
user_pref("permissions.default.microphone", 2);
user_pref("network.prefetch-next", false);
user_pref("network.dns.disablePrefetch", true);
user_pref("network.predictor.enabled", false);
user_pref("network.http.speculative-parallel-limit", 0);
user_pref("network.http.keep-alive.timeout", 10);
user_pref("network.manage-offline-status", false);
user_pref("network.captive-portal-service.enabled", false);
user_pref("network.connectivity-service.enabled", false);
// What this screen and a Kindle without sound have no use for. Each is code
// that a hostile page could otherwise look for holes in. Video stays.
user_pref("webgl.disabled", true);
user_pref("dom.webgpu.enabled", false);
user_pref("dom.vr.enabled", false);
user_pref("media.peerconnection.enabled", false);
user_pref("media.navigator.enabled", false);
user_pref("dom.webaudio.enabled", false);
user_pref("media.webspeech.synth.enabled", false);
user_pref("media.webspeech.recognition.enable", false);
user_pref("dom.media.webcodecs.enabled", false);
user_pref("media.eme.enabled", false);
user_pref("dom.gamepad.enabled", false);
user_pref("dom.webmidi.enabled", false);
user_pref("gfx.font_rendering.graphite.enabled", false);
// Links that ask for a new window open in the one there is.
user_pref("browser.link.open_newwindow", 1);
user_pref("browser.link.open_newwindow.restriction", 0);
user_pref("signon.rememberSignons", false);
user_pref("browser.download.folderList", 2);
user_pref("browser.download.dir", "/dev/null");
user_pref("browser.download.useDownloadDir", true);
user_pref("extensions.getAddons.cache.enabled", false);
user_pref("app.normandy.enabled", false);
user_pref("app.shield.optoutstudies.enabled", false);
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("datareporting.healthreport.uploadEnabled", false);
user_pref("toolkit.telemetry.enabled", false);
user_pref("toolkit.telemetry.unified", false);
user_pref("ui.useOverlayScrollbars", 1);
