/* Pure C11 Linux evdev Type-B multitouch & hardware key -> iOS SimulatorHID
 * translator with OneOS's Volume Up + Volume Down 3-second return chord.
 *
 * Kept free of OS-specific headers so host unit tests run cleanly everywhere
 * while ios27_evdev_hid.c feeds real /dev/input/event* packets on Android.
 */
#ifndef IOS27_EVDEV_MAP_H
#define IOS27_EVDEV_MAP_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Standard Linux input-event-codes.h constants */
#define IOS27_EV_SYN            0x00
#define IOS27_EV_KEY            0x01
#define IOS27_EV_ABS            0x03
#define IOS27_SYN_REPORT        0x00

#define IOS27_KEY_VOLUMEDOWN    114
#define IOS27_KEY_VOLUMEUP      115
#define IOS27_KEY_POWER         116

#define IOS27_ABS_MT_SLOT       0x2f
#define IOS27_ABS_MT_POSITION_X 0x35
#define IOS27_ABS_MT_POSITION_Y 0x36
#define IOS27_ABS_MT_TRACKING_ID 0x39

#define IOS27_MAX_SLOTS         10
#define IOS27_RETURN_HOLD_MS    3000ULL
/* Coalesce 240 Hz touchscreens to 120 Hz (8 ms) so backboardd/darlingserver are not
 * flooded with 4x redundant touch-move Mach IPCs during drags; down/up stay instant. */
#define IOS27_MOVE_MIN_MS       8ULL
#define IOS27_MOVE_EPSILON      0.0004f

typedef void (*ios27_simhid_emit_fn)(void *ctx, const char *line);

typedef struct {
    bool active;
    int32_t tracking_id;
    int32_t raw_x;
    int32_t raw_y;
} ios27_mt_slot_t;

typedef struct {
    int32_t min_x, max_x;
    int32_t min_y, max_y;
    int current_slot;
    ios27_mt_slot_t slots[IOS27_MAX_SLOTS];

    /* Wire state currently delivered to simhid.sock */
    bool wire_pressed;
    bool wire_paired;
    float wire_x1, wire_y1;
    float wire_x2, wire_y2;
    const char *wire_edge;
    uint64_t last_move_ms;
    bool pending_move;
    float pend_x1, pend_y1;
    float pend_x2, pend_y2;

    /* Hardware key chord state (VolUp + VolDown held >= 3000 ms -> OneOS return) */
    bool vol_up_down;
    bool vol_down_down;
    bool chord_armed;
    uint64_t chord_start_ms;
    bool return_requested;

    ios27_simhid_emit_fn emit;
    void *emit_ctx;
} ios27_evdev_state_t;

static inline void ios27_evdev_init(ios27_evdev_state_t *st,
                                    int32_t min_x, int32_t max_x,
                                    int32_t min_y, int32_t max_y,
                                    ios27_simhid_emit_fn emit, void *ctx) {
    memset(st, 0, sizeof(*st));
    st->min_x = min_x;
    st->max_x = (max_x > min_x) ? max_x : (min_x + 1);
    st->min_y = min_y;
    st->max_y = (max_y > min_y) ? max_y : (min_y + 1);
    st->wire_edge = "none";
    st->emit = emit;
    st->emit_ctx = ctx;
}

static inline float ios27_evdev_norm(int32_t val, int32_t lo, int32_t hi) {
    float span = (float)(hi - lo);
    if (span <= 0.0f) return 0.0f;
    float n = (float)(val - lo) / span;
    if (n < 0.0f) return 0.0f;
    if (n > 1.0f) return 1.0f;
    return n;
}

static inline const char *ios27_evdev_classify_edge(float x, float y) {
    if (y > 0.955f) return "bottom";
    if (y < 0.045f) return "top";
    if (x < 0.035f) return "left";
    if (x > 0.965f) return "right";
    return "none";
}

static inline void ios27_evdev_emit_line(ios27_evdev_state_t *st, const char *line) {
    if (st->emit && line) st->emit(st->emit_ctx, line);
}

