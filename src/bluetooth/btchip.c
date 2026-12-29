/* btchip: starts the Paperwhite 4's Bluetooth chip, hands it to the kernel as
 * hci0 and holds it until it is told to stop (SIGTERM), then turns it off.
 * Usage: btchip FIRMWARE READY_FILE
 *        btchip check      0 if this is the Kindle and firmware it is for
 *
 * The order matters. Amazon's kernel ignores the interrupt of the chip's
 * serial port, without clearing it, until 1 is written to uart_clk. Opening
 * the port before that locks up the only processor core, and the Kindle has
 * to be restarted by hand. The port is then bound again so that it learns
 * its new clock, as Amazon's own btd does. Another firmware may want another
 * order, so on any but the one this was tested with it touches nothing. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifndef ROOT /* the test has a chip of its own */
#define ROOT ""
#endif
#define SLEEP ROOT "/proc/bluetooth/sleep/"
#define ENABLE ROOT "/proc/bluetooth/btenable"
#define DRIVER ROOT "/sys/bus/platform/drivers/imx-uart/"
#define PORT "2034000.serial\n"
#define N_HCI_LINE 15
#define TESTED "_rex-360278" /* the board and build of Kindle firmware 5.12.4 */
#define HCIUARTSETPROTO _IOW('U', 200, int)

static volatile sig_atomic_t stop;
static void on_stop(int s) { (void)s; stop = 1; }
static int fd = -1;

static void nap(int ms) {
    struct timespec t = {ms / 1000, ms % 1000 * 1000000L};
    while (nanosleep(&t, &t) < 0 && errno == EINTR) {}
}
/* The same while starting, but over at once when told to stop: 0 then. */
static int settle(int ms) {
    while (ms > 0 && !stop) { nap(ms < 25 ? ms : 25); ms -= 25; }
    return !stop;
}
static long now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}
static int put(const char *path, const char *s) {
    int f = open(path, O_WRONLY | O_CLOEXEC);
    int ok = f >= 0 && write(f, s, strlen(s)) == (ssize_t)strlen(s);
    if (!ok) perror(path);
    if (f >= 0) close(f);
    return ok;
}
static int speed(speed_t rate) {
    struct termios t;
    if (tcgetattr(fd, &t)) return 0;
    cfmakeraw(&t);
    t.c_cflag |= CREAD | CLOCAL | CRTSCTS;
    t.c_cc[VMIN] = t.c_cc[VTIME] = 0;
    cfsetispeed(&t, rate);
    cfsetospeed(&t, rate);
    return tcsetattr(fd, TCSANOW, &t) == 0;
}

/* Sends a command and waits for its answer. The length of what came back
 * after the command's number, status first, or -1. */
static unsigned char in[1024];
static int nin;
static void drop(int n) { memmove(in, in + n, nin - n); nin -= n; }
static int command(int op, const void *data, int n, unsigned char *out, int max, int ms) {
    unsigned char p[260] = {1, op & 255, op >> 8, n};
    long end = now() + ms;
    int at = 0;
    if (n) memcpy(p + 4, data, n);
    while (at < n + 4) {
        struct pollfd w = {fd, POLLOUT, 0};
        if (now() >= end || stop) return -1;
        if (poll(&w, 1, 100) <= 0) continue;
        ssize_t k = write(fd, p + at, n + 4 - at);
        if (k > 0) at += k;
        else if (errno != EAGAIN && errno != EINTR) return -1;
    }
    for (;;) {
        while (nin) { /* whole events, after anything that isn't one */
            int skip = 0;
            while (skip < nin && in[skip] != 4) skip++;
            if (skip) { drop(skip); continue; }
            if (nin < 3 || nin < 3 + in[2]) break;
            int len = in[2], mine = in[1] == 0x0E && len >= 4 && in[4] == (op & 255) && in[5] == op >> 8, got = len - 3;
            if (got > max) got = max;
            if (mine) memcpy(out, in + 6, got);
            drop(3 + len);
            if (mine) return got;
        }
        long left = end - now();
        if (left <= 0 || stop) return -1;
        struct pollfd r = {fd, POLLIN, 0};
        if (poll(&r, 1, left > 200 ? 200 : (int)left) <= 0) continue;
        ssize_t k = read(fd, in + nin, sizeof in - nin);
        if (k > 0) nin += k;
        else if (k == 0 || (errno != EAGAIN && errno != EINTR)) return -1;
    }
}
static int say(const char *what) { fprintf(stderr, "btchip: %s\n", what); return 0; }
static int ask(const char *name, int op, const void *data, int n) {
    unsigned char r[64];
    int k = command(op, data, n, r, sizeof r, 2000);
    if (k >= 1 && !r[0]) return 1;
    fprintf(stderr, "btchip: %s: %s\n", name, k < 1 ? "no answer" : "refused");
    return 0;
}
static int reset(void) {
    unsigned char r[8];
    for (int i = 0; i < 4 && !stop; i++) if (command(0x0C03, 0, 0, r, sizeof r, 1000) >= 1 && !r[0]) return 1;
    return say("the chip doesn't answer");
}
static int full_speed(void) {
    static const unsigned char rate[6] = {0, 0, 0x80, 0x84, 0x1E, 0}; /* 2,000,000 */
    if (!ask("speed", 0xFC18, rate, 6) || !settle(50)) return 0;
    if (!speed(B2000000)) return say("the port can't go faster");
    return settle(50);
}
static void flush(void) { nin = 0; tcflush(fd, TCIOFLUSH); }

