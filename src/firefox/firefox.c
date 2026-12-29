/* firefox: real Firefox in an Inkwell app. This program draws everything but
 * the page: the address bar, the buttons and the keyboard. Firefox runs
 * behind it without a screen, in a window of our own (see window/) that takes
 * orders over a socket: open this address, tap here, scroll there, and hand
 * back a picture of it.
 * Firefox lives in a file of its own on the drive (see engine). This kernel
 * has neither seccomp nor namespaces, so the sandbox Firefox normally keeps
 * web pages in is off. In its place all of Firefox runs as an ordinary user
 * with no way to gain rights, in a root with nothing but itself in it, five
 * harmless devices and the few parts of /proc it reads. */
#define _GNU_SOURCE /* setresuid */
#include "ui.h"
#include <sys/mman.h>
#include <grp.h>
#include <dirent.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/resource.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>

#define APP "/usr/local/apps/firefox"
#define ROOT "/run/firefox"
#define ENGINE APP "/engine"
#define DRIVE "/mnt/us/firefox"
#define IMAGE DRIVE "/firefox.img"
#define VERSION1 APP "/root/usr/bin/firefox-esr"
#define RECENT DRIVE "/recent"
#define ZOOM DRIVE "/zoom"
#define SETTINGS DRIVE "/settings"
#define FRAME ROOT "/dev/shm/page.raw"
#define SHARED "/run/firefox-app" /* its /run */
#define SOCKET SHARED "/inkwell.sock"
#define FF_ID 1000
#define ENDS_ID 64123 /* nobody's, for end_all() */
#define TOP_H 150
#define VIEW_H (H - TOP_H)
#define STRIP_H (3 * VIEW_H) /* how much of the page is kept to scroll through */
#define FREEZE_MS 20000 /* a page left alone this long stops running */

/* Panel pixels for each of the page's. Firefox itself runs at 2, and zooms
 * the page for the rest. */
static const double zooms[] = {1.5, 1.75, 2.0, 2.5, 3.0};
#define NZOOM (int)(sizeof zooms / sizeof *zooms)
static int zoom = 2;

/* What the settings page changes. */
static int strict, ublock, light;
static long keep_awake; /* Firefox has work to finish until then */

static void settings_load(void) {
    char name[32];
    int on;
    strict = ublock = light = 0;
    FILE *f = fopen(SETTINGS, "r");
    if (!f) return;
    while (fscanf(f, "%31s %d", name, &on) == 2) {
        if (!strcmp(name, "strict")) strict = on == 1;
        if (!strcmp(name, "ublock")) ublock = on == 1;
        if (!strcmp(name, "light")) light = on == 1;
    }
    fclose(f);
}
static void settings_save(void) {
    FILE *f = save_begin(SETTINGS);
    if (f) fprintf(f, "strict %d\nublock %d\nlight %d\n", strict, ublock, light);
    save_end(f, SETTINGS, 0);
}

/* As Firefox's own Strict setting has it: one more list of trackers, and none
 * of the exceptions that are only for convenience. */
#define TRACKERS "moztest-track-simple,ads-track-digest256,social-track-digest256,analytics-track-digest256"
#define P_TABLE "urlclassifier.trackingTable"
#define P_EXCEPT "privacy.trackingprotection.allow_list.convenience.enabled"
static const char *tracker_lists(void) { return strict ? TRACKERS ",content-track-digest256" : TRACKERS; }

static void close_fds(int keep) { for (int fd = 3; fd < 256; fd++) if (fd != keep) close(fd); }

/* Runs a program and waits for it. The exit code, or -1. */
static int run(const char *path, const char *a, const char *b) {
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0); dup2(null, 1);
        close_fds(-1);
        execl(path, path, a, b, (char *)0);
        _exit(127);
    }
    int st;
    return pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ---- the process ----------------------------------------------------------- */

/* A supervisor stands between the app and Firefox. It outlives the app, so
 * leaving is instant while Firefox still closes properly: only then does it
 * save the cache that makes the next start twice as quick. It also cleans up
 * if the app dies. One byte on the pipe is one order: s stop, c carry on,
 * q Firefox was asked to quit. */
static int sup = -1;
static int frozen;

static void order(char c) { if (sup >= 0 && write(sup, &c, 1) != 1) { /* it is gone: the socket says so */ } }
static void thaw(void) { if (frozen) { order('c'); frozen = 0; } }
static void freeze(void) { if (!frozen) { order('s'); frozen = 1; } }

/* The processor runs at full speed while something loads. The ordinary
 * governor lets it drop between Firefox's many small jobs. */
#define GOVERNOR "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"
static char usual[32];
static void set_governor(const char *g) {
    FILE *f = g[0] ? fopen(GOVERNOR, "w") : 0;
    if (f) { fprintf(f, "%s\n", g); fclose(f); }
}
static void hurry(int on) {
    static int is;
    if (on == is) return;
    is = on;
    set_governor(on ? "performance" : usual);
}

/* Leaves Firefox the parts of /proc it reads, read-only: its own processes
 * and a few numbers about the machine. Some Kindle drivers have files there
 * that anyone may write to, and others tell its serial number. */
static int restrict_proc(void) {
    static const char *const keep[] = {"cpuinfo", "filesystems", "loadavg", "meminfo", "stat", "uptime", "version"};
    static const char none[] = "/run/firefox-none", empty[] = "/run/firefox-empty";
    const unsigned long quiet = MS_NOSUID | MS_NODEV | MS_NOEXEC;
    int fd = open(none, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0);
    if (fd < 0) return -1;
    close(fd);
    mkdir(empty, 0555);
    DIR *d = opendir(ROOT "/proc");
    int bad = !d;
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[300];
        struct stat st;
        int kept = e->d_name[0] == '.' || (e->d_name[0] >= '0' && e->d_name[0] <= '9');
        for (unsigned i = 0; i < sizeof keep / sizeof *keep; i++) kept |= !strcmp(e->d_name, keep[i]);
        snprintf(path, sizeof path, ROOT "/proc/%s", e->d_name);
        /* A link only leads to what is left. */
        if (kept || lstat(path, &st) || S_ISLNK(st.st_mode)) continue;
        bad |= mount(S_ISDIR(st.st_mode) ? empty : none, path, 0, MS_BIND, 0) != 0;
    }
    if (d) closedir(d);
    return bad || mount(0, ROOT "/proc", 0, MS_REMOUNT | MS_BIND | MS_RDONLY | quiet, 0) ? -1 : 0;
}

/* How many processes of Firefox's user there are. */
static int left_over(void) {
    int n = 0;
    DIR *d = opendir("/proc");
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d));) {
        char path[300], l[200], st = 0;
        int a, b, c, mine = 0;
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/status", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        while (fgets(l, sizeof l, f)) {
            sscanf(l, "State: %c", &st);
            if (sscanf(l, "Uid: %d %d %d", &a, &b, &c) == 3) mine = a == FF_ID || b == FF_ID || c == FF_ID;
        }
        fclose(f);
        n += mine && st != 'Z';
    }
    closedir(d);
    return n;
}

/* Ends whatever still runs as Firefox's user: a process can leave Firefox's
 * group, so that isn't enough to go by. What ends them has that user's rights
 * and no others, and is itself out of their reach. -1 if any are left. */
static int end_all(void) {
    for (int i = 0; i < 30; i++) {
        int n = left_over();
        if (n <= 0) return n;
        pid_t pid = fork();
        if (pid == 0) {
            uid_t r = 0, e = 0, s = 0;
            /* -1 is everyone it may signal: never as root */
            if (setgroups(0, 0) || setresgid(FF_ID, FF_ID, FF_ID) || setresuid(ENDS_ID, FF_ID, ENDS_ID) ||
                getresuid(&r, &e, &s) || r != ENDS_ID || e != FF_ID || s != ENDS_ID) _exit(1);
            kill(-1, SIGKILL);
            _exit(0);
        }
        if (pid > 0) waitpid(pid, 0, 0);
        usleep(100000);
    }
    return left_over() ? -1 : 0;
}

