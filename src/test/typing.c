/* Two thumbs on the on-screen keyboard, through the code that reads the
 * touch panel: every key counts, in the order the fingers landed. */
#include "../ui/ui.h"

static int fd_in, bad, checks;
static void ev(int type, int code, int value) {
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = type;
    e.code = code;
    e.value = value;
    if (write(fd_in, &e, sizeof e) != sizeof e) abort();
}
/* As the kernel does, a position is only sent when the slot's changed. */
static void down(int slot, int x, int y) {
    ev(EV_ABS, ABS_MT_SLOT, slot);
    ev(EV_ABS, ABS_MT_TRACKING_ID, 10 + slot);
    if (x >= 0) ev(EV_ABS, ABS_MT_POSITION_X, x);
    if (y >= 0) ev(EV_ABS, ABS_MT_POSITION_Y, y);
    ev(EV_SYN, SYN_REPORT, 0);
}
static void up(int slot) {
    ev(EV_ABS, ABS_MT_SLOT, slot);
    ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
    ev(EV_SYN, SYN_REPORT, 0);
}
static void expect(const char *what, const char *want) {
    char got[200] = "";
    input_read();
    while (evq_head != evq_tail) {
        event e = evq[evq_head];
        evq_head = (evq_head + 1) % EVQ;
        if (e.type == EV_TAP || e.type == EV_DOWN) sprintf(got + strlen(got), "%s%d ", e.type == EV_TAP ? "tap" : "down", e.x);
    }
    checks++;
    if (!strcmp(got, want)) return;
    bad++;
    printf("FAIL %s: %swanted %s\n", what, got, want);
}

int main(void) {
    int p[2];
    if (pipe(p)) return 1;
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    touchfd = p[0];
    fd_in = p[1];
    W = 1072;
    H = 1448;
    tx1 = 1071;
    ty1 = 1447;
    typing(1);
    down(0, 100, 900); up(0);
    expect("one finger", "down100 tap100 ");
    down(0, 200, 900); down(1, 300, 900); up(0); up(1);
    expect("the second lands before the first lifts", "down200 tap200 down300 tap300 ");
    down(0, 200, 900); down(1, 300, 900); up(1); up(0);
    expect("the second lifts first", "down200 tap200 down300 tap300 ");
    down(0, -1, -1); down(1, -1, -1); up(0); up(1);
    expect("the same keys again, without positions", "down200 tap200 down300 tap300 ");
    down(0, 100, 900); down(1, 200, 900); up(0); down(0, 300, 900); up(1); up(0);
    expect("three in a roll", "down100 tap100 down200 tap200 down300 tap300 ");
    typing(0);
    down(0, 100, 900); down(1, 300, 900); up(0); up(1);
    expect("elsewhere the first finger counts", "down100 tap100 ");
    down(0, 400, 900); up(0);
    expect("and the next tap", "down400 tap400 ");
    if (!bad) printf("typing: %d checks passed\n", checks);
    return bad != 0;
}
