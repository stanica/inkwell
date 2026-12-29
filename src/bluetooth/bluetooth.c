/* bluetooth: turns Bluetooth on and off, and pairs keyboards. The work is
 * done by bt, next to it; this shows it. Typing then works in every app
 * with a text box, in Notes and in the Terminal. */
#include "ui.h"
#include <signal.h>
#include <sys/wait.h>

#ifndef BT
#define BT "/usr/local/apps/bluetooth/bt"
#endif
#ifndef BLUEZ
#define BLUEZ "/usr/local/apps/bluetooth/root"
#endif
#define MAXKB 8

typedef struct { char mac[18], name[80]; int connected; } device;
static device paired[MAXKB], nearby[MAXKB];
static int npaired, nnearby, searched;
static enum { UNSUPPORTED, MISSING, OFF, STARTING, ON } state;
static const rect none;
static rect main_btn, pair_btn, remove_btn, forget_btn[MAXKB], near_btn[MAXKB];

/* Runs bt and gives each line it prints to line(). 1 if it ended well. */
static int run(const char *cmd, const char *arg, void (*line)(char *)) {
    int p[2], st = 0;
    if (pipe(p)) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0); dup2(p[1], 1); dup2(null, 2);
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl(BT, "bt", cmd, arg, (char *)0);
        _exit(127);
    }
    close(p[1]);
    FILE *f = fdopen(p[0], "r");
    char l[400];
    while (f && fgets(l, sizeof l, f)) {
        idle_touch();
        l[strcspn(l, "\n")] = 0;
        if (line) line(l);
    }
    if (f) fclose(f); else close(p[0]);
    if (pid > 0) waitpid(pid, &st, 0);
    return pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void on_status(char *l) {
    state = !strcmp(l, "on") ? ON : !strcmp(l, "starting") ? STARTING : !strcmp(l, "off") ? OFF : !strcmp(l, "unsupported") ? UNSUPPORTED : MISSING;
}
static int split(char *l, device *d) {
    if (strlen(l) < 18 || l[17] != ' ') return 0;
    l[17] = 0;
    snprintf(d->mac, sizeof d->mac, "%s", l);
    snprintf(d->name, sizeof d->name, "%s", l + 18);
    return 1;
}
static void on_paired(char *l) {
    device *d = &paired[npaired];
    if (npaired == MAXKB || !split(l, d)) return;
    char *name = strchr(d->name, ' ');
    if (!name) return;
    d->connected = !strncmp(d->name, "yes ", 4);
    memmove(d->name, name + 1, strlen(name));
    npaired++;
}
static void on_nearby(char *l) { if (nnearby < MAXKB && split(l, &nearby[nnearby])) nnearby++; }

static void look(void) {
    state = MISSING;
    run("status", 0, on_status);
    npaired = 0;
    if (state == ON) run("list", 0, on_paired);
}

static int row(int y, const char *name, const char *note, rect *btn, const char *label) {
    char fit[120];
    *btn = (rect){W - MARGIN - 210, y + 14, 210, 80};
    text_fit(&f_serif_bold, 46, name, W - 2 * MARGIN - 240, fit, sizeof fit);
    text(&f_serif_bold, 46, MARGIN, y + 8, fit, BLACK);
    text(&f_ui, 28, MARGIN, y + 68, note, 0x50);
    pill(*btn, label, 0);
    fill(MARGIN, y + 114, W - 2 * MARGIN, 1, 0xC0);
    return y + 126;
}

static void draw(void) {
    pair_btn = remove_btn = main_btn = none;
    for (int i = 0; i < MAXKB; i++) forget_btn[i] = near_btn[i] = none;
    header("Bluetooth");
    int y = 210;
    if (state == UNSUPPORTED) {
        text(&f_ui, 36, MARGIN, y, "This only works with Kindle firmware 5.12.4.", 0x30);
        text(&f_ui, 32, MARGIN, y + 70, "On another one, turning on the Bluetooth chip could", 0x50);
        text(&f_ui, 32, MARGIN, y + 116, "freeze the Kindle, so nothing was started.", 0x50);
        if (access(BLUEZ, F_OK) == 0) pill(remove_btn = (rect){W / 2 - 230, H - 130, 460, 90}, "Remove download", 0);
        flip();
        return;
    }
    if (state == MISSING) {
        text(&f_ui, 36, MARGIN, y, "Use a Bluetooth keyboard with Inkwell.", 0x30);
        text(&f_ui, 32, MARGIN, y + 70, "It needs BlueZ, Linux's Bluetooth software, which is", 0x50);
        text(&f_ui, 32, MARGIN, y + 116, "downloaded over Wi-Fi from Alpine Linux.", 0x50);
        pill(main_btn = (rect){MARGIN, y + 210, W - 2 * MARGIN, 110}, "Download", 1);
        flip();
        return;
    }
    text(&f_serif_bold, 52, MARGIN, y, "Bluetooth", BLACK);
    text(&f_ui, 30, MARGIN, y + 74, state == ON ? "It turns off while the Kindle sleeps." : state == STARTING ? "Starting..." : "Off", 0x50);
    pill(main_btn = (rect){W - MARGIN - 160, y + 16, 160, 90}, state == OFF ? "Off" : "On", state != OFF);
    fill(MARGIN, y + 136, W - 2 * MARGIN, 1, 0xC0);
    y += 170;
    if (state != ON) {
        pill(remove_btn = (rect){W / 2 - 230, H - 130, 460, 90}, "Remove download", 0);
        flip();
        return;
    }
    text(&f_ui_bold, 30, MARGIN, y, npaired ? "YOUR KEYBOARDS" : "NO KEYBOARDS YET", 0x60);
    y += 52;
    for (int i = 0; i < npaired && y < H - 290; i++)
        y = row(y, paired[i].name, paired[i].connected ? "Connected" : "Press a key on it to connect", &forget_btn[i], "Forget");
    if (searched) {
        y += 30;
        text(&f_ui_bold, 30, MARGIN, y, nnearby ? "NEARBY" : "NONE FOUND", 0x60);
        y += 52;
        if (!nnearby) text(&f_ui, 32, MARGIN, y, "Is it in pairing mode?", 0x40);
        for (int i = 0; i < nnearby && y < H - 290; i++) y = row(y, nearby[i].name, "Ready to pair", &near_btn[i], "Pair");
    }
    pill(pair_btn = (rect){MARGIN, H - 140, W - 2 * MARGIN, 100}, searched ? "Search again" : "Pair a keyboard", !npaired && !nnearby);
    flip();
}