static inline void ios27_evdev_check_chord_tick(ios27_evdev_state_t *st, uint64_t now_ms) {
    if (st->vol_up_down && st->vol_down_down) {
        if (!st->chord_armed) {
            st->chord_armed = true;
            st->chord_start_ms = now_ms;
        } else if (!st->return_requested && now_ms >= st->chord_start_ms &&
                   (now_ms - st->chord_start_ms) >= IOS27_RETURN_HOLD_MS) {
            st->return_requested = true;
        }
    } else {
        st->chord_armed = false;
    }
}

static inline float ios27_evdev_absf(float v) {
    return v < 0.0f ? -v : v;
}

static inline void ios27_evdev_flush_touch(ios27_evdev_state_t *st, uint64_t now_ms) {
    int active_idx[2] = { -1, -1 };
    int count = 0;
    for (int i = 0; i < IOS27_MAX_SLOTS && count < 2; i++) {
        if (st->slots[i].active) {
            active_idx[count++] = i;
        }
    }

    char line[128];
    if (count == 0) {
        if (st->wire_pressed) {
            if (st->pending_move) {
                st->wire_x1 = st->pend_x1;
                st->wire_y1 = st->pend_y1;
                st->wire_x2 = st->pend_x2;
                st->wire_y2 = st->pend_y2;
                st->pending_move = false;
            }
            if (st->wire_paired) {
                snprintf(line, sizeof(line), "touch2 up %.6f %.6f %.6f %.6f\n",
                         st->wire_x1, st->wire_y1, st->wire_x2, st->wire_y2);
            } else {
                snprintf(line, sizeof(line), "touch up %.6f %.6f %s\n",
                         st->wire_x1, st->wire_y1, st->wire_edge);
            }
            ios27_evdev_emit_line(st, line);
            st->wire_pressed = false;
            st->wire_paired = false;
        }
        return;
    }

    if (count == 1) {
        float x1 = ios27_evdev_norm(st->slots[active_idx[0]].raw_x, st->min_x, st->max_x);
        float y1 = ios27_evdev_norm(st->slots[active_idx[0]].raw_y, st->min_y, st->max_y);
        if (st->wire_pressed && st->wire_paired) {
            /* End 2-finger pinch cleanly; do not synthesize a stray tap from the remaining finger. */
            if (st->pending_move) {
                st->wire_x1 = st->pend_x1;
                st->wire_y1 = st->pend_y1;
                st->wire_x2 = st->pend_x2;
                st->wire_y2 = st->pend_y2;
                st->pending_move = false;
            }
            snprintf(line, sizeof(line), "touch2 up %.6f %.6f %.6f %.6f\n",
                     st->wire_x1, st->wire_y1, st->wire_x2, st->wire_y2);
            ios27_evdev_emit_line(st, line);
            st->wire_pressed = false;
            st->wire_paired = false;
            return;
        }
        if (!st->wire_pressed) {
            st->wire_edge = ios27_evdev_classify_edge(x1, y1);
            st->wire_pressed = true;
            st->wire_paired = false;
            st->wire_x1 = x1;
            st->wire_y1 = y1;
            st->last_move_ms = now_ms;
            st->pending_move = false;
            snprintf(line, sizeof(line), "touch down %.6f %.6f %s\n", x1, y1, st->wire_edge);
            ios27_evdev_emit_line(st, line);
        } else {
            float delta = ios27_evdev_absf(x1 - st->wire_x1) + ios27_evdev_absf(y1 - st->wire_y1);
            if (delta < IOS27_MOVE_EPSILON) return;
            if (now_ms >= st->last_move_ms && (now_ms - st->last_move_ms) < IOS27_MOVE_MIN_MS) {
                st->pend_x1 = x1;
                st->pend_y1 = y1;
                st->pending_move = true;
                return;
            }
            st->wire_x1 = x1;
            st->wire_y1 = y1;
            st->last_move_ms = now_ms;
            st->pending_move = false;
            snprintf(line, sizeof(line), "touch move %.6f %.6f %s\n", x1, y1, st->wire_edge);
            ios27_evdev_emit_line(st, line);
        }
        return;
    }

    /* count >= 2: 2-finger pinch */
    float x1 = ios27_evdev_norm(st->slots[active_idx[0]].raw_x, st->min_x, st->max_x);
    float y1 = ios27_evdev_norm(st->slots[active_idx[0]].raw_y, st->min_y, st->max_y);
    float x2 = ios27_evdev_norm(st->slots[active_idx[1]].raw_x, st->min_x, st->max_x);
    float y2 = ios27_evdev_norm(st->slots[active_idx[1]].raw_y, st->min_y, st->max_y);
    if (st->wire_pressed && !st->wire_paired) {
        /* Release single touch before starting paired pinch */
        snprintf(line, sizeof(line), "touch up %.6f %.6f %s\n",
                 st->wire_x1, st->wire_y1, st->wire_edge);
        ios27_evdev_emit_line(st, line);
        st->wire_pressed = false;
        st->pending_move = false;
    }
    if (!st->wire_pressed) {
        st->wire_x1 = x1; st->wire_y1 = y1;
        st->wire_x2 = x2; st->wire_y2 = y2;
        st->wire_pressed = true;
        st->wire_paired = true;
        st->last_move_ms = now_ms;
        st->pending_move = false;
        snprintf(line, sizeof(line), "touch2 down %.6f %.6f %.6f %.6f\n", x1, y1, x2, y2);
        ios27_evdev_emit_line(st, line);
    } else {
        float delta = ios27_evdev_absf(x1 - st->wire_x1) + ios27_evdev_absf(y1 - st->wire_y1)
                    + ios27_evdev_absf(x2 - st->wire_x2) + ios27_evdev_absf(y2 - st->wire_y2);
        if (delta < IOS27_MOVE_EPSILON) return;
        if (now_ms >= st->last_move_ms && (now_ms - st->last_move_ms) < IOS27_MOVE_MIN_MS) {
            st->pend_x1 = x1; st->pend_y1 = y1;
            st->pend_x2 = x2; st->pend_y2 = y2;
            st->pending_move = true;
            return;
        }
        st->wire_x1 = x1; st->wire_y1 = y1;
        st->wire_x2 = x2; st->wire_y2 = y2;
        st->last_move_ms = now_ms;
        st->pending_move = false;
        snprintf(line, sizeof(line), "touch2 move %.6f %.6f %.6f %.6f\n", x1, y1, x2, y2);
        ios27_evdev_emit_line(st, line);
    }
}