static void firefox_exec(const char *prefs, int n) {
    setpgid(0, 0);
    int fd = open("/proc/self/oom_score_adj", O_WRONLY);
    if (fd >= 0) { if (write(fd, "600", 3) < 0) {} close(fd); }
    for (int cap = 0; cap < 64; cap++) prctl(PR_CAPBSET_DROP, cap, 0, 0, 0);
    setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});
    if (chroot(ROOT) || chdir("/home/firefox") || setgroups(0, 0) || setgid(FF_ID) || setuid(FF_ID) ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) _exit(126);
    struct stat init;
    if (!stat("/proc/1", &init)) _exit(126); /* it could see everyone's processes */
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    /* Written from in here, as that user: whatever is in its folder can't
     * lead this anywhere else. */
    mkdir("profile", 0700);
    fd = open("profile/user.js", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, prefs, n) != n) _exit(126);
    close(fd);
    fd = open("/dev/null", O_RDWR);
    dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
    close_fds(-1);
    char w[40], h[40];
    snprintf(w, sizeof w, "MOZ_HEADLESS_WIDTH=%d", W);
    snprintf(h, sizeof h, "MOZ_HEADLESS_HEIGHT=%d", VIEW_H);
    char *env[] = {"HOME=/home/firefox", "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "MOZ_CRASHREPORTER_DISABLE=1", w, h, 0};
    char *args[] = {"firefox-esr", "--app", "/usr/share/inkwell-firefox/application.ini", "--headless", "--no-remote",
                    "--profile", "/home/firefox/profile", 0};
    execve("/usr/lib/firefox-esr/firefox-esr", args, env);
    _exit(127);
}

static void supervise(int in) {
    setsid();
    close_fds(in);
    signal(SIGPIPE, SIG_IGN);
    /* The last Firefox may still be closing. */
    int lock = open("/run/firefox-app.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct pollfd p = {in, POLLIN, 0};
    while (flock(lock, LOCK_EX | LOCK_NB)) if (poll(&p, 1, 200) > 0) _exit(0);
    static char prefs[32768];
    int n = 0;
    FILE *f = fopen(APP "/user.js", "r");
    if (f) { n = fread(prefs, 1, sizeof prefs - 600, f); fclose(f); }
    n += snprintf(prefs + n, sizeof prefs - n, "\nuser_pref(\"" P_TABLE "\", \"%s\");\nuser_pref(\"" P_EXCEPT "\", %s);\n"
                  "user_pref(\"inkwell.ublock\", %s);\nuser_pref(\"inkwell.light\", %s);\n",
                  tracker_lists(), strict ? "false" : "true", ublock ? "true" : "false", light ? "true" : "false");
    /* Only now may it be connected to: not by one that was left over. */
    if (end_all() || chown(SOCKET, FF_ID, FF_ID)) _exit(1);
    if (run(ENGINE, "mount", 0) || restrict_proc()) { run(ENGINE, "umount", 0); _exit(1); }
    pid_t ff = fork();
    if (ff == 0) firefox_exec(prefs, n);
    setpgid(ff, ff);
    int left = -1, st; /* tenths of a second it still has to close by itself */
    while (ff > 0 && waitpid(ff, &st, WNOHANG) == 0) {
        char c;
        if (left < 0) {
            if (poll(&p, 1, 500) <= 0) continue;
            int r = read(in, &c, 1);
            if (r == 1 && c == 's') kill(-ff, SIGSTOP);
            if (r == 1 && c == 'c') kill(-ff, SIGCONT);
            if (r == 1 && c == 'q') left = 200;
            if (r <= 0) { kill(-ff, SIGCONT); kill(ff, SIGTERM); left = 50; }
        } else {
            if (left == 0) { kill(-ff, SIGKILL); left = 50; }
            usleep(100000);
            left--;
        }
    }
    if (ff > 0) kill(-ff, SIGKILL); /* its content processes */
    end_all();
    set_governor(usual); /* in case the app died in a hurry */
    usleep(300000);
    run(ENGINE, "umount", 0);
    _exit(0);
}

/* ---- talking to it ------------------------------------------------------------ */

/* Messages are "length:json" both ways: [0,id,command,arguments] out, and
 * [1,id,error,{"value":...}] back. */
enum { E_OFF, E_CONNECT, E_READY, E_DEAD };
static int state = E_OFF, listener = -1, sock = -1, msg_id, want_exit;
static long started_ms;
static char *in_buf;
static int in_len, in_cap;

static void engine_dead(void) {
    if (sock >= 0) close(sock);
    if (sup >= 0) close(sup);
    if (listener >= 0) close(listener);
    sock = sup = listener = -1;
    frozen = in_len = 0;
    state = E_DEAD;
}

static void engine_start(void) {
    int p[2];
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = SOCKET};
    if (listener >= 0) close(listener);
    mkdir(SHARED, 0755);
    unlink(SOCKET);
    listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (access(IMAGE, F_OK) || listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof a) ||
        chmod(SOCKET, 0600) || listen(listener, 1) || pipe(p)) { engine_dead(); return; }
    pid_t pid = fork();
    if (pid == 0) { close(p[1]); if (fork() == 0) supervise(p[0]); _exit(0); }
    close(p[0]);
    if (pid > 0) waitpid(pid, 0, 0);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    sup = p[1];
    in_len = frozen = 0;
    started_ms = mono_ms();
    state = E_CONNECT;
}

/* A JSON string, quotes included. */
static int json_str(char *out, int n, const char *s) {
    int k = 0;
    if (n > 0) out[k++] = '"';
    for (; *s && k < n - 8; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = c; }
        else if (c < 0x20) k += snprintf(out + k, n - k, "\\u%04x", c);
        else out[k++] = c;
    }
    out[k++] = '"';
    out[k] = 0;
    return k;
}

static int send_msg(const char *cmd, const char *params) {
    int n = strlen(cmd) + strlen(params) + 64, k;
    char *m = malloc(n), head[16];
    if (!m) return -1;
    int len = snprintf(m, n, "[0,%d,\"%s\",%s]", ++msg_id, cmd, params);
    k = snprintf(head, sizeof head, "%d:", len);
    int ok = send(sock, head, k, MSG_NOSIGNAL) == k;
    for (int at = 0; ok && at < len;) {
        long w = send(sock, m + at, len - at, MSG_NOSIGNAL);
        if (w <= 0) ok = 0; else at += w;
    }
    free(m);
    return ok ? 0 : -1;
}

/* The next whole message, malloced, or 0 when none is in after ms. */
static char *recv_msg(int ms) {
    long until = mono_ms() + ms;
    for (;;) {
        char *colon = in_len ? memchr(in_buf, ':', in_len) : 0;
        if (colon) {
            long len = strtol(in_buf, 0, 10);
            int head = colon - in_buf + 1;
            if (len <= 0 || len > 4 << 20) { engine_dead(); return 0; }
            if (in_len >= head + len) {
                char *m = malloc(len + 1);
                if (!m) return 0;
                memcpy(m, in_buf + head, len);
                m[len] = 0;
                in_len -= head + len;
                memmove(in_buf, in_buf + head + len, in_len);
                return m;
            }
        } else if (in_len > 16) { engine_dead(); return 0; }
        long left = until - mono_ms();
        struct pollfd p[2] = {{sock, POLLIN, 0}, {touchfd, POLLIN, 0}};
        if (left < 0) left = 0;
        if (poll(p, 2, (int)left) <= 0 || !p[0].revents) return 0; /* a finger is seen to at once */
        if (in_cap - in_len < 65536) {
            char *b = realloc(in_buf, in_cap + 131072);
            if (!b) { engine_dead(); return 0; }
            in_buf = b;
            in_cap += 131072;
        }
        long r = recv(sock, in_buf + in_len, in_cap - in_len, 0);
        if (r <= 0) { engine_dead(); return 0; }
        in_len += r;
    }
}

/* 1 if m answers message id: *value gets its string result, decoded in
 * place, or 0 if it was an error or not a string. */
static int answer(char *m, int id, char **value) {
    int got = 0, at = 0;
    *value = 0;
    if (sscanf(m, "[1,%d,%n", &got, &at) != 1 || got != id || !at) return 0;
    if (strncmp(m + at, "null", 4)) { fprintf(stderr, "firefox: %.200s\n", m + at); return 1; }
    char *s = strstr(m + at, "{\"value\":\"");
    if (!s) return 1;
    s += 10;
    char *o = s;
    *value = s;
    while (*s && *s != '"') {
        if (*s != '\\') { *o++ = *s++; continue; }
        s++;
        if (*s == 'u') {
            unsigned c = 0, d = 0;
            if (sscanf(s + 1, "%4x", &c) != 1 || strlen(s) < 5) break;
            s += 5;
            if (c >= 0xD800 && c < 0xDC00 && s[0] == '\\' && s[1] == 'u' && sscanf(s + 2, "%4x", &d) == 1 && strlen(s) >= 6) {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                s += 6;
            }
            if (c < 0x80) *o++ = c ? c : ' ';
            else if (c < 0x800) { *o++ = 0xC0 | c >> 6; *o++ = 0x80 | (c & 63); }
            else if (c < 0x10000) { *o++ = 0xE0 | c >> 12; *o++ = 0x80 | (c >> 6 & 63); *o++ = 0x80 | (c & 63); }
            else { *o++ = 0xF0 | (c >> 18 & 7); *o++ = 0x80 | (c >> 12 & 63); *o++ = 0x80 | (c >> 6 & 63); *o++ = 0x80 | (c & 63); }
        } else if (*s) {
            *o++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s == 'r' ? '\r' : *s == 'b' || *s == 'f' ? ' ' : *s;
            s++;
        }
    }
    *o = 0;
    return 1;
}

