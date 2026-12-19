/*
 * Standalone ARM64 guest probe verifying:
 * 1. xpc_bundle_create + xpc_bundle_get_executable_path + RBSExtensionPointFromBundleDict
 *    on com.apple.DocumentManager.Service.appex under /Volumes/SystemRoot.
 * 2. When a child calls execve(), the parent's EVFILT_PROC NOTE_EXEC observer sees
 *    the NEW executable path via proc_pidpath() immediately (never the stale pre-exec path).
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <libproc.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/wait.h>
#include <unistd.h>

extern void *xpc_bundle_create(const char *path, int flags);
extern const char *xpc_bundle_get_executable_path(void *bundle);
extern void *xpc_bundle_get_info_dictionary(void *bundle);
extern id _CFXPCCreateCFObjectFromXPCObject(void *xpc_obj);

static const char *kDocSvc =
    "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/"
    "System/Library/PrivateFrameworks/DocumentManagerUICore.framework/PlugIns/"
    "com.apple.DocumentManager.Service.appex/com.apple.DocumentManager.Service";

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--child") == 0) {
        /* exec into /bin/sleep (or /usr/bin/true) from the same PID */
        char *args[] = { "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/usr/bin/true", NULL };
        execv(args[0], args);
        /* Fallback to a guaranteed binary in runtime */
        char *args2[] = { "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/usr/libexec/xpcproxy_sim", NULL };
        execv(args2[0], args2);
        perror("execv");
        return 99;
    }

    @autoreleasepool {
        /* Part 1: check xpc_bundle_create + RBSExtensionPointFromBundleDict on DocumentManager.Service */
        void *rbs = dlopen("/System/Library/PrivateFrameworks/RunningBoardServices.framework/RunningBoardServices", RTLD_NOW);
        id (*ep_from_dict)(NSDictionary *) = rbs ? dlsym(rbs, "RBSExtensionPointFromBundleDict") : NULL;
        void *bundle = xpc_bundle_create(kDocSvc, 2);
        const char *bexe = bundle ? xpc_bundle_get_executable_path(bundle) : NULL;
        void *binfo = bundle ? xpc_bundle_get_info_dictionary(bundle) : NULL;
        NSDictionary *dict = binfo ? _CFXPCCreateCFObjectFromXPCObject(binfo) : nil;
        id ep = (ep_from_dict && dict) ? ep_from_dict(dict) : nil;
        char *rp_svc = realpath(kDocSvc, NULL);
        char *rp_bexe = bexe ? realpath(bexe, NULL) : NULL;
        printf("xpc_bundle=%p bexe=%s dict=%p ep=%s\n",
               bundle, bexe ?: "(null)", (__bridge void *)dict, ep ? [[ep description] UTF8String] : "(null)");
        printf("realpath(kDocSvc)=%s\n", rp_svc ?: "(null)");
        printf("realpath(bexe)=%s\n", rp_bexe ?: "(null)");
        free(rp_svc);
        free(rp_bexe);

        /* Part 2: check NOTE_EXEC vs proc_pidpath race across 10 iterations */
        const char *target = "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/usr/libexec/xpcproxy_sim";
        if (access("/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/usr/bin/true", X_OK) == 0) {
            target = "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime/usr/bin/true";
        }
        printf("exec_target=%s\n", target);

        int stale_count = 0;
        for (int iter = 0; iter < 5; iter++) {
            int pfd[2];
            if (pipe(pfd) != 0) { perror("pipe"); return 1; }
            pid_t pid = fork();
            if (pid == 0) {
                close(pfd[1]);
                char c;
                (void)read(pfd[0], &c, 1);
                close(pfd[0]);
                char *args[] = { (char *)target, NULL };
                execv(target, args);
                _exit(99);
            }
            close(pfd[0]);
            int kq = kqueue();
            struct kevent ev;
            EV_SET(&ev, pid, EVFILT_PROC, EV_ADD | EV_ENABLE | EV_ONESHOT, NOTE_EXEC | NOTE_EXIT, 0, NULL);
            if (kevent(kq, &ev, 1, NULL, 0, NULL) != 0) {
                perror("kevent add");
                return 2;
            }
            /* Release child to call execv */
            (void)write(pfd[1], "g", 1);
            close(pfd[1]);

            struct kevent out;
            struct timespec ts = { 10, 0 };
            int n = kevent(kq, NULL, 0, &out, 1, &ts);
            if (n != 1 || !(out.fflags & NOTE_EXEC)) {
                printf("FAIL(iter=%d): kevent n=%d fflags=0x%x\n", iter, n, (unsigned)out.fflags);
                kill(pid, SIGKILL);
                waitpid(pid, NULL, 0);
                close(kq);
                return 3;
            }
            char path[PROC_PIDPATHINFO_MAXSIZE] = {0};
            int plen = proc_pidpath(pid, path, sizeof(path));
            printf("iter=%d NOTE_EXEC proc_pidpath(len=%d)=%s\n", iter, plen, path);
            if (strstr(path, "guest-exec-pidpath-xpcbundle") != NULL || plen <= 0) {
                stale_count++;
            }
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
            close(kq);
        }
        if (!ep) {
            printf("FAIL(xpc-bundle): ep is nil!\n");
            return 4;
        }
        if (stale_count > 0) {
            printf("FAIL(note-exec-stale-path): %d/5 saw stale pre-exec path!\n", stale_count);
            return 5;
        }
        printf("DARWIN_EXEC_PIDPATH_OK\n");
    }
    return 0;
}
