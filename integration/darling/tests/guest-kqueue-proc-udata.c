// Standalone iOS 27 ARM64 guest probe verifying EVFILT_PROC with EV_UDATA_SPECIFIC.
// Mirrors launchd_sim's two concurrent EV_UDATA_SPECIFIC proc sources on the same child PID:
//   1. udata=0x1111 watching NOTE_EXIT | NOTE_EXITSTATUS (job exit monitor)
//   2. udata=0x2222 watching NOTE_EXEC (pid-domain exec monitor, cancelled after exec)
// Without EV_UDATA_SPECIFIC support for EVFILT_PROC in libkqueue, adding/deleting source #2
// clobbers and deletes source #1, causing launchd_sim to miss NOTE_EXIT and leak zombies.

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static int fail(const char *msg) {
    fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", msg, errno, strerror(errno));
    return 1;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--exec-child") == 0) {
        int rfd = atoi(argv[2]);
        char c = 0;
        // Wait for parent to either close/write pipe or SIGKILL us
        (void)read(rfd, &c, 1);
        _exit(42);
    }

    int p_go[2];
    int p_hold[2];
    if (pipe(p_go) != 0 || pipe(p_hold) != 0)
        return fail("pipe");

    pid_t pid = fork();
    if (pid < 0)
        return fail("fork");

    if (pid == 0) {
        close(p_go[1]);
        close(p_hold[1]);
        char c = 0;
        (void)read(p_go[0], &c, 1);
        close(p_go[0]);
        char fd_buf[16];
        snprintf(fd_buf, sizeof(fd_buf), "%d", p_hold[0]);
        char *child_argv[] = { argv[0], "--exec-child", fd_buf, NULL };
        execv(argv[0], child_argv);
        _exit(99);
    }

    close(p_go[0]);
    close(p_hold[0]);

    int kq = kqueue();
    if (kq < 0)
        return fail("kqueue");

    const uint64_t UDATA_EXIT = 0x1111ULL;
    const uint64_t UDATA_EXEC = 0x2222ULL;

    struct kevent64_s chg[2];
    memset(chg, 0, sizeof(chg));

    // Source #1: NOTE_EXIT | NOTE_EXITSTATUS with EV_UDATA_SPECIFIC
    chg[0].ident = (uint64_t)pid;
    chg[0].filter = EVFILT_PROC;
    chg[0].flags = EV_ADD | EV_ENABLE | EV_CLEAR | EV_DISPATCH | EV_UDATA_SPECIFIC;
    chg[0].fflags = NOTE_EXIT | NOTE_EXITSTATUS;
    chg[0].udata = UDATA_EXIT;

    // Source #2: NOTE_EXEC with EV_UDATA_SPECIFIC on the SAME PID
    chg[1].ident = (uint64_t)pid;
    chg[1].filter = EVFILT_PROC;
    chg[1].flags = EV_ADD | EV_ENABLE | EV_CLEAR | EV_DISPATCH | EV_UDATA_SPECIFIC;
    chg[1].fflags = NOTE_EXEC;
    chg[1].udata = UDATA_EXEC;

    if (kevent64(kq, chg, 2, NULL, 0, 0, NULL) < 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return fail("kevent64 add two EV_UDATA_SPECIFIC EVFILT_PROC sources");
    }

    // Release child to execv()
    char go = 'G';
    if (write(p_go[1], &go, 1) != 1)
        return fail("write go");
    close(p_go[1]);

    // Expect NOTE_EXEC on UDATA_EXEC
    struct kevent64_s ev;
    memset(&ev, 0, sizeof(ev));
    struct timespec ts = { .tv_sec = 5, .tv_nsec = 0 };
    int n = kevent64(kq, NULL, 0, &ev, 1, 0, &ts);
    if (n <= 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return fail("timed out waiting for NOTE_EXEC");
    }
    if (ev.filter != EVFILT_PROC || ev.udata != UDATA_EXEC || !(ev.fflags & NOTE_EXEC)) {
        fprintf(stderr, "FAIL: unexpected exec event filter=%d udata=0x%llx fflags=0x%x\n",
                ev.filter, (unsigned long long)ev.udata, ev.fflags);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return 1;
    }
    printf("got NOTE_EXEC on udata=0x%llx pid=%d\n", (unsigned long long)ev.udata, (int)pid);

    // Delete Source #2 (UDATA_EXEC) — must NOT delete Source #1 (UDATA_EXIT)
    struct kevent64_s del;
    memset(&del, 0, sizeof(del));
    del.ident = (uint64_t)pid;
    del.filter = EVFILT_PROC;
    del.flags = EV_DELETE | EV_UDATA_SPECIFIC;
    del.udata = UDATA_EXEC;
    if (kevent64(kq, &del, 1, NULL, 0, 0, NULL) < 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return fail("kevent64 delete UDATA_EXEC");
    }

    // Now kill the exec'd child with SIGKILL (like runningboardd terminate_with_payload)
    if (kill(pid, SIGKILL) != 0)
        return fail("kill SIGKILL");
    close(p_hold[1]);

    // Expect NOTE_EXIT on UDATA_EXIT
    memset(&ev, 0, sizeof(ev));
    ts.tv_sec = 5;
    ts.tv_nsec = 0;
    n = kevent64(kq, NULL, 0, &ev, 1, 0, &ts);
    int status = 0;
    pid_t wp = waitpid(pid, &status, 0);
    if (n <= 0) {
        fprintf(stderr, "FAIL: missed NOTE_EXIT on UDATA_EXIT after deleting UDATA_EXEC (n=%d waitpid=%d status=0x%x)\n",
                n, (int)wp, status);
        return 1;
    }
    if (ev.filter != EVFILT_PROC || ev.udata != UDATA_EXIT || !(ev.fflags & NOTE_EXIT)) {
        fprintf(stderr, "FAIL: unexpected exit event filter=%d udata=0x%llx fflags=0x%x\n",
                ev.filter, (unsigned long long)ev.udata, ev.fflags);
        return 1;
    }
    printf("got NOTE_EXIT on udata=0x%llx pid=%d waitpid=%d sig=%d\n",
           (unsigned long long)ev.udata, (int)pid, (int)wp, WTERMSIG(status));

    // Also verify EVFILT_PROC on dead/reaped PID reports ESRCH via EV_RECEIPT (not EBADF)
    struct kevent64_s dead_chg, dead_ev;
    memset(&dead_chg, 0, sizeof(dead_chg));
    memset(&dead_ev, 0, sizeof(dead_ev));
    dead_chg.ident = (uint64_t)pid;
    dead_chg.filter = EVFILT_PROC;
    dead_chg.flags = EV_ADD | EV_ENABLE | EV_RECEIPT | EV_UDATA_SPECIFIC;
    dead_chg.fflags = NOTE_EXIT;
    dead_chg.udata = 0x3333ULL;
    n = kevent64(kq, &dead_chg, 1, &dead_ev, 1, 0, NULL);
    if (n != 1 || !(dead_ev.flags & EV_ERROR) || dead_ev.data != ESRCH) {
        fprintf(stderr, "FAIL: dead pid EVFILT_PROC expected EV_ERROR data=ESRCH(%d), got n=%d flags=0x%x data=%lld\n",
                ESRCH, n, dead_ev.flags, (long long)dead_ev.data);
        return 1;
    }
    printf("dead pid EVFILT_PROC reported ESRCH (%d)\n", (int)dead_ev.data);

    close(kq);
    printf("DARWIN_KQUEUE_PROC_UDATA_OK\n");
    return 0;
}
