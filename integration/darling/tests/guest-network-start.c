/* Run after Darling creates the isolated prefix and before launchd_sim starts.
 * The 24A434 DNS client uses the standard socket even with DNSSD_UDS_PATH set.
 * Darling's /var and /private/var are separate directories on this host. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static const char root[] = "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/darling/tmp/";
    if (argc < 4 || strncmp(argv[1], root, sizeof(root) - 1) ||
            strchr(argv[1] + sizeof(root) - 1, '/') ||
            (strcmp(argv[2], "/usr/libexec/ios27-simhost") && strcmp(argv[2], "/usr/libexec/ios27-sim-env-exec")))
        return 2;
    struct stat info;
    if (lstat(argv[1], &info) || !S_ISSOCK(info.st_mode)) {
        fputs("Missing Android DNS socket\n", stderr);
        return 3;
    }
    if (symlink(argv[1], "/var/run/mDNSResponder") || symlink(argv[1], "/private/var/run/mDNSResponder")) {
        perror("Set up simulator DNS socket");
        return 4;
    }
    execv(argv[2], argv + 2);
    perror("Start network-enabled simulator");
    return 5;
}
