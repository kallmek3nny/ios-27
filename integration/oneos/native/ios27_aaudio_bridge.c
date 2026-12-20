/* Standalone ARM64 AAudio server for iOS 27 inside OneOS (zero zygote/Java dependency).
 *
 * Listens on an AF_UNIX SOCK_STREAM socket (X86SIM_AUDIO_SOCKET), accepts streams from
 * ios27-audio.dylib speaking the 16-byte "x86A" header + float32 PCM protocol, and plays
 * directly into Android's host audioserver via dlopen("libaaudio.so").
 *
 * Usage:
 *   ios27-aaudio-bridge --socket /path/to/audio-oneos.sock [--max-streams 8]
 */
#include "ios27_audio_proto.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Minimal AAudio ABI definitions (Android API 28+, stable NDK C ABI). */
typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
typedef struct AAudioStreamStruct AAudioStream;
typedef int32_t aaudio_result_t;

enum {
    AAUDIO_OK = 0,
    AAUDIO_DIRECTION_OUTPUT = 0,
    AAUDIO_FORMAT_PCM_FLOAT = 2,
    AAUDIO_SHARING_MODE_SHARED = 1,
    AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12,
    AAUDIO_USAGE_MEDIA = 1,
};

typedef struct {
    void *lib;
    aaudio_result_t (*create_builder)(AAudioStreamBuilder **);
    aaudio_result_t (*delete_builder)(AAudioStreamBuilder *);
    void (*set_direction)(AAudioStreamBuilder *, int32_t);
    void (*set_sample_rate)(AAudioStreamBuilder *, int32_t);
    void (*set_channel_count)(AAudioStreamBuilder *, int32_t);
    void (*set_format)(AAudioStreamBuilder *, int32_t);
    void (*set_sharing_mode)(AAudioStreamBuilder *, int32_t);
    void (*set_perf_mode)(AAudioStreamBuilder *, int32_t);
    void (*set_usage)(AAudioStreamBuilder *, int32_t);
    aaudio_result_t (*open_stream)(AAudioStreamBuilder *, AAudioStream **);
    aaudio_result_t (*request_start)(AAudioStream *);
    aaudio_result_t (*request_stop)(AAudioStream *);
    aaudio_result_t (*write_frames)(AAudioStream *, const void *, int32_t, int64_t);
    aaudio_result_t (*close_stream)(AAudioStream *);
} aaudio_api_t;

static aaudio_api_t g_aa;
static volatile sig_atomic_t g_stop = 0;
static pthread_mutex_t g_active_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_active_streams = 0;
static int g_max_streams = 8;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool load_aaudio(void) {
    g_aa.lib = dlopen("libaaudio.so", RTLD_NOW);
    if (!g_aa.lib) {
        fprintf(stderr, "ios27-aaudio-bridge: dlopen(libaaudio.so) failed: %s\n", dlerror());
        return false;
    }
    *(void **)&g_aa.create_builder = dlsym(g_aa.lib, "AAudio_createStreamBuilder");
    *(void **)&g_aa.delete_builder = dlsym(g_aa.lib, "AAudioStreamBuilder_delete");
    *(void **)&g_aa.set_direction = dlsym(g_aa.lib, "AAudioStreamBuilder_setDirection");
    *(void **)&g_aa.set_sample_rate = dlsym(g_aa.lib, "AAudioStreamBuilder_setSampleRate");
    *(void **)&g_aa.set_channel_count = dlsym(g_aa.lib, "AAudioStreamBuilder_setChannelCount");
    *(void **)&g_aa.set_format = dlsym(g_aa.lib, "AAudioStreamBuilder_setFormat");
    *(void **)&g_aa.set_sharing_mode = dlsym(g_aa.lib, "AAudioStreamBuilder_setSharingMode");
    *(void **)&g_aa.set_perf_mode = dlsym(g_aa.lib, "AAudioStreamBuilder_setPerformanceMode");
    *(void **)&g_aa.set_usage = dlsym(g_aa.lib, "AAudioStreamBuilder_setUsage");
    *(void **)&g_aa.open_stream = dlsym(g_aa.lib, "AAudioStreamBuilder_openStream");
    *(void **)&g_aa.request_start = dlsym(g_aa.lib, "AAudioStream_requestStart");
    *(void **)&g_aa.request_stop = dlsym(g_aa.lib, "AAudioStream_requestStop");
    *(void **)&g_aa.write_frames = dlsym(g_aa.lib, "AAudioStream_write");
    *(void **)&g_aa.close_stream = dlsym(g_aa.lib, "AAudioStream_close");
    if (!g_aa.create_builder || !g_aa.delete_builder || !g_aa.open_stream ||
        !g_aa.request_start || !g_aa.write_frames || !g_aa.close_stream) {
        fprintf(stderr, "ios27-aaudio-bridge: missing required libaaudio.so symbols\n");
        return false;
    }
    return true;
}

static bool read_exact(int fd, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len && !g_stop) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += (size_t)n;
    }
    return got == len;
}