static void sleep_frozen(void) { hurry(0); freeze(); sleep_now(); }

static int gesture(event e);
static void sharpen(void);
static char cur_url[2048];
static int can_back;
static rect home_btn;
/* The arrow leaves Firefox only when there is no page to go back to. */
static int leaves(event e) { return hit(home_btn, e.x, e.y) || (hit(back_btn, e.x, e.y) && !(can_back && cur_url[0] && state == E_READY)); }
static event late; /* a tap that came while Firefox was busy, for afterwards */
static long late_ms;

/* While Firefox works, scrolling goes on, and a tap or typing waits its turn. */
static void pump(void) {
    sharpen();
    input_read();
    for (int n = (evq_tail - evq_head + EVQ) % EVQ; n > 0; n--) {
        event e = evq[evq_head];
        evq_head = (evq_head + 1) % EVQ;
        if (e.type == EV_KEYPRESS) { evq_add(e); continue; } /* typing waits its turn */
        if (e.type == EV_POWER) { sleep_frozen(); thaw(); }
        if (e.type == EV_TAP && leaves(e)) want_exit = 1;
        else if (!gesture(e) && e.type == EV_TAP) { late = e; late_ms = mono_ms(); }
    }
}

/* A tap on the page that Firefox hasn't answered yet, and since when: with
 * little memory left that can take seconds, so the bar says it is busy. */
static long tap_ms;
static int tap_waits;
static void show_bar(void);

/* Sends a command and waits for its answer. The string it returned ("" when
 * it returned something else), or 0 if it failed. Valid until the next. */
static char *call(const char *cmd, const char *params, int ms) {
    static char *last;
    free(last);
    last = 0;
    if (state != E_READY) return 0;
    thaw();
    if (send_msg(cmd, params)) { engine_dead(); return 0; }
    int id = msg_id;
    long until = mono_ms() + ms;
    while (mono_ms() < until && !want_exit) {
        char *m = recv_msg(60), *v;
        if (state == E_DEAD) return 0;
        pump();
        if (tap_ms && !tap_waits && mono_ms() - tap_ms > 400) { tap_waits = 1; show_bar(); }
        if (!m) continue;
        if (answer(m, id, &v)) {
            last = m;
            int bad = !strstr(m, ",null,") && !v;
            return v ? v : bad ? 0 : m + strlen(m);
        }
        free(m);
    }
    return 0;
}

/* Moves the start along without waiting. 1 when Firefox has become ready. */
static int engine_step(void) {
    if (state != E_CONNECT) return 0;
    int s = accept(listener, 0, 0);
    if (s < 0) {
        /* the pipe breaks when the supervisor has given up */
        struct pollfd p = {sup, POLLOUT, 0};
        if (mono_ms() - started_ms > 90000 || (poll(&p, 1, 0) > 0 && (p.revents & POLLERR))) engine_dead();
        return 0;
    }
    fcntl(s, F_SETFD, FD_CLOEXEC);
    close(listener);
    listener = -1;
    unlink(SOCKET);
    sock = s;
    state = E_READY;
    return 1;
}

/* ---- the page --------------------------------------------------------------- */

static char cur_title[256], pending[2048];
static int loading, field_open, page_light; /* 1: this page's scripts are off, 2: its site was given them back */
static char problem[80]; /* why Firefox can't show the page, in its own words */
static int have_page;
/* The part of the page held here: STRIP_H rows from strip_y on, in panel
 * pixels, in grey and dithered to black and white. pos is the row at the top
 * of the screen. */
static unsigned char *grey, *bw;
static int strip_y, strip_h, page_h, pos;
static int fetching;    /* the page is still waiting for something from its site */
static int box_scrolls; /* a box inside the page scrolls instead of the page */
static int unsynced;    /* Firefox hasn't been told where pos is */
static int marked, mark_x, mark_y; /* a tap's mark is on the page, and where */

static rect addr_btn, light_btn, reload_btn, size_btn, enter_btn;
static const rect none;

/* The site an address is on. What comes before an @ is a name to log in with,
 * which can be made to look like another site. */
static void url_host(const char *url, char *out, int n) {
    const char *p = url + strspn(url, "abcdefghijklmnopqrstuvwxyz-:");
    p = p > url && p[-1] == ':' && !strncmp(p, "//", 2) ? p + 2 : url;
    int k = strcspn(p, "/\\?#");
    for (int i = k - 1; i >= 0; i--) if (p[i] == '@') { p += i + 1; k -= i + 1; break; }
    if (!strncmp(p, "www.", 4)) { p += 4; k -= 4; }
    if (k >= n) { p += k - (n - 1); k = n - 1; }
    snprintf(out, n, "%.*s", k, p);
}

/* As text_fit, but keeps the end: that is the part of a site's name that says
 * whose it is, and anyone can put what they like in front of it. */
static void host_fit(font *f, int px, const char *host, int max_w, char *out, int n) {
    snprintf(out, n, "%s", host);
    while (*host && text_width(f, px, out) > max_w) {
        host++;
        while ((*host & 0xC0) == 0x80) host++;
        snprintf(out, n, "...%s", host);
    }
}

static void draw_top(void) {
    fill(0, 0, W, TOP_H, WHITE);
    float cx = back_btn.x + 52, cy = 80;
    ring(cx, cy, 34, 3, BLACK);
    line(cx + 8, cy - 15, cx - 8, cy, 5, BLACK);
    line(cx - 8, cy, cx + 8, cy + 15, 5, BLACK);
    home_btn = light_btn = reload_btn = size_btn = none;
    int x = 166, right = W - MARGIN;
    if (can_back && cur_url[0]) {
        /* the arrow goes back a page now, so a house leads home */
        home_btn = (rect){130, 34, 98, 92};
        float hx = home_btn.x + 49;
        ring(hx, cy, 34, 3, BLACK);
        line(hx - 19, cy + 1, hx, cy - 17, 4, BLACK);
        line(hx, cy - 17, hx + 19, cy + 1, 4, BLACK);
        line(hx - 13, cy - 3, hx - 13, cy + 16, 4, BLACK);
        line(hx - 13, cy + 16, hx + 13, cy + 16, 4, BLACK);
        line(hx + 13, cy + 16, hx + 13, cy - 3, 4, BLACK);
        x = 244;
    }
    if (cur_url[0]) {
        right -= 210;
        size_btn = (rect){right + 12, 34, 98, 92};
        ring(size_btn.x + 49, 80, 40, 3, BLACK);
        text_center(&f_serif_bold, 44, size_btn.x + 49, 54, "Aa", BLACK);
        reload_btn = (rect){right + 112, 34, 98, 92};
        float rx = reload_btn.x + 49, ry = 80;
        ring(rx, ry, 40, 3, BLACK);
        if (loading) { line(rx - 12, ry - 12, rx + 12, ry + 12, 5, BLACK); line(rx + 12, ry - 12, rx - 12, ry + 12, 5, BLACK); }
        else {
            arc(rx, ry, 17, 4, 0.3f, 5.3f, BLACK);
            float a[] = {rx + 4, ry - 16, rx + 22, ry - 20, rx + 18, ry - 2};
            poly_fill(a, 3, BLACK);
        }
    }
    addr_btn = (rect){x, 34, right - x, 92};
    rrect_fill(addr_btn.x, addr_btn.y, addr_btn.w, addr_btn.h, 46, 0xE8);
    if (page_light && cur_url[0]) { /* at the end of the address, for this site's scripts */
        addr_btn.w -= 140;
        light_btn = (rect){addr_btn.x + addr_btn.w, 34, 140, 92};
        rrect_fill(light_btn.x + 6, 52, 116, 56, 28, page_light == 1 ? BLACK : WHITE);
        text_center(&f_ui_bold, 30, light_btn.x + 64, 62, page_light == 1 ? "Light" : "Full", page_light == 1 ? WHITE : BLACK);
    }
    const char *say = !cur_url[0] ? "Search or type an address" : state != E_READY ? "Starting Firefox..." : tap_waits ? "Working..." : 0;
    char host[256], fit[320];
    int tx = addr_btn.x + 34, ty = addr_btn.y + 24, room = addr_btn.w - 60;
    if (say) {
        text_fit(&f_ui_bold, 34, say, room, fit, sizeof fit);
        text(&f_ui_bold, 34, tx, ty, fit, cur_url[0] ? BLACK : 0x70);
    } else {
        if (!strncmp(cur_url, "http://", 7)) { text(&f_ui, 24, tx, ty + 32, "Not secure", BLACK); ty -= 13; }
        if (loading) { text(&f_ui_bold, 34, tx, ty, "Loading ", BLACK); int w = text_width(&f_ui_bold, 34, "Loading "); tx += w; room -= w; }
        url_host(cur_url, host, sizeof host);
        host_fit(&f_ui_bold, 34, host, room, fit, sizeof fit);
        text(&f_ui_bold, 34, tx, ty, fit, BLACK);
    }
    fill(MARGIN, TOP_H - 2, W - 2 * MARGIN, 2, BLACK);
}