static inline void ios27_evdev_feed(ios27_evdev_state_t *st,
                                    uint16_t type, uint16_t code, int32_t value,
                                    uint64_t now_ms) {
    if (type == IOS27_EV_ABS) {
        if (code == IOS27_ABS_MT_SLOT) {
            if (value >= 0 && value < IOS27_MAX_SLOTS) st->current_slot = value;
            return;
        }
        ios27_mt_slot_t *s = &st->slots[st->current_slot];
        if (code == IOS27_ABS_MT_TRACKING_ID) {
            s->tracking_id = value;
            s->active = (value >= 0);
        } else if (code == IOS27_ABS_MT_POSITION_X) {
            s->raw_x = value;
        } else if (code == IOS27_ABS_MT_POSITION_Y) {
            s->raw_y = value;
        }
    } else if (type == IOS27_EV_KEY) {
        if (value == 2) return; /* ignore Linux auto-repeat */
        bool down = (value != 0);
        if (code == IOS27_KEY_VOLUMEUP) {
            st->vol_up_down = down;
            ios27_evdev_check_chord_tick(st, now_ms);
            ios27_evdev_emit_line(st, down ? "button volup down\n" : "button volup up\n");
        } else if (code == IOS27_KEY_VOLUMEDOWN) {
            st->vol_down_down = down;
            ios27_evdev_check_chord_tick(st, now_ms);
            ios27_evdev_emit_line(st, down ? "button voldown down\n" : "button voldown up\n");
        } else if (code == IOS27_KEY_POWER) {
            ios27_evdev_emit_line(st, down ? "button side down\n" : "button side up\n");
        }
    } else if (type == IOS27_EV_SYN && code == IOS27_SYN_REPORT) {
        ios27_evdev_flush_touch(st, now_ms);
        ios27_evdev_check_chord_tick(st, now_ms);
    }
}

#endif /* IOS27_EVDEV_MAP_H */
