// Standalone iOS 27 ARM64 guest probe verifying that a benign ENOENT on a
// returned workqueue kevent change (e.g. closing an fd while its DISPATCH_EV_DIRECT
// workqueue event is being serviced) does NOT permanently poison the process's
// KEVENT_FLAG_WORKQ queue or break subsequent kevent_qos / libdispatch workloops.

#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <unistd.h>

#ifndef KEVENT_FLAG_IMMEDIATE
#define KEVENT_FLAG_IMMEDIATE 0x000001
#endif
#ifndef KEVENT_FLAG_WORKQ
#define KEVENT_FLAG_WORKQ 0x000020
#endif

struct my_kevent_qos_s {
    uint64_t ident;
    int16_t  filter;
    uint16_t flags;
    int32_t  qos;
    uint64_t udata;
    uint32_t fflags;
    uint32_t xflags;
    int64_t  data;
    uint64_t ext[4];
};
extern int kevent_qos(int kq, const struct my_kevent_qos_s *changelist, int nchanges,
                      struct my_kevent_qos_s *eventlist, int nevents,
                      void *data_out, size_t *data_available, unsigned int flags);

static int g_rfd1 = -1, g_rfd2 = -1, g_rfd3 = -1;
static dispatch_semaphore_t g_sem1 = NULL, g_sem2 = NULL, g_sem3 = NULL;
static volatile int g_closed1 = 0;

static void on_first(void *ctx) {
    (void)ctx;
    if (__sync_bool_compare_and_swap(&g_closed1, 0, 1)) {
        char buf[16];
        (void)read(g_rfd1, buf, sizeof(buf));
        // Close g_rfd1 WITHOUT cancelling the source first so libkqueue deletes its
        // knote before the workqueue worker returns its EV_ENABLE change (-ENOENT).
        close(g_rfd1);
        dispatch_semaphore_signal(g_sem1);
    }
}

static void on_second(void *ctx) {
    (void)ctx;
    char buf[16];
    (void)read(g_rfd2, buf, sizeof(buf));
    dispatch_semaphore_signal(g_sem2);
}

static void on_third(void *ctx) {
    (void)ctx;
    char buf[16];
    (void)read(g_rfd3, buf, sizeof(buf));
    dispatch_semaphore_signal(g_sem3);
}

int main(void) {
    int p1[2], p2[2], p3[2];
    if (pipe(p1) != 0 || pipe(p2) != 0 || pipe(p3) != 0)
        return 1;
    g_rfd1 = p1[0];
    g_rfd2 = p2[0];
    g_rfd3 = p3[0];

    dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    g_sem1 = dispatch_semaphore_create(0);
    g_sem2 = dispatch_semaphore_create(0);
    g_sem3 = dispatch_semaphore_create(0);

    dispatch_source_t s1 = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)g_rfd1, 0, q);
    dispatch_source_set_event_handler_f(s1, on_first);
    dispatch_resume(s1);

    char msg = 'A';
    if (write(p1[1], &msg, 1) != 1)
        return 1;
    if (dispatch_semaphore_wait(g_sem1, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) != 0) {
        fprintf(stderr, "FAIL: timed out waiting for s1\n");
        return 1;
    }
    usleep(150000);
    close(p1[1]);

    // 1. Directly probe KEVENT_FLAG_WORKQ: before the fix, returned() poisoned
    // global `failed = -ENOENT`, making this call fail with kr=-1 errno=ENOENT.
    struct my_kevent_qos_s chg, out;
    memset(&chg, 0, sizeof(chg));
    memset(&out, 0, sizeof(out));
    chg.ident = (uint64_t)g_rfd2;
    chg.filter = EVFILT_READ;
    chg.flags = EV_ADD | EV_ENABLE | EV_RECEIPT;
    int kr = kevent_qos(-1, &chg, 1, &out, 1, NULL, NULL, KEVENT_FLAG_WORKQ | KEVENT_FLAG_IMMEDIATE);
    if (kr != 1 || out.data != 0) {
        fprintf(stderr, "FAIL: kevent_qos(WORKQ add) kr=%d errno=%d out.data=%lld\n",
                kr, errno, (long long)out.data);
        return 1;
    }
    chg.flags = EV_DELETE | EV_RECEIPT;
    int kr2 = kevent_qos(-1, &chg, 1, &out, 1, NULL, NULL, KEVENT_FLAG_WORKQ | KEVENT_FLAG_IMMEDIATE);
    if (kr2 != 1 || out.data != 0) {
        fprintf(stderr, "FAIL: kevent_qos(WORKQ del) kr2=%d errno=%d out.data=%lld\n",
                kr2, errno, (long long)out.data);
        return 1;
    }
    printf("direct kevent_qos(WORKQ) healthy after returned ENOENT\n");

    // 2. Verify a fresh serial workloop source fires cleanly
    dispatch_queue_t sq = dispatch_queue_create("test.serial", DISPATCH_QUEUE_SERIAL);
    dispatch_source_t s2 = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)g_rfd2, 0, sq);
    dispatch_source_set_event_handler_f(s2, on_second);
    dispatch_resume(s2);
    if (write(p2[1], &msg, 1) != 1)
        return 1;
    if (dispatch_semaphore_wait(g_sem2, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) != 0) {
        fprintf(stderr, "FAIL: timed out waiting for s2 (serial)\n");
        return 1;
    }
    dispatch_source_cancel(s2);
    printf("serial workloop dispatch_source fired cleanly\n");

    // 3. Verify a fresh global-queue workq source also fires cleanly
    dispatch_source_t s3 = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)g_rfd3, 0, q);
    dispatch_source_set_event_handler_f(s3, on_third);
    dispatch_resume(s3);
    if (write(p3[1], &msg, 1) != 1)
        return 1;
    if (dispatch_semaphore_wait(g_sem3, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) != 0) {
        fprintf(stderr, "FAIL: timed out waiting for s3 (global)\n");
        return 1;
    }
    dispatch_source_cancel(s3);
    printf("global workq dispatch_source fired cleanly\n");

    close(p2[0]); close(p2[1]);
    close(p3[0]); close(p3[1]);
    printf("DARWIN_KEVENT_WORKQ_ENOENT_OK\n");
    return 0;
}