static void show_bar(void) {
    draw_top();
    refresh(0, 0, W, TOP_H, WF_GL16, 0, 0);
}

/* ---- scrolling ----------------------------------------------------------------- */

/* The page slides under the finger without Firefox's help: each frame is
 * copied from the strip and goes up on A2, the panel's quick black and white
 * waveform. Once the page has come to rest it is drawn again in grey, and
 * Firefox is told where it is and asked for the strip around that. */
static int finger, moved, down_y, down_pos, rough; /* rough: the screen shows a black and white frame */
static long rest_ms;
static int last_y;
static long last_ms;
static float speed; /* rows a millisecond */

static int clamp_pos(int p) {
    int hi = strip_y + strip_h - VIEW_H;
    if (hi > page_h - VIEW_H) hi = page_h - VIEW_H;
    if (p > hi) p = hi;
    return p < strip_y ? strip_y : p;
}

/* Copies the screenful at pos into the frame buffer, with a mark at the right
 * edge for how far down the page it is. */
static void paint(const unsigned char *from) {
    for (int y = 0; y < VIEW_H; y++) {
        int at = pos - strip_y + y;
        unsigned char *d = fb + (TOP_H + y) * PITCH;
        if (at >= 0 && at < strip_h) memcpy(d, from + (long)at * W, W);
        else memset(d, WHITE, W);
    }
    if (page_h > VIEW_H + 4) {
        int h = (long)VIEW_H * VIEW_H / page_h, y;
        if (h < 50) h = 50;
        y = (long)(VIEW_H - h) * pos / (page_h - VIEW_H);
        fill(W - 9, TOP_H + y, 9, h, WHITE);
        fill(W - 7, TOP_H + y, 6, h, BLACK);
    }
    if (field_open) pill(enter_btn = (rect){W / 2 - 150, H - 130, 300, 100}, "Enter", 1);
    else enter_btn = none;
    if (marked) ring(mark_x, mark_y, 26, 5, BLACK);
}

/* A mark where a tap landed, drawn as the finger lifts, whatever Firefox is
 * busy with: its answer can take seconds. */
static void mark(int x, int y) {
    if (marked && x == mark_x && y == mark_y) return;
    marked = 1;
    ring(mark_x = x, mark_y = y, 26, 5, BLACK);
    refresh(x - 34, y - 34, 68, 68, WF_A2, 0, 0);
}

static void frame_at(int p) {
    p = clamp_pos(p);
    if (p == pos) return;
    pos = p;
    unsynced = rough = 1;
    marked = 0;
    wait_last_update();
    paint(bw);
    refresh(0, TOP_H, W, VIEW_H, WF_A2, 0, 0);
}

/* The page in grey again, a moment after it stopped. A2 leaves ghosts that
 * only a flash clears on the PW4, as in type_settle. */
static void sharpen(void) {
    if (!rough || finger || mono_ms() - rest_ms < 350) return;
    rough = 0;
    paint(grey);
    type_settle(0, TOP_H, W, VIEW_H);
}

/* Lets the page run on after a flick, until it slows down or is touched. */
static void glide(void) {
    long t = mono_ms();
    while (speed > 0.15f || speed < -0.15f) {
        int was = pos;
        long now = mono_ms();
        float dt = now - t < 30 ? 30 : now - t;
        t = now;
        frame_at(pos + (int)(speed * dt));
        speed *= dt > 250 ? 0.4f : 1 - dt * 0.0025f;
        input_read();
        if (pos == was || evq_head != evq_tail) break;
    }
}

static void settle(void);

/* Follows a finger on the page. 1 if the event was part of a scroll. */
static int gesture(event e) {
    if (!have_page || !cur_url[0] || problem[0]) return 0;
    if (e.type == EV_DOWN) {
        finger = e.y >= TOP_H && !hit(enter_btn, e.x, e.y);
        moved = 0;
        down_y = last_y = e.y;
        down_pos = pos;
        last_ms = mono_ms();
        speed = 0;
        return finger;
    }
    if (!finger) return 0;
    if (e.type == EV_MOVE) {
        long now = mono_ms();
        if (!moved && abs(e.y - down_y) < 24) return 1;
        moved = 1;
        if (now > last_ms) { speed = 0.5f * speed + 0.5f * (last_y - e.y) / (now - last_ms); last_y = e.y; last_ms = now; }
        if (!box_scrolls) frame_at(down_pos + down_y - e.y);
        return 1;
    }
    if (e.type != EV_TAP) return 0;
    finger = 0;
    if (!moved && abs(e.uy - e.y) < 24) { if (state == E_READY) mark(e.x, e.y); return 0; } /* a tap */
    if (box_scrolls) { pos = down_y - e.uy; unsynced = 1; } /* how far, not where: see place() */
    else {
        frame_at(down_pos + down_y - e.uy);
        if (mono_ms() - last_ms < 200) glide();
    }
    rest_ms = mono_ms();
    settle();
    return 1;
}

/* Firefox's own error pages belong to the window it doesn't have here. */
static void draw_problem(void) {
    static const char *const why[][2] = {
        {"blocked", "Firefox blocked it: it is reported as deceptive or harmful."},
        {"certerror", "Its certificate isn't valid, so the connection isn't safe."},
        {"nssFailure", "A secure connection couldn't be made."},
        {"dnsNotFound", "There is no site at this address, or no Wi-Fi."},
        {"netTimeout", "The site took too long to answer."},
        {"connectionFailure", "The site didn't answer."},
        {"netReset", "The connection was cut off."},
        {"netOffline", "There is no Wi-Fi."},
        {"fileNotFound", "There is nothing at this address."},
    };
    char host[256], fit[320];
    const char *say = "Firefox couldn't load it.";
    for (int i = 0; i < (int)(sizeof why / sizeof *why); i++) if (strstr(problem, why[i][0])) { say = why[i][1]; break; }
    fill(0, TOP_H, W, VIEW_H, WHITE);
    url_host(cur_url, host, sizeof host);
    text_center(&f_serif_bold, 64, W / 2, H / 2 - 160, "This page won't open", BLACK);
    host_fit(&f_ui_bold, 36, host, W - 2 * MARGIN, fit, sizeof fit);
    text_center(&f_ui_bold, 36, W / 2, H / 2 - 60, fit, BLACK);
    text_center(&f_ui, 34, W / 2, H / 2, say, 0x40);
}

/* Everything again, after another screen covered it. */
static void draw_all(void) {
    marked = 0;
    fill(0, 0, W, H, WHITE);
    rough = 0;
    if (have_page && problem[0]) draw_problem();
    else if (have_page) paint(grey);
    else text_center(&f_serif_italic, 46, W / 2, H / 2 - 40, state == E_READY ? "Loading the page..." : "Starting Firefox...", 0x50);
    draw_top();
    flip();
}

/* Asks how the page is doing. 1 if the bars should be drawn again. */
static int update_state(void) {
    char *v = call("state", "[]", 20000);
    if (!v || !*v) return 0;
    char *back = strchr(v, '\n'), *url = back ? strchr(back + 1, '\n') : 0, *title = url ? strchr(url + 1, '\n') : 0;
    char *bad = title ? strchr(title + 1, '\n') : 0;
    if (!bad) return 0;
    *title++ = 0;
    *bad++ = 0;
    url++;
    int l = v[0] == '1', b = back[1] == '1', p = back[2] - '0', changed = l != loading || b != can_back || p != page_light;
    loading = l;
    can_back = b;
    page_light = p == 1 || p == 2 ? p : 0;
    if (strcmp(url, "about:blank") && strcmp(url, cur_url)) { snprintf(cur_url, sizeof cur_url, "%s", url); changed = 1; }
    snprintf(cur_title, sizeof cur_title, "%s", title);
    if (strcmp(bad, problem)) { snprintf(problem, sizeof problem, "%s", bad); changed = 1; }
    return changed;
}

/* Tells Firefox where the page was scrolled to, and learns how long it is.
 * With w and h it also has a picture taken of what is on its screen; 1 if the
 * page has nothing to show yet. */