static void *stream_worker(void *arg) {
    int cfd = (int)(intptr_t)arg;
    AAudioStreamBuilder *builder = NULL;
    AAudioStream *stream = NULL;
    uint64_t total_frames = 0;

    struct timeval tv = { 5, 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint8_t raw_hdr[IOS27_AUDIO_HEADER_BYTES];
    ios27_audio_header_t hdr;
    if (!read_exact(cfd, raw_hdr, sizeof(raw_hdr)) || !ios27_audio_parse_header(raw_hdr, &hdr)) {
        fprintf(stderr, "ios27-aaudio-bridge: rejected invalid audio stream header\n");
        goto done;
    }

    if (g_aa.create_builder(&builder) != AAUDIO_OK || !builder) {
        fprintf(stderr, "ios27-aaudio-bridge: AAudio_createStreamBuilder failed\n");
        goto done;
    }
    if (g_aa.set_direction) g_aa.set_direction(builder, AAUDIO_DIRECTION_OUTPUT);
    if (g_aa.set_sample_rate) g_aa.set_sample_rate(builder, (int32_t)hdr.sample_rate);
    if (g_aa.set_channel_count) g_aa.set_channel_count(builder, (int32_t)hdr.channels);
    if (g_aa.set_format) g_aa.set_format(builder, AAUDIO_FORMAT_PCM_FLOAT);
    if (g_aa.set_sharing_mode) g_aa.set_sharing_mode(builder, AAUDIO_SHARING_MODE_SHARED);
    if (g_aa.set_perf_mode) g_aa.set_perf_mode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    if (g_aa.set_usage) g_aa.set_usage(builder, AAUDIO_USAGE_MEDIA);

    aaudio_result_t rc = g_aa.open_stream(builder, &stream);
    g_aa.delete_builder(builder);
    builder = NULL;
    if (rc != AAUDIO_OK || !stream) {
        fprintf(stderr, "ios27-aaudio-bridge: AAudioStreamBuilder_openStream failed (%d)\n", rc);
        goto done;
    }

    rc = g_aa.request_start(stream);
    if (rc != AAUDIO_OK) {
        fprintf(stderr, "ios27-aaudio-bridge: AAudioStream_requestStart failed (%d)\n", rc);
        goto done;
    }
    fprintf(stderr, "ios27-aaudio-bridge: playing %u Hz %u ch stream\n", hdr.sample_rate, hdr.channels);

    const size_t frame_bytes = (size_t)hdr.channels * sizeof(float);
    uint8_t buf[8192];
    size_t pending = 0;
    while (!g_stop) {
        ssize_t n = read(cfd, buf + pending, sizeof(buf) - pending);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) break;
        pending += (size_t)n;
        size_t frames = pending / frame_bytes;
        if (frames == 0) continue;

        float *pcm = (float *)buf;
        ios27_audio_sanitize_pcm(pcm, frames * hdr.channels);

        size_t sent = 0;
        while (sent < frames && !g_stop) {
            aaudio_result_t w = g_aa.write_frames(
                stream, pcm + sent * hdr.channels, (int32_t)(frames - sent), 500000000LL /* 500ms */);
            if (w < 0) {
                fprintf(stderr, "ios27-aaudio-bridge: AAudioStream_write error %d\n", w);
                goto stop_stream;
            }
            sent += (size_t)w;
            total_frames += (uint64_t)w;
        }
        size_t consumed = frames * frame_bytes;
        size_t rem = pending - consumed;
        if (rem > 0) memmove(buf, buf + consumed, rem);
        pending = rem;
    }

stop_stream:
    if (g_aa.request_stop) g_aa.request_stop(stream);
    fprintf(stderr, "ios27-aaudio-bridge: stream ended frames=%llu rate=%u ch=%u\n",
            (unsigned long long)total_frames, hdr.sample_rate, hdr.channels);

done:
    if (stream) g_aa.close_stream(stream);
    if (builder) g_aa.delete_builder(builder);
    close(cfd);
    pthread_mutex_lock(&g_active_mu);
    g_active_streams--;
    pthread_mutex_unlock(&g_active_mu);
    return NULL;
}

int main(int argc, char **argv) {
    const char *sock_path = NULL;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--socket") == 0) sock_path = argv[++i];
        else if (strcmp(argv[i], "--max-streams") == 0) {
            int v = atoi(argv[++i]);
            if (v >= 1 && v <= 32) g_max_streams = v;
        }
    }
    if (!sock_path || !*sock_path) {
        fprintf(stderr, "usage: %s --socket <audio.sock> [--max-streams N]\n", argv[0]);
        return 2;
    }
    if (strlen(sock_path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        fprintf(stderr, "ios27-aaudio-bridge: socket path too long\n");
        return 2;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    if (!load_aaudio()) return 1;

    unlink(sock_path);
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, sock_path);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(lfd);
        return 1;
    }
    chmod(sock_path, 0600);
    if (listen(lfd, 8) != 0) {
        perror("listen");
        close(lfd);
        unlink(sock_path);
        return 1;
    }

    fprintf(stderr, "ios27-aaudio-bridge: listening on %s (max_streams=%d)\n", sock_path, g_max_streams);
    struct pollfd pfd = { .fd = lfd, .events = POLLIN };
    while (!g_stop) {
        int rc = poll(&pfd, 1, 250);
        if (rc <= 0) continue;
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) continue;

        /* Same-UID peer check (root or host app UID only). */
        struct ucred cred;
        socklen_t clen = sizeof(cred);
        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0) {
            uid_t my_uid = getuid();
            if (cred.uid != my_uid && my_uid != 0) {
                close(cfd);
                continue;
            }
        }

        pthread_mutex_lock(&g_active_mu);
        if (g_active_streams >= g_max_streams) {
            pthread_mutex_unlock(&g_active_mu);
            close(cfd);
            continue;
        }
        g_active_streams++;
        pthread_mutex_unlock(&g_active_mu);

        pthread_t th;
        if (pthread_create(&th, NULL, stream_worker, (void *)(intptr_t)cfd) == 0) {
            pthread_detach(th);
        } else {
            close(cfd);
            pthread_mutex_lock(&g_active_mu);
            g_active_streams--;
            pthread_mutex_unlock(&g_active_mu);
        }
    }

    close(lfd);
    unlink(sock_path);
    fprintf(stderr, "ios27-aaudio-bridge: stopped cleanly\n");
    return 0;
}
