/* Hardware /dev/input/event* -> iOS 27 simhid.sock bridge for OneOS fullscreen mode.
 *
 * Opens touchscreen and volume/power key evdev nodes read-only (never grabs
 * keys so OneOS's own host-side return chord watcher also sees them), translates
 * Type-B multitouch + hardware keys via ios27_evdev_map.h, and writes the
 * OneOS return request file if Volume Up + Volume Down are held for 3 seconds.
 */
#include "ios27_evdev_map.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVDEV_FDS 16

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

typedef struct {
    const char *sock_path;
    int fd;
} simhid_conn_t;

static void simhid_close(simhid_conn_t *c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

static bool simhid_ensure(simhid_conn_t *c) {
    if (c->fd >= 0) return true;
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(c->sock_path) >= sizeof(addr.sun_path)) {
        close(s);
        return false;
    }
    strcpy(addr.sun_path, c->sock_path);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(s);
        return false;
    }
    c->fd = s;
    return true;
}

static void simhid_emit(void *ctx, const char *line) {
    simhid_conn_t *c = (simhid_conn_t *)ctx;
    if (!simhid_ensure(c)) return;
    size_t len = strlen(line);
    ssize_t w = send(c->fd, line, len, MSG_NOSIGNAL);
    if (w != (ssize_t)len) {
        simhid_close(c);
        if (simhid_ensure(c)) {
            (void)send(c->fd, line, len, MSG_NOSIGNAL);
        }
    }
}

static bool test_bit(const uint8_t *bits, unsigned int bit) {
    return (bits[bit / 8] & (1U << (bit % 8))) != 0;
}

static void write_return_file(const char *path) {
    if (!path || !*path) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        const char msg[] = "ios27-evdev-hid volup+voldown\n";
        (void)write(fd, msg, sizeof(msg) - 1);
        close(fd);
    }
}

int main(int argc, char **argv) {
    const char *simhid_path = NULL;
    const char *return_file = NULL;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--simhid") == 0) simhid_path = argv[++i];
        else if (strcmp(argv[i], "--return-file") == 0) return_file = argv[++i];
    }
    if (!simhid_path) {
        fprintf(stderr, "usage: %s --simhid <simhid.sock> [--return-file <path>]\n", argv[0]);
        return 2;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    struct pollfd pfds[MAX_EVDEV_FDS];
    int nfds = 0;
    int32_t min_x = 0, max_x = 1206, min_y = 0, max_y = 2622;

    DIR *dir = opendir("/dev/input");
    if (!dir) {
        perror("opendir(/dev/input)");
        return 1;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && nfds < MAX_EVDEV_FDS) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        uint8_t ev_bits[(EV_MAX + 8) / 8] = {0};
        uint8_t abs_bits[(ABS_MAX + 8) / 8] = {0};
        uint8_t key_bits[(KEY_MAX + 8) / 8] = {0};
        (void)ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits);
        bool has_mt = false, has_keys = false;
        if (test_bit(ev_bits, EV_ABS)) {
            (void)ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);
            if (test_bit(abs_bits, ABS_MT_POSITION_X) && test_bit(abs_bits, ABS_MT_POSITION_Y)) {
                struct input_absinfo ax, ay;
                if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 &&
                    ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0 &&
                    ax.maximum > ax.minimum && ay.maximum > ay.minimum) {
                    min_x = ax.minimum; max_x = ax.maximum;
                    min_y = ay.minimum; max_y = ay.maximum;
                    has_mt = true;
                }
            }
        }
        if (test_bit(ev_bits, EV_KEY)) {
            (void)ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits);
            if (test_bit(key_bits, KEY_VOLUMEUP) || test_bit(key_bits, KEY_VOLUMEDOWN) ||
                test_bit(key_bits, KEY_POWER)) {
                has_keys = true;
            }
        }
        if (has_mt || has_keys) {
            pfds[nfds].fd = fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
            fprintf(stderr, "ios27-evdev-hid: watching %s (mt=%d keys=%d)\n", path, (int)has_mt, (int)has_keys);
        } else {
            close(fd);
        }
    }
    closedir(dir);

    simhid_conn_t conn = { .sock_path = simhid_path, .fd = -1 };
    ios27_evdev_state_t st;
    ios27_evdev_init(&st, min_x, max_x, min_y, max_y, simhid_emit, &conn);

    while (!g_stop) {
        int rc = poll(pfds, (nfds_t)nfds, 250);
        uint64_t now = monotonic_ms();
        if (rc > 0) {
            for (int i = 0; i < nfds; i++) {
                if (!(pfds[i].revents & POLLIN)) continue;
                struct input_event evs[32];
                ssize_t n = read(pfds[i].fd, evs, sizeof(evs));
                if (n <= 0) continue;
                size_t count = (size_t)n / sizeof(evs[0]);
                for (size_t k = 0; k < count; k++) {
                    ios27_evdev_feed(&st, evs[k].type, evs[k].code, evs[k].value, now);
                }
            }
        }
        ios27_evdev_check_chord_tick(&st, now);
        if (st.return_requested) {
            fprintf(stderr, "ios27-evdev-hid: VolUp+VolDown held 3s -> requesting OneOS return\n");
            write_return_file(return_file);
            break;
        }
    }

    simhid_close(&conn);
    for (int i = 0; i < nfds; i++) close(pfds[i].fd);
    return 0;
}