static int place(int *w, int *h) {
    char arg[64];
    double z = zooms[zoom], top, height;
    int asked = pos, by = box_scrolls && unsynced ? pos : 0;
    if (box_scrolls) asked = pos = 0;
    snprintf(arg, sizeof arg, "[%.2f,%.2f,%d]", unsynced && !box_scrolls ? pos / z : -1.0, by / z, loading);
    int told = unsynced, box, more;
    unsynced = 0;
    char *v = call(w ? "look" : "scroll", arg, 20000);
    if (!v || sscanf(v, "%d %lf %lf %d %d %d", &box, &top, &height, &more, w ? w : &told, h ? h : &told) != (w ? 6 : 4)) {
        if (!box_scrolls) unsynced |= told;
        return v && w && !*v ? 1 : -1;
    }
    box_scrolls = box;
    fetching = more;
    page_h = (int)(height * z + 0.5);
    if (page_h < VIEW_H) page_h = VIEW_H;
    /* Unless a finger moved it on meanwhile, the page is where Firefox says. */
    if (!finger && !unsynced && pos == asked) pos = box ? 0 : (int)(top * z + 0.5);
    return 0;
}

static int diff_a, diff_b; /* the rows of the view that take() found changed */

/* Takes in the picture Firefox made, which starts at row y of the page. 1 if
 * the screen changed, -1 if it failed. */
