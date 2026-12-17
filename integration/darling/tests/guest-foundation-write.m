/* Exercise Foundation's real file replacement path on the simulator volume. */
#import <Foundation/Foundation.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int checkWrite(NSURL *file, NSDataWritingOptions options, const char *label) {
    NSData *data = [[NSString stringWithUTF8String:label] dataUsingEncoding:NSUTF8StringEncoding];
    NSError *error = nil;
    BOOL written = [data writeToURL:file options:options error:&error];
    if (!written) {
        NSError *underlying = error.userInfo[NSUnderlyingErrorKey];
        printf("%s failed domain=%s code=%ld underlying=%s code=%ld errno=%d\n", label,
               error.domain.UTF8String, (long)error.code, underlying.domain.UTF8String ?: "none",
               (long)underlying.code, errno);
        return 0;
    }
    if (![[NSData dataWithContentsOfURL:file] isEqualToData:data]) return 0;
    printf("%s readback OK\n", label);
    return 1;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    @autoreleasepool {
        const char *root = getenv("SIMULATOR_SHARED_RESOURCES_DIRECTORY");
        if (!root) return 2;
        NSString *parent = [[NSString stringWithUTF8String:root] stringByAppendingPathComponent:@"Library"];
        NSString *name = [@"ios27-write-" stringByAppendingString:NSUUID.UUID.UUIDString];
        NSURL *dir = [NSURL fileURLWithPath:[parent stringByAppendingPathComponent:name] isDirectory:YES];
        NSFileManager *manager = [NSFileManager defaultManager];
        NSError *error = nil;
        if (![manager createDirectoryAtURL:dir withIntermediateDirectories:NO attributes:nil error:&error]) {
            printf("mkdir failed %s\n", error.description.UTF8String);
            return 3;
        }
        NSURL *file = [dir URLByAppendingPathComponent:@"state.plist"];
        int ok = checkWrite(file, NSDataWritingAtomic, "atomic-create");
        ok &= checkWrite(file, 0, "plain");
        ok &= checkWrite(file, NSDataWritingAtomic, "atomic-replace");
        NSURL *other = [dir URLByAppendingPathComponent:@"state2.plist"];
        NSDictionary *plist = @{@"value": @123};
        BOOL saved = [plist writeToURL:other atomically:YES];
        printf("dictionary save=%d\n", (int)saved);
        ok &= saved && [[NSDictionary dictionaryWithContentsOfURL:other] isEqual:plist];
        if (![manager removeItemAtURL:dir error:&error]) {
            printf("cleanup failed %s\n", error.description.UTF8String);
            return 4;
        }
        if (!ok) return 5;
        puts("DARWIN_FOUNDATION_WRITE_OK");
        return 0;
    }
}
