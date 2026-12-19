/*
 * Standalone ARM64 guest probe verifying XNU PROC_PIDPATHINFO semantics:
 * - __proc_info(PROC_INFO_CALL_PIDINFO, pid, PROC_PIDPATHINFO, ...) returns 0
 *   on success (matching XNU bsd/kern/proc_info.c) and -1 with errno=ENOMEM
 *   when bufsize < PROC_PIDPATHINFO_SIZE.
 * - proc_pidinfo(..., PROC_PIDPATHINFO, ...) returns 0 with errno=0 on success
 *   and populates the executable path.
 * - proc_pidpath(pid, buf, bufsize) returns strlen(buf) > 0 and matches buf.
 */
#include <errno.h>
#include <libproc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/proc_info.h>
#include <unistd.h>

#ifndef PROC_INFO_CALL_PIDINFO
#define PROC_INFO_CALL_PIDINFO 2
#endif

extern int __proc_info(int callnum, int pid, uint32_t flavor, uint64_t arg, void *buffer, int buffersize);

int main(void) {
    char buf1[PROC_PIDPATHINFO_MAXSIZE];
    char buf2[PROC_PIDPATHINFO_MAXSIZE];
    memset(buf1, 0x55, sizeof(buf1));
    memset(buf2, 0xAA, sizeof(buf2));

    pid_t self = getpid();

    errno = 0;
    int r_small = __proc_info(PROC_INFO_CALL_PIDINFO, self, PROC_PIDPATHINFO, 0, buf1, 16);
    if (r_small != -1 || errno != ENOMEM) {
        printf("FAIL(small-buf): r=%d errno=%d\n", r_small, errno);
        return 1;
    }

    errno = 0;
    int r_raw = __proc_info(PROC_INFO_CALL_PIDINFO, self, PROC_PIDPATHINFO, 0, buf1, sizeof(buf1));
    if (r_raw != 0 || errno != 0) {
        printf("FAIL(raw-ret): expected 0/0, got %d/%d (buf='%s')\n", r_raw, errno, buf1);
        return 2;
    }
    if (buf1[0] != '/' || strstr(buf1, "guest-proc-pidpath") == NULL) {
        printf("FAIL(raw-buf): unexpected path '%s'\n", buf1);
        return 3;
    }

    memset(buf2, 0xBB, sizeof(buf2));
    errno = 0;
    int r_info = proc_pidinfo(self, PROC_PIDPATHINFO, 0, buf2, sizeof(buf2));
    if (r_info != 0 || errno != 0 || strcmp(buf1, buf2) != 0) {
        printf("FAIL(pidinfo): r=%d errno=%d buf='%s'\n", r_info, errno, buf2);
        return 4;
    }

    memset(buf2, 0xCC, sizeof(buf2));
    int r_path = proc_pidpath(self, buf2, sizeof(buf2));
    if (r_path <= 0 || r_path != (int)strlen(buf2) || strcmp(buf1, buf2) != 0) {
        printf("FAIL(pidpath): r=%d buf1='%s' buf2='%s'\n", r_path, buf1, buf2);
        return 5;
    }

    printf("path=%s len=%d\n", buf2, r_path);
    printf("DARWIN_PROC_PIDPATH_OK\n");
    return 0;
}