static char why[120];
static void on_pair(char *l) {
    if (!strncmp(l, "FAIL ", 5)) snprintf(why, sizeof why, "%s", l + 5);
    if (strncmp(l, "CODE ", 5)) return;
    header("Pair a keyboard");
    text_center(&f_ui, 38, W / 2, 380, "Type this on the keyboard, then press Enter", 0x30);
    text_center(&f_serif_bold, 150, W / 2, 500, l + 5, BLACK);
    flip();
}
static void on_fail(char *l) { if (!strncmp(l, "FAIL ", 5)) snprintf(why, sizeof why, "%s", l + 5); }

static void trouble(const char *what) {
    char msg[200];
    snprintf(msg, sizeof msg, "%s%s%s", what, why[0] ? ": " : "", why);
    toast(msg);
    sleep(4);
}

static void act(const char *cmd, const char *arg, const char *doing, const char *trouble_text) {
    why[0] = 0;
    toast(doing);
    if (!run(cmd, arg, !strcmp(cmd, "pair") ? on_pair : on_fail)) trouble(trouble_text);
}

static void tapped(int x, int y) {
    if (hit(main_btn, x, y)) {
        nnearby = searched = 0;
        if (state == MISSING) {
            act("install", 0, "Downloading...", "That didn't work");
            look();
            if (state == OFF) act("on", 0, "Turning Bluetooth on...", "That didn't work");
        } else if (state == OFF) act("on", 0, "Turning Bluetooth on...", "That didn't work");
        else act("off", 0, "Turning Bluetooth off...", "That didn't work");
    } else if (hit(remove_btn, x, y)) act("remove", 0, "Removing...", "That didn't work");
    else if (hit(pair_btn, x, y)) {
        nnearby = 0;
        toast("Looking for keyboards...");
        run("scan", "9", on_nearby);
        searched = 1;
    } else {
        int found = 0;
        for (int i = 0; i < npaired; i++)
            if (hit(forget_btn[i], x, y)) { act("forget", paired[i].mac, "Forgetting it...", "That didn't work"); found = 1; break; }
        for (int i = 0; !found && i < nnearby; i++)
            if (hit(near_btn[i], x, y)) {
                act("pair", nearby[i].mac, "Pairing...", "It didn't pair");
                if (!why[0]) nnearby = searched = 0;
                found = 1;
            }
    }
    look();
    input_drain();
    draw();
}

int main(void) {
    if (fb_open() || fonts_load()) return 1;
    input_open();
    want_keys = 1; /* for EV_KEYBOARD, as one connects or leaves */
    signal(SIGPIPE, SIG_IGN);
    look();
    draw();
    for (;;) {
        event e = input_wait(state == STARTING ? 1500 : -1);
        if (e.type == EV_NONE || e.type == EV_KEYBOARD) {
            int was = state;
            look();
            if (e.type == EV_KEYBOARD || (int)state != was) draw();
            continue;
        }
        if (e.type == EV_POWER) { sleep_now(); look(); draw(); continue; }
        if (e.type == EV_KEYPRESS) { if (e.x == HK_ESC) return 0; continue; }
        rect all[4 + 2 * MAXKB] = {back_btn, main_btn, pair_btn, remove_btn};
        int on = -1;
        for (int i = 0; i < MAXKB; i++) { all[4 + i] = forget_btn[i]; all[4 + MAXKB + i] = near_btn[i]; }
        for (int i = 0; i < 4 + 2 * MAXKB; i++) if (all[i].w && hit(all[i], e.x, e.y)) on = i;
        if (e.type == EV_DOWN) { if (on >= 0) press_on(all[on]); continue; }
        if (e.type != EV_TAP) continue;
        if (on < 0) { press_off(); continue; }
        press_forget();
        if (!on) return 0;
        tapped(e.x, e.y);
    }
}