static int take(int w, int h, int y) {
    static unsigned char *grey2, *bw2;
    static const unsigned char bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    if (!grey2 && !(grey2 = malloc((long)W * STRIP_H))) return -1;
    if (!bw2 && !(bw2 = malloc((long)W * STRIP_H))) return -1;
    if (w < 1 || h < 1 || w > 4096 || h > 8192) return -1;
    /* Firefox wrote the file, so it is only trusted to be bytes. */
    int fd = open(FRAME, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    static unsigned char row[4096 * 4];
    int ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == (long)w * h * 4;
    if (h > STRIP_H) h = STRIP_H;
    FILE *f = ok ? fdopen(fd, "r") : 0;
    if (!f) { if (fd >= 0) close(fd); return -1; }
    for (int j = 0; ok && j < h; j++) {
        unsigned char *g = grey2 + (long)j * W, *b = bw2 + (long)j * W;
        if (fread(row, 4, w, f) != (size_t)w) { ok = 0; break; }
        for (int x = 0; x < W; x++) {
            const unsigned char *s = row + x * 4;
            int c = x < w ? (s[0] * 77 + s[1] * 151 + s[2] * 28) >> 8 : WHITE;
            g[x] = c;
            /* Near white and near black stay clean; the dots are fixed to the
             * page, so they don't crawl while it moves. */
            b[x] = c > 224 ? WHITE : c < 96 ? BLACK : c > 96 + bayer[(y + j) & 3][x & 3] * 8 ? WHITE : BLACK;
        }
    }
    fclose(f);
    unlink(FRAME); /* it takes up memory */
    if (!ok) return -1;
    int changed = 0;
    diff_a = VIEW_H;
    diff_b = 0;
    for (int j = 0; j < VIEW_H; j++) {
        int d = !have_page;
        int a = pos - strip_y + j, b = pos - y + j;
        if (a < 0 || a >= strip_h || b < 0 || b >= h) d |= (a < 0 || a >= strip_h) != (b < 0 || b >= h);
        else d |= memcmp(grey + (long)a * W, grey2 + (long)b * W, W) != 0;
        if (d) { if (!changed) diff_a = j; diff_b = j + 1; changed = 1; }
    }
    unsigned char *t = grey; grey = grey2; grey2 = t;
    t = bw; bw = bw2; bw2 = t;
    strip_y = y;
    strip_h = h;
    have_page = 1;
    return changed;
}

/* Fetches a picture of the page around pos, as much as the strip holds. */
static int shot(void) {
    char arg[96];
    double z = zooms[zoom];
    int w = 0, h = 0, y = pos, n = VIEW_H;
    if (!box_scrolls) { y = pos - VIEW_H; n = STRIP_H; }
    if (y + n > page_h) y = page_h - n;
    if (y < 0) y = 0;
    if (y + n > page_h) n = page_h - y;
    int top = (int)(y / z);
    y = (int)(top * z + 0.5);
    if (box_scrolls || page_h <= VIEW_H) { top = y = 0; n = 0; }
    snprintf(arg, sizeof arg, "[%d,%.2f,%.4f]", top, n / z, z / 2);
    char *v = call("shot", arg, 30000);
    return v && sscanf(v, "%d %d", &w, &h) == 2 ? take(w, h, y) : -1;
}

/* When to look at the page again after something happened to it. */
static long settle_ms, next_look;
static int settle_at;
static const int settle_after[] = {300, 1500, 4000, 8000};
#define NSETTLE (int)(sizeof settle_after / sizeof *settle_after)
/* A page can count as loaded with the best part still to come: a chat fetches
 * what was said before only then, and can need more than a minute for it here,
 * with long pauses between one request and the next. So a page runs on until it
 * has asked for nothing for a while. */
#define FETCH_MS 120000
#define DRAW_MS 20000
static long fetched_ms, next_fetch;
static void settle(void) { settle_ms = fetched_ms = mono_ms(); settle_at = 0; }
static int still_coming(long now) { return now - settle_ms < FETCH_MS && now - fetched_ms < DRAW_MS; }

/* After something was typed and sent, an answer may come at any time: the page
 * runs on for a while and is looked at again and again. */
#define LIVE_MS 180000
static long typed_ms, live_until, next_live, wifi_ms;
static void sent(void) {
    if (typed_ms && mono_ms() - typed_ms < 300000) { live_until = mono_ms() + LIVE_MS; next_live = wifi_ms = 0; }
}

static void look(int whole) {
    int was = page_h, whole_view = marked || !have_page;
    if (problem[0]) {
        if (!have_page || marked) { have_page = 1; marked = strip_h = 0; page_h = VIEW_H; draw_all(); }
        return;
    }
    int w = 0, h = 0, r;
    if (whole) { if (place(0, 0)) return; if (fetching) fetched_ms = mono_ms(); r = shot(); }
    else { if (place(&w, &h)) return; r = take(w, h, pos); }
    if (r < 0 || finger || rough || (marked && late.type == EV_TAP)) return; /* sharpen(), or the tap's own look, shows it */
    if (r > 0 || marked || was != page_h) { marked = 0; paint(grey);
        /* only what changed, so that a line of dots doesn't redraw it all */
        if (whole_view || r <= 0 || was != page_h) refresh(0, TOP_H, W, VIEW_H, WF_GC16, 0, 0);
        else refresh(0, TOP_H + diff_a, W, diff_b - diff_a, WF_GC16, 0, 0);
    }
}

/* Wi-Fi may have gone off to save power while the page was being read. */
static void need_wifi(void) {
    if (access("/usr/local/bin/wifi-auto", X_OK) == 0) run("/usr/local/bin/wifi-auto", "need", "20");
    char a[1024], b[1024];
    int na = 0, nb = 0;
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (f) { na = fread(a, 1, sizeof a, f); fclose(f); }
    if ((f = fopen(ROOT "/etc/resolv.conf", "r"))) { nb = fread(b, 1, sizeof b, f); fclose(f); }
    if (na > 0 && (na != nb || memcmp(a, b, na)) && (f = fopen(ROOT "/etc/resolv.conf", "w"))) { fwrite(a, 1, na, f); fclose(f); }
}

static void navigate(const char *url) {
    char arg[4200];
    typed_ms = live_until = 0;
    snprintf(pending, sizeof pending, "%s", url);
    snprintf(cur_url, sizeof cur_url, "%s", url);
    have_page = field_open = pos = unsynced = finger = rough = box_scrolls = strip_h = strip_y = 0;
    page_h = VIEW_H;
    if (state == E_OFF || state == E_DEAD) engine_start();
    loading = 1;
    draw_all();
    if (state != E_READY) return; /* the main loop sends it once Firefox is up */
    need_wifi();
    int k = json_str(arg + 1, sizeof arg - 3, pending);
    arg[0] = '[';
    snprintf(arg + 1 + k, 2, "]");
    pending[0] = problem[0] = 0;
    call("go", arg, 30000);
    next_look = mono_ms() + 1500;
}

/* ---- recent sites ------------------------------------------------------------ */

#define NRECENT 6
static struct { char url[1024], title[128]; rect r; } recent[NRECENT];
static int nrecent;

static void recent_load(void) {
    char l[1300];
    FILE *f = fopen(RECENT, "r");
    nrecent = 0;
    while (f && nrecent < NRECENT && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\n")] = 0;
        char *t = strchr(l, '\t');
        if (!t) continue;
        *t++ = 0;
        snprintf(recent[nrecent].url, sizeof recent[0].url, "%s", l);
        snprintf(recent[nrecent++].title, sizeof recent[0].title, "%s", t);
    }
    if (f) fclose(f);
}

/* Puts the page at the top, in place of the last one from the same site. */
static void recent_add(void) {
    char host[256], h[256];
    if (strncmp(cur_url, "http", 4) || strlen(cur_url) >= sizeof recent[0].url || strpbrk(cur_url, "\t\n")) return;
    url_host(cur_url, host, sizeof host);
    int i = 0;
    for (; i < nrecent; i++) { url_host(recent[i].url, h, sizeof h); if (!strcmp(h, host)) break; }
    if (i == 0 && nrecent && !strcmp(recent[0].url, cur_url)) return;
    if (i == nrecent) { if (nrecent < NRECENT) nrecent++; else i--; }
    memmove(&recent[1], &recent[0], sizeof recent[0] * i);
    snprintf(recent[0].url, sizeof recent[0].url, "%s", cur_url);
    snprintf(recent[0].title, sizeof recent[0].title, "%s", cur_title[0] ? cur_title : host);
    for (char *p = recent[0].title; *p; p++) if (*p == '\t' || *p == '\n') *p = ' ';
    FILE *f = save_begin(RECENT);
    for (int k = 0; f && k < nrecent; k++) fprintf(f, "%s\t%s\n", recent[k].url, recent[k].title);
    save_end(f, RECENT, 0);
}

/* ---- screens ----------------------------------------------------------------- */

static rect search_r, set_btn, get_btn;

static int installed(void) { return access(IMAGE, F_OK) == 0; }

static void draw_start(void) {
    cur_url[0] = pending[0] = 0;
    have_page = field_open = loading = 0;
    fill(0, 0, W, H, WHITE);
    search_r = set_btn = get_btn = none;
    if (!installed()) {
        header("Firefox");
        icon_globe(W / 2, 400, 200);
        text_center(&f_serif_bold, 72, W / 2, 540, "Firefox isn't here yet", BLACK);
        text_center(&f_ui, 34, W / 2, 660, "It downloads about 130 MB from Alpine Linux, over Wi-Fi,", 0x40);
        text_center(&f_ui, 34, W / 2, 710, "and takes 800 MB of the drive. That takes a few minutes.", 0x40);
        pill(get_btn = (rect){MARGIN, 800, W - 2 * MARGIN, 110}, "Download Firefox", 1);
        flip();
        return;
    }
    draw_top();
    icon_globe(W / 2, 300, 170);
    text_center(&f_serif_bold, 80, W / 2, 400, "Firefox", BLACK);
    text_center(&f_serif_italic, 42, W / 2, 500, "the whole web, on paper", 0x50);
    search_r = (rect){MARGIN, 590, W - 2 * MARGIN, 110};
    rrect_line(search_r.x + 1.5f, search_r.y + 1.5f, search_r.w - 3, search_r.h - 3, 55, 3, BLACK);
    ring(search_r.x + 60, search_r.y + 50, 18, 4, BLACK);
    line(search_r.x + 73, search_r.y + 63, search_r.x + 88, search_r.y + 78, 5, BLACK);
    text(&f_ui, 38, search_r.x + 110, search_r.y + 32, "Search the web", 0x70);
    if (nrecent) text(&f_ui_bold, 30, MARGIN, 750, "RECENT", 0x60);
    for (int i = 0; i < nrecent; i++) {
        rect r = recent[i].r = (rect){MARGIN, 795 + i * 82, W - 2 * MARGIN, 82};
        char host[256], fit[300];
        url_host(recent[i].url, host, sizeof host);
        host_fit(&f_ui, 26, host, 330, fit, sizeof fit);
        text_right(&f_ui, 26, W - MARGIN, r.y + 28, fit, 0x70);
        text_fit(&f_serif_bold, 42, recent[i].title, r.w - 360, fit, sizeof fit);
        text(&f_serif_bold, 42, MARGIN, r.y + 14, fit, BLACK);
        fill(MARGIN, r.y + 80, r.w, 1, 0xC0);
    }
    pill(set_btn = (rect){W / 2 - 160, H - 130, 320, 90}, "Settings", 0);
    flip();
}

/* Lets Firefox close by itself behind the app's back. */
static void engine_quit(void) {
    if (sup < 0) return;
    thaw();
    if (state == E_READY && send_msg("quit", "[]") == 0) order('q');
    close(sup);
    if (sock >= 0) close(sock);
    if (listener >= 0) close(listener);
    sup = sock = listener = -1;
    state = E_OFF;
}

/* Waits until no Firefox is left, so its files can be changed. */
static int engine_gone(void) {
    engine_quit();
    int fd = open("/run/firefox-app.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600), ok = 0;
    for (int i = 0; i < 300 && !ok; i++) { ok = flock(fd, LOCK_EX | LOCK_NB) == 0; if (!ok) usleep(100000); }
    close(fd);
    return ok;
}

/* Runs engine install, move or remove, with its progress. */
static void engine_job(const char *what, const char *title) {
    char l[400], why[200] = "";
    int p[2], done = 0, shown = -1, n, m;
    toast(title);
    if (!engine_gone()) { toast("Firefox is still closing, try again"); sleep(2); return; }
    if (!strcmp(what, "install")) need_wifi();
    if (pipe(p)) return;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        dup2(open("/dev/null", O_RDONLY), 0);
        close_fds(-1);
        execl(ENGINE, "engine", what, (char *)0);
        _exit(127);
    }
    close(p[1]);
    FILE *f = fdopen(p[0], "r");
    while (f && fgets(l, sizeof l, f)) {
        idle_touch();
        l[strcspn(l, "\n")] = 0;
        if (!strcmp(l, "DONE")) done = 1;
        if (!strncmp(l, "ERROR ", 6)) snprintf(why, sizeof why, "%s", l + 6);
        if (sscanf(l, "(%d/%d)", &n, &m) == 2 && m > 0 && n * 10 / m != shown) {
            shown = n * 10 / m;
            snprintf(l, sizeof l, "%s %d%%", title, n * 100 / m);
            toast(l);
        }
    }
    if (f) fclose(f);
    waitpid(pid, 0, 0);
    input_drain();
    toast(done ? "Done" : why[0] ? why : "That didn't work");
    sleep(done ? 1 : 4);
}

static int confirm(const char *title, const char *l1, const char *l2, const char *yes) {
    int bw = (W - 2 * MARGIN - 40) / 2;
    rect y = {MARGIN + bw + 40, 480, bw, 110}, n = {MARGIN, 480, bw, 110};
    header(title);
    text(&f_ui, 34, MARGIN, 260, l1, 0x40);
    text(&f_ui, 34, MARGIN, 310, l2, 0x40);
    pill(n, "Cancel", 0);
    pill(y, yes, 1);
    flip();
    for (;;) {
        event e = input_wait(-1);
        if (e.type == EV_POWER) { sleep_frozen(); continue; }
        if (e.type != EV_TAP) continue;
        if (hit(y, e.x, e.y)) return 1;
        if (hit(n, e.x, e.y) || hit(back_btn, e.x, e.y)) return 0;
    }
}

/* ---- settings ------------------------------------------------------------------- */

static rect strict_btn, ublock_btn, light_set, update_btn, delete_btn;

static void draw_setting(rect *btn, int y, const char *name, const char *l1, const char *l2, int on) {
    text(&f_serif_bold, 52, MARGIN, y, name, BLACK);
    text(&f_ui, 32, MARGIN, y + 78, l1, 0x40);
    text(&f_ui, 32, MARGIN, y + 124, l2, 0x40);
    pill(*btn = (rect){W - MARGIN - 160, y + 30, 160, 90}, on ? "On" : "Off", on);
    fill(MARGIN, y + 196, W - 2 * MARGIN, 1, 0xC0);
}
static void draw_settings(void) {
    int bw = (W - 2 * MARGIN - 40) / 2;
    header("Firefox settings");
    draw_setting(&strict_btn, 210, "Strict mode", "Blocks more of what follows you around.", "It breaks some sites.", strict);
    draw_setting(&ublock_btn, 440, "uBlock Origin", "Blocks ads and more trackers, but makes", "Firefox slower on this Kindle.", ublock);
    draw_setting(&light_set, 670, "Light pages", "Turns off scripts, for speed. If a site needs", "them, tap Light at the top of the page.", light);
    pill(update_btn = (rect){MARGIN, H - 130, bw, 90}, "Update Firefox", 0);
    pill(delete_btn = (rect){MARGIN + bw + 40, H - 130, bw, 90}, "Delete Firefox", 0);
    flip();
}

/* Firefox takes a change at once if it is running, or else when it starts. */
static int engine_ready(void) {
    if (state == E_CONNECT) toast("Starting Firefox...");
    while (state == E_CONNECT) { engine_step(); usleep(100000); }
    return state == E_READY;
}
static void set_strict(void) {
    char arg[400];
    strict = !strict;
    settings_save();
    if (!engine_ready()) return;
    snprintf(arg, sizeof arg, "[[\"" P_TABLE "\",\"%s\"],[\"" P_EXCEPT "\",%s]]", tracker_lists(), strict ? "false" : "true");
    call("prefs", arg, 20000);
}
static void set_light(void) {
    light = !light;
    settings_save();
    if (engine_ready()) call("prefs", light ? "[[\"inkwell.light\",true]]" : "[[\"inkwell.light\",false]]", 20000);
}
static void set_ublock(void) {
    if (!engine_ready()) { toast("Firefox isn't running"); sleep(2); return; }
    toast(ublock ? "Turning uBlock Origin off..." : "Getting uBlock Origin...");
    if (!ublock) need_wifi();
    hurry(1);
    char *v = call("ublock", ublock ? "[0]" : "[1]", 120000);
    hurry(0);
    int on = v ? *v == '1' : ublock;
    if (on == ublock) { toast(ublock ? "That didn't work" : "uBlock Origin couldn't be downloaded"); sleep(3); }
    ublock = on;
    settings_save();
    /* It gets its lists now, and keeps them in a form that loads quickly. */
    if (ublock) keep_awake = mono_ms() + 300000;
    input_drain();
}

static void settings_page(void) {
    draw_settings();
    for (;;) {
        event e = input_wait(state == E_CONNECT ? 100 : -1);
        if (state == E_CONNECT) engine_step();
        if (e.type == EV_POWER) { sleep_frozen(); continue; }
        if (e.type == EV_DOWN) {
            rect r[] = {back_btn, strict_btn, ublock_btn, light_set, update_btn, delete_btn};
            for (int i = 0; i < 6; i++) if (hit(r[i], e.x, e.y)) press_on(r[i]);
            continue;
        }
        if (e.type != EV_TAP) continue;
        if (!hit(back_btn, e.x, e.y) && !hit(strict_btn, e.x, e.y) && !hit(ublock_btn, e.x, e.y) && !hit(light_set, e.x, e.y) &&
            !hit(update_btn, e.x, e.y) && !hit(delete_btn, e.x, e.y)) { press_off(); continue; }
        press_forget();
        if (hit(back_btn, e.x, e.y)) return;
        if (hit(strict_btn, e.x, e.y)) set_strict();
        else if (hit(ublock_btn, e.x, e.y)) set_ublock();
        else if (hit(light_set, e.x, e.y)) set_light();
        else if (hit(update_btn, e.x, e.y)) {
            engine_job("install", "Updating Firefox...");
            if (installed()) engine_start();
        } else if (hit(delete_btn, e.x, e.y)) {
            if (confirm("Delete Firefox", "This frees about 800 MB, and also deletes its logins,", "cookies and recent sites. You can download it again.", "Delete")) {
                engine_job("remove", "Deleting Firefox...");
                unlink(RECENT);
                unlink(ZOOM);
                unlink(SETTINGS);
                nrecent = strict = ublock = light = 0;
                zoom = 2;
                return;
            }
        }
        draw_settings();
    }
}

static void url_encode(const char *in, char *out, int n) {
    int k = 0;
    for (; *in && k < n - 4; in++) {
        unsigned char c = *in;
        if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || strchr("-_.~", c)) out[k++] = c;
        else if (c == ' ') out[k++] = '+';
        else k += snprintf(out + k, n - k, "%%%02X", c);
    }
    out[k] = 0;
}

