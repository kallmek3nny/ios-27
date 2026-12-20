/* Host C11 unit tests for integration/oneos/native/ios27_evdev_map.h */
#include "../integration/oneos/native/ios27_evdev_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char lines[64][128];
    int count;
} log_buf_t;

static void capture_emit(void *ctx, const char *line) {
    log_buf_t *b = (log_buf_t *)ctx;
    if (b->count < 64) {
        snprintf(b->lines[b->count++], sizeof(b->lines[0]), "%s", line);
    }
}

static int checks = 0;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

int main(void) {
    log_buf_t log;
    memset(&log, 0, sizeof(log));
    ios27_evdev_state_t st;
    ios27_evdev_init(&st, 0, 1000, 0, 2000, capture_emit, &log);

    /* 1. Single-finger bottom edge Home swipe */
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_SLOT, 0, 100);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, 42, 100);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_X, 500, 100);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 1980, 100); /* y=0.99 -> bottom */
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 100);
    CHECK(log.count == 1, "single touch down emitted");
    CHECK(strcmp(log.lines[0], "touch down 0.500000 0.990000 bottom\n") == 0, "bottom edge detected");

    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 1000, 120);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 120);
    CHECK(log.count == 2, "single touch move emitted");
    CHECK(strcmp(log.lines[1], "touch move 0.500000 0.500000 bottom\n") == 0, "edge sticky during drag");

    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, -1, 140);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 140);
    CHECK(log.count == 3, "single touch up emitted");
    CHECK(strcmp(log.lines[2], "touch up 0.500000 0.500000 bottom\n") == 0, "single touch released");

    /* 2. 2-finger pinch (1 finger -> 2 fingers -> lift 1 -> lift both without stray tap) */
    memset(&log, 0, sizeof(log));
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_SLOT, 0, 200);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, 1, 200);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_X, 400, 200);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 1000, 200);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 200);

    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_SLOT, 1, 210);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, 2, 210);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_X, 600, 210);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 1000, 210);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 210);
    CHECK(log.count == 3, "pinch cleanly transitions 1-finger -> touch up -> touch2 down");
    CHECK(strcmp(log.lines[1], "touch up 0.400000 0.500000 none\n") == 0, "single finger released before pinch");
    CHECK(strcmp(log.lines[2], "touch2 down 0.400000 0.500000 0.600000 0.500000\n") == 0, "pinch down emitted");

    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_SLOT, 1, 220);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, -1, 220);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 220);
    CHECK(log.count == 4, "pinch up emitted when 2nd finger lifts");
    CHECK(strcmp(log.lines[3], "touch2 up 0.400000 0.500000 0.600000 0.500000\n") == 0, "pinch up coords");

    /* 3. Hardware keys + auto-repeat suppression + OneOS 3s VolUp+VolDown escape chord */
    memset(&log, 0, sizeof(log));
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_POWER, 1, 1000);
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_POWER, 2, 1050); /* repeat ignored */
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_POWER, 0, 1100);
    CHECK(log.count == 2, "power repeat ignored");
    CHECK(strcmp(log.lines[0], "button side down\n") == 0, "power -> side down");
    CHECK(strcmp(log.lines[1], "button side up\n") == 0, "power -> side up");

    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_VOLUMEUP, 1, 2000);
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_VOLUMEDOWN, 1, 2100);
    ios27_evdev_check_chord_tick(&st, 5099);
    CHECK(!st.return_requested, "2999ms hold does not fire return yet");
    /* Release early -> resets chord timer */
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_VOLUMEDOWN, 0, 5099);
    ios27_evdev_feed(&st, IOS27_EV_KEY, IOS27_KEY_VOLUMEDOWN, 1, 6000);
    ios27_evdev_check_chord_tick(&st, 8900);
    CHECK(!st.return_requested, "restarted chord must hold full 3000ms");
    ios27_evdev_check_chord_tick(&st, 9000);
    CHECK(st.return_requested, "VolUp+VolDown held 3000ms triggers OneOS return");

    /* 4. 240 Hz touch-move coalescing (8ms cap) + final-position flush on release */
    memset(&log, 0, sizeof(log));
    ios27_evdev_init(&st, 0, 1000, 0, 2000, capture_emit, &log);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_SLOT, 0, 1000);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, 7, 1000);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_X, 500, 1000);
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 1000, 1000);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 1000);
    /* 4 ms later (< 8ms): coalesced, not emitted yet */
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 900, 1004);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 1004);
    CHECK(log.count == 1, "4ms move coalesced");
    /* 8 ms after down: emitted */
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 800, 1008);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 1008);
    CHECK(log.count == 2, "8ms move emitted");
    CHECK(strcmp(log.lines[1], "touch move 0.500000 0.400000 none\n") == 0, "coalesced move has latest y");
    /* 3 ms later move coalesced, then immediate up flushes the latest position */
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_POSITION_Y, 600, 1011);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 1011);
    CHECK(log.count == 2, "3ms move coalesced before release");
    ios27_evdev_feed(&st, IOS27_EV_ABS, IOS27_ABS_MT_TRACKING_ID, -1, 1012);
    ios27_evdev_feed(&st, IOS27_EV_SYN, IOS27_SYN_REPORT, 0, 1012);
    CHECK(log.count == 3, "touch up emitted immediately");
    CHECK(strcmp(log.lines[2], "touch up 0.500000 0.300000 none\n") == 0, "touch up carries latest coalesced position");

    printf("test_oneos_evdev: %d assertions passed\n", checks);
    return 0;
}
