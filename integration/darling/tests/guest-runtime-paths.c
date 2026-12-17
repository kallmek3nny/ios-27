/* Run in a fresh Darling prefix. Several simulator frameworks request their
 * resource bundles using absolute Darwin paths, independent of DYLD_ROOT_PATH. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const directories[] = {
    "ControlCenter", "ExtensionKit", "Posters", "PreferenceBundles", "PreferenceManifests",
    "PreferenceManifestsInternal", "Preferences", "Settings", "Spotlight", "UserNotifications",
    "CoreServices/CoreGlyphs.bundle", "CoreServices/CoreGlyphsPriority.bundle",
    "CoreServices/CoreGlyphsPrivate.bundle", "Frameworks/CoreSpotlight.framework",
    "Frameworks/ExtensionFoundation.framework", "Frameworks/BrowserEngineKit.framework",
    "Frameworks/WebKit.framework", "PrivateFrameworks/ControlCenterServices.framework",
    "PrivateFrameworks/ControlCenterUI.framework", "PrivateFrameworks/TextToSpeechMauiSupport.framework",
};

int main(int argc, char **argv) {
    static const char root[] = "/Volumes/SystemRoot/data/user/0/org.ios27.host/files/ios27-runtime";
    if (argc < 3 || (strcmp(argv[1], "/usr/libexec/ios27-simhost") &&
                     strcmp(argv[1], "/usr/libexec/ios27-guest-network-start") &&
                     strcmp(argv[1], "/usr/libexec/ios27-sim-env-exec"))) return 2;
    if (mkdir("/System/Library/CoreServices", 0755) && errno != EEXIST) return 3;
    if (mkdir("/System/Library/PrivateFrameworks", 0755) && errno != EEXIST) return 3;
    unsigned count = 0;
    for (size_t i = 0; i < sizeof(directories)/sizeof(directories[0]); i++) {
        char from[512], to[512];
        snprintf(to, sizeof(to), "/System/Library/%s", directories[i]);
        snprintf(from, sizeof(from), "%s/System/Library/%s", root, directories[i]);
        struct stat source, resolved;
        if (stat(from, &source) || !S_ISDIR(source.st_mode)) {
            fprintf(stderr, "Missing runtime resource %s\n", to);
            return 4;
        }
        if (symlink(from, to) && errno != EEXIST) { perror(to); return 5; }
        if (stat(to, &resolved) || source.st_dev != resolved.st_dev || source.st_ino != resolved.st_ino) {
            fprintf(stderr, "Resource path mismatch %s\n", to);
            return 6;
        }
        ++count;
    }
    fprintf(stderr, "IOS27_RUNTIME_PATHS_OK directories=%u\n", count);
    execv(argv[1], argv + 1);
    perror("start simulator");
    return 7;
}