/* The keyboard's screen. Firefox pauses while keys come in: a busy page would
 * take most of the processor, and every key would wait for it. It goes on in
 * between, or a chat would lose its connection. */
static void hold(int on) {
    if (!on) thaw();
    else if (state == E_READY && mono_ms() > keep_awake) freeze();
}
static int ask_text(const char *title, const char *prompt, char *buf, int n, int secret) {
    int was = frozen;
    typing_hook = hold;
    hurry(1); /* until the main loop decides again */
    int ok = text_entry(title, prompt, buf, n, secret);
    typing_hook = 0;
    if (!was) thaw();
    return ok;
}

static void ask_address(int typed) { /* a key that was typed to get here, or 0 */
    char input[512] = {(char)typed}, url[2048], q[1600];
    kb_enter_label = "Go";
    if (!ask_text("Go to", "Search, or type a web address", input, sizeof input, 0) || !input[0]) {
        if (cur_url[0]) draw_all(); else draw_start();
        return;
    }
    if (!strncmp(input, "http://", 7) || !strncmp(input, "https://", 8)) snprintf(url, sizeof url, "%s", input);
    else if (strchr(input, '.') && !strchr(input, ' ')) snprintf(url, sizeof url, "https://%s", input);
    /* DuckDuckGo's plain results page, much lighter than its usual one. Like
     * the other engines tried, it may ask once whether a person is searching. */
    else { url_encode(input, q, sizeof q); snprintf(url, sizeof url, "https://html.duckduckgo.com/html/?q=%s", q); }
    navigate(url);
}

/* A page's drop-down list, as a page of its own. The choice, or -1. */
static int choose(char *list) {
    char *opt[200];
    int n = 0, first = 0;
    const int per = 11;
    for (char *s = strtok(list, "\n"); s && n < 200; s = strtok(0, "\n")) opt[n++] = s;
    for (;;) {
        rect r[11], prev = none, next = none;
        header("Choose one");
        for (int i = 0; i < per && first + i < n; i++) pill(r[i] = (rect){MARGIN, 186 + i * 98, W - 2 * MARGIN, 86}, opt[first + i], 0);
        if (first > 0) pill(prev = (rect){MARGIN, H - 110, 240, 84}, "< Prev", 0);
        if (first + per < n) pill(next = (rect){W - MARGIN - 240, H - 110, 240, 84}, "Next >", 1);
        flip();
        for (;;) {
            event e = input_wait(-1);
            if (e.type == EV_POWER) { sleep_frozen(); continue; }
            if (e.type != EV_TAP) continue;
            if (hit(back_btn, e.x, e.y)) return -1;
            for (int i = 0; i < per && first + i < n; i++) if (hit(r[i], e.x, e.y)) return first + i;
            if (hit(prev, e.x, e.y)) { first -= per; break; }
            if (hit(next, e.x, e.y)) { first += per; break; }
        }
    }
}

static void press_enter(void) {
    call("enter", "[]", 20000);
    sent();
    field_open = 0;
}

/* A finger on the page at panel point (px, py). */
/* The end of a tap: the bar shows what it led to. */
static void tap_done(void) {
    int show = update_state() | tap_waits;
    tap_ms = tap_waits = 0;
    if (show) show_bar();
    settle();
    sent();
}
static void tap_page(int px, int py) {
    char arg[64], js[1700];
    double z = zooms[zoom];
    int x = (int)(px / z), y = (int)((py - TOP_H) / z);
    snprintf(arg, sizeof arg, "[%d,%d]", x, y);
    mark(px, py);
    need_wifi();
    field_open = 0;
    tap_ms = mono_ms();
    char *v = call("options", arg, 20000);
    if (v && *v) {
        tap_ms = tap_waits = 0;
        int k = choose(v);
        if (k >= 0) { snprintf(arg, sizeof arg, "[%d]", k); call("pick", arg, 20000); }
        draw_all();
        settle();
        return;
    }
    call("tap", arg, 20000);
    v = call("field", arg, 20000);
    if (v && *v) {
        tap_ms = tap_waits = 0;
        int secret = v[0] == '1', search = 0;
        char label[80] = "", buf[512] = "";
        char *a = strchr(v, '\n'), *b = a ? strchr(a + 1, '\n') : 0, *c = b ? strchr(b + 1, '\n') : 0;
        if (c) {
            search = a[1] == '1';
            *c = 0;
            snprintf(label, sizeof label, "%s", b + 1);
            snprintf(buf, sizeof buf, "%s", c + 1);
        }
        kb_enter_label = search ? "Search" : "Done";
        int ok = ask_text("Type", label[0] ? label : "Text for this field", buf, sizeof buf, secret);
        if (ok) {
            int k = json_str(js + 1, sizeof js - 3, buf);
            js[0] = '[';
            snprintf(js + 1 + k, 2, "]");
            call("type", js, 20000);
            typed_ms = mono_ms();
            if (search) press_enter(); else field_open = 1;
        }
        memset(buf, 0, sizeof buf);
        memset(js, 0, sizeof js);
        draw_all();
    }
    tap_done();
}

static void next_size(void) {
    double was = zooms[zoom];
    zoom = (zoom + 1) % NZOOM;
    FILE *f = save_begin(ZOOM);
    if (f) fprintf(f, "%g\n", zooms[zoom]);
    save_end(f, ZOOM, 0);
    char arg[16];
    snprintf(arg, sizeof arg, "[%.4f]", zooms[zoom] / 2);
    call("zoom", arg, 20000);
    if (!box_scrolls) { pos = (int)(pos * zooms[zoom] / was); unsynced = 1; }
    strip_h = 0; /* the old size is no use to scroll through */
    settle();
}