static int firmware(const char *path) {
    unsigned char h[3], d[256];
    FILE *f = fopen(path, "rb");
    if (!f) return say("no firmware");
    int ok = ask("download mode", 0xFC2E, 0, 0) && settle(100), parts = 0;
    while (ok && fread(h, 1, 3, f) == 3) {
        ok = fread(d, 1, h[2], f) == h[2] && ask("firmware", h[0] | h[1] << 8, d, h[2]);
        parts++;
    }
    ok = ok && feof(f) && parts;
    fclose(f);
    return ok || say("the firmware didn't load");
}

/* The address the Kindle was made with. The chip's own is the same on all. */
static int address(void) {
    char hex[13] = "";
    unsigned a[6];
    FILE *f = fopen(ROOT "/proc/bt_mac_addr", "r");
    int ok = f && fread(hex, 1, 12, f) == 12;
    if (f) fclose(f);
    if (!ok || sscanf(hex, "%2x%2x%2x%2x%2x%2x", a, a + 1, a + 2, a + 3, a + 4, a + 5) != 6) return say("no address");
    unsigned char le[6];
    for (int i = 0; i < 6; i++) le[i] = a[5 - i];
    return ask("address", 0xFC01, le, 6);
}

static int start(const char *fw) {
    if (!put(SLEEP "uart_clk", "1\n") || !settle(200)) return 0;
    if (!put(DRIVER "unbind", PORT)) return 0;
    settle(500); /* and always bound again */
    if (!put(DRIVER "bind", PORT) || !settle(500)) return 0;
    fd = open(ROOT "/dev/ttymxc2", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 || !speed(B115200)) return say("no serial port");
    if (!put(SLEEP "btwake", "0\n") || !put(ENABLE, "1\n") || !settle(400)) return 0;
    flush();
    if (!reset() || !full_speed() || !firmware(fw)) return 0;
    /* It starts again with the new firmware, at the first speed. */
    if (!settle(400) || !speed(B115200)) return 0;
    flush();
    return reset() && full_speed() && address() && reset();
}

/* The first line of the firmware's version ends in its board and build. */
static int tested(void) {
    char l[200] = "";
    FILE *f = fopen(ROOT "/proc/1/root/etc/version.txt", "r");
    if (f) { if (!fgets(l, sizeof l, f)) l[0] = 0; fclose(f); }
    l[strcspn(l, "\r\n")] = 0;
    size_t n = strlen(l), k = strlen(TESTED);
    return n > k && !strcmp(l + n - k, TESTED);
}

int main(int argc, char **argv) {
    if (!tested()) return say("only for Kindle firmware 5.12.4 on a Paperwhite 4") + 3;
    if (argc == 2 && !strcmp(argv[1], "check")) return 0;
    struct sigaction sa = {.sa_handler = on_stop};
    sigset_t term, before;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    signal(SIGHUP, SIG_IGN);
    if (argc != 3) return 2;
    /* Changing the clock pauses the console's port, which must be in use. */
    int console = open(ROOT "/dev/ttymxc0", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (console < 0) return say("no console port") + 1;
    int ok = start(argv[1]) && !stop;
#ifndef NO_KERNEL
    int attached = 0, hci = N_HCI_LINE, tty = 0;
    if (ok) {
        attached = ioctl(fd, TIOCSETD, &hci) == 0;
        ok = attached && ioctl(fd, HCIUARTSETPROTO, 0) == 0;
        if (!ok) say("the kernel didn't take the chip");
    }
#endif
    if (ok) {
        int r = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (r >= 0) close(r);
    }
    /* Blocked while looking, so that a signal can't slip in before the wait. */
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigaddset(&term, SIGINT);
    sigprocmask(SIG_BLOCK, &term, &before);
    while (ok && !stop) sigsuspend(&before);
#ifndef NO_KERNEL
    if (attached) ioctl(fd, TIOCSETD, &tty);
#endif
    if (fd >= 0) close(fd);
    nap(100);
    put(ENABLE, "0\n");
    nap(50);
    put(SLEEP "uart_clk", "0\n"); /* only once the port is closed */
    return !ok;
}
