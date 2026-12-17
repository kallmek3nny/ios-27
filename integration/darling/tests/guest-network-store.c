/* Populate the simulator's host dynamic store, then check the guest store. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

typedef const struct __SCDynamicStore *Store;
extern const CFStringRef kSCDynamicStoreUseHostServer;
extern Store SCDynamicStoreCreateWithOptions(CFAllocatorRef, CFStringRef, CFDictionaryRef, void*, void*);
extern Boolean SCDynamicStoreSetMultiple(Store, CFDictionaryRef, CFArrayRef, CFArrayRef);
extern CFPropertyListRef SCDynamicStoreCopyValue(Store, CFStringRef);
extern int SCError(void);

static Store connect_store(CFDictionaryRef options) {
    for (int i = 0; i < 20; ++i) {
        Store store = SCDynamicStoreCreateWithOptions(NULL, CFSTR("ios27-network"), options, NULL, NULL);
        if (store) return store;
        sleep(1);
    }
    return NULL;
}

static CFDictionaryRef load_snapshot(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    unsigned char data[16384];
    size_t length = fread(data, 1, sizeof(data), file);
    int valid = length && feof(file) && !ferror(file);
    fclose(file);
    if (!valid) return NULL;
    CFDataRef encoded = CFDataCreate(NULL, data, length);
    CFPropertyListRef list = CFPropertyListCreateWithData(NULL, encoded, 0, NULL, NULL);
    CFRelease(encoded);
    if (list && CFGetTypeID(list) != CFDictionaryGetTypeID()) {
        CFRelease(list);
        return NULL;
    }
    return list;
}

static int has_value(Store store, CFStringRef key, CFStringRef field) {
    CFPropertyListRef value = SCDynamicStoreCopyValue(store, key);
    if (!value) return 0;
    int ok = CFGetTypeID(value) == CFDictionaryGetTypeID() && CFDictionaryContainsKey(value, field);
    CFRelease(value);
    return ok;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    CFDictionaryRef snapshot = argc == 2 ? load_snapshot(argv[1]) : NULL;
    if (!snapshot) { fprintf(stderr, "Missing network snapshot\n"); return 1; }
    const void *key = kSCDynamicStoreUseHostServer, *value = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(NULL, &key, &value, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    Store host = connect_store(options);
    CFRelease(options);
    if (!host || !SCDynamicStoreSetMultiple(host, snapshot, NULL, NULL)) {
        fprintf(stderr, "Host network store failed SCError=%d\n", SCError());
        return 2;
    }
    printf("IOS27_NETWORK_PUBLISHED keys=%ld\n", (long)CFDictionaryGetCount(snapshot));
    CFRelease(snapshot);
    CFRelease(host);
    Store guest = connect_store(NULL);
    if (!guest) { fprintf(stderr, "Guest network store unavailable SCError=%d\n", SCError()); return 3; }
    int route = 0, dns = 0;
    for (int i = 0; i < 30; ++i) {
        route = has_value(guest, CFSTR("State:/Network/Global/IPv4"), CFSTR("PrimaryInterface"));
        dns = has_value(guest, CFSTR("State:/Network/Global/DNS"), CFSTR("ServerAddresses"));
        if (route && dns) break;
        sleep(1);
    }
    CFRelease(guest);
    printf("IOS27_NETWORK_GUEST route=%d dns=%d\n", route, dns);
    return route && dns ? 0 : 4;
}