static void press_any(int x, int y) {
    rect all[] = {back_btn, addr_btn, home_btn, light_btn, reload_btn, size_btn, enter_btn};
    rect start[] = {back_btn, addr_btn, search_r, set_btn, get_btn};
    if (cur_url[0]) { for (int i = 0; i < 7; i++) if (hit(all[i], x, y)) { press_on(all[i]); return; } return; }
    for (int i = 0; i < 5; i++) if (hit(start[i], x, y)) { press_on(start[i]); return; }
    for (int i = 0; installed() && i < nrecent; i++) if (hit(recent[i].r, x, y)) { press_on(recent[i].r); return; }
}

static void go_back(void) {
    need_wifi();
    call("back", "[]", 20000);
    loading = 1;
    show_bar();
    next_look = mono_ms() + 1500;
}
static void reload(void) {
    if (loading) call("stop", "[]", 20000);
    else { need_wifi(); call("reload", "[]", 20000); loading = 1; next_look = mono_ms() + 3000; }
    show_bar();
}

/* Scrolls as a finger would that moved by so many pixels and stopped. */
static void scroll_by(int by) {
    int y = TOP_H + VIEW_H / 2;
    if (gesture((event){EV_DOWN, W / 2, y, W / 2, y})) gesture((event){EV_TAP, W / 2, y, W / 2, y - by});
}

/* A real keyboard, outside of a text box: the keys a browser has. */
static void key_typed(int key, int mods) {
    int ctrl = mods & MOD_CTRL, alt = mods & MOD_ALT;
    if (!installed()) return;
    if ((ctrl && (key | 32) == 'l') || key == HK_F1 + 5) { ask_address(0); return; }
    if (!cur_url[0]) { if (!ctrl && !alt && key > ' ' && key < 127) ask_address(key); return; }
    if (state != E_READY) return;
    if ((ctrl && (key | 32) == 'r') || key == HK_F1 + 4) reload();
    else if (key == HK_BACK || (alt && key == HK_LEFT)) { if (can_back) go_back(); }
    else if (ctrl || alt) return;
    else if (key == HK_ENTER) { if (field_open) { press_enter(); draw_all(); settle(); } }
    else if (key == HK_DOWN) scroll_by(VIEW_H / 4);
    else if (key == HK_UP) scroll_by(-VIEW_H / 4);
    else if (key == HK_PGDN || (key == ' ' && !(mods & MOD_SHIFT))) scroll_by(VIEW_H - 100);
    else if (key == HK_PGUP || key == ' ') scroll_by(100 - VIEW_H);
    else if (key == HK_HOME) scroll_by(-pos);
    else if (key == HK_END) scroll_by(page_h - VIEW_H - pos);
}

int main(void) {
    if (fb_open() || fonts_load()) return 1;
    mlockall(MCL_CURRENT); /* or a finger waits for this program to be read back in when memory is short */
    grey = malloc((long)W * STRIP_H);
    bw = malloc((long)W * STRIP_H);
    if (!grey || !bw) return 1;
    input_open();
    idle_hook = sleep_frozen;
    want_keys = 1;
    coalesce_moves = 1;
    signal(SIGPIPE, SIG_IGN);
    FILE *f = fopen(ZOOM, "r");
    double saved = 0;
    if (f) { if (fscanf(f, "%lf", &saved) != 1) saved = 0; fclose(f); }
    for (int i = 0; i < NZOOM; i++) if (saved == zooms[i]) zoom = i;
    if ((f = fopen(GOVERNOR, "r"))) { if (fscanf(f, "%31s", usual) != 1) usual[0] = 0; fclose(f); }
    if (!installed() && access(VERSION1, X_OK) == 0) {
        draw_start();
        engine_job("move", "Moving Firefox to the drive...");
    }
    recent_load();
    settings_load();
    draw_start();
    if (installed()) engine_start();
    long touched = mono_ms();
    while (!want_exit) {
        int starting = state == E_CONNECT;
        int busy = starting || (cur_url[0] && state == E_READY && (loading || settle_at < NSETTLE));
        hurry(starting || (state == E_READY && cur_url[0] && (loading || (have_page && fetched_ms > settle_ms && still_coming(mono_ms())))));
        event e;
        want_moves = have_page && cur_url[0];
        if (late.type == EV_TAP) { e = late; late.type = EV_NONE; if (mono_ms() - late_ms > 8000) { settle(); continue; } }
        else e = input_wait(finger ? 1000 : rough || busy ? 100 : cur_url[0] && loading && !have_page && state == E_READY ? 500 : frozen || state != E_READY ? -1 : 2000);
        long now = mono_ms();
        sharpen();
        if (e.type != EV_NONE) touched = now;
        if (e.type == EV_POWER) { sleep_frozen(); continue; }
        if (gesture(e)) continue;
        if (e.type == EV_MOVE) continue;
        if (e.type == EV_DOWN) { press_any(e.x, e.y); continue; }
        if (e.type == EV_KEYPRESS) { key_typed(e.x, e.y); continue; }
        if (e.type == EV_NONE) {
            if (starting) {
                if (engine_step() && pending[0]) { char u[2048]; snprintf(u, sizeof u, "%s", pending); navigate(u); }
            } else if (state == E_READY && cur_url[0] && loading) {
                int bars = update_state();
                if (!loading) { settle(); if (!problem[0]) recent_add(); else have_page = 0; }
                if (now >= next_look || !loading) {
                    look(0);
                    next_look = mono_ms() + (have_page ? 4000 : 500);
                }
                if (bars) show_bar();
                touched = now;
            } else if (state == E_READY && cur_url[0] && settle_at < NSETTLE) {
                if (now - settle_ms >= settle_after[settle_at]) {
                    settle_at++;
                    if (update_state()) show_bar();
                    look(1);
                    if (loading) next_look = mono_ms() + 3000;
                    next_fetch = mono_ms() + 4000;
                }
            } else if (state == E_READY && cur_url[0] && have_page && now < live_until) {
                if (now >= next_live) {
                    if (now - wifi_ms > 60000) { need_wifi(); wifi_ms = now; }
                    if (update_state()) show_bar();
                    look(1);
                    next_live = mono_ms() + 5000;
                }
            } else if (state == E_READY && cur_url[0] && have_page && still_coming(now)) {
                if (now >= next_fetch) {
                    if (update_state()) show_bar();
                    look(1);
                    next_fetch = mono_ms() + 5000;
                }
            } else if (state == E_READY && now - touched > FREEZE_MS && now > keep_awake) freeze();
            if (state == E_DEAD && cur_url[0] && !field_open && (loading || busy)) {
                loading = 0;
                draw_all();
                toast("Firefox stopped. Reload to try again");
            }
            continue;
        }
        if (e.type != EV_TAP) continue;
        if (leaves(e)) break;
        if (!cur_url[0]) {
            press_forget();
            if (hit(get_btn, e.x, e.y)) {
                engine_job("install", "Downloading Firefox...");
                draw_start();
                if (installed()) engine_start();
            } else if (hit(addr_btn, e.x, e.y) || hit(search_r, e.x, e.y)) { if (installed()) ask_address(0); }
            else if (hit(set_btn, e.x, e.y)) {
                settings_page();
                draw_start();
                touched = mono_ms();
            } else for (int i = 0; i < nrecent; i++) if (hit(recent[i].r, e.x, e.y)) {
                char u[1024];
                snprintf(u, sizeof u, "%s", recent[i].url);
                navigate(u);
                break;
            }
            continue;
        }
        if (hit(addr_btn, e.x, e.y)) { press_forget(); ask_address(0); continue; }
        if (state != E_READY) {
            press_forget();
            if (hit(reload_btn, e.x, e.y) && state == E_DEAD) { char u[2048]; snprintf(u, sizeof u, "%s", cur_url); navigate(u); }
            continue;
        }
        if (hit(back_btn, e.x, e.y)) {
            press_forget();
            go_back();
        } else if (hit(reload_btn, e.x, e.y)) {
            press_forget();
            reload();
        } else if (hit(light_btn, e.x, e.y)) {
            press_forget();
            need_wifi();
            call("full", page_light == 1 ? "[1]" : "[0]", 20000);
            page_light = 3 - page_light;
            loading = 1;
            show_bar();
            next_look = mono_ms() + 1500;
        } else if (hit(size_btn, e.x, e.y)) { press_off(); next_size(); }
        else if (hit(enter_btn, e.x, e.y)) { press_forget(); press_enter(); draw_all(); settle(); }
        else if (e.y >= TOP_H && have_page && !problem[0]) tap_page(e.x, e.y);
        else press_off();
    }
    hurry(0);
    engine_quit();
    return 0;
}
