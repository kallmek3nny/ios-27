/* The 24A434 simulator's CCSModuleRepository loader returns an empty array.
 * Supply installed module metadata to the existing repository and leave its
 * device, visibility and application checks in place. SpringBoard only. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

@protocol ControlMetadata
+ (id)metadataForBundleAtURL:(NSURL *)url;
- (NSString *)moduleIdentifier;
@end

@protocol ControlRepository
+ (NSArray *)_defaultModuleDirectories;
+ (NSSet *)_defaultModuleIdentifierAllowedList;
@end

static NSArray *(*originalCatalog)(id, SEL);
static Class<ControlMetadata> metadataClass;

static NSArray *catalog(id repository, SEL selector) {
    NSArray *existing = originalCatalog(repository, selector);
    if (![existing isKindOfClass:NSArray.class] || existing.count) return existing;
    Class<ControlRepository> cls = [repository class];
    NSSet *allowed = [cls _defaultModuleIdentifierAllowedList];
    NSString *root = NSProcessInfo.processInfo.environment[@"SIMULATOR_ROOT"];
    if (!allowed.count || !root.length) return existing;
    NSString *path = [root stringByAppendingPathComponent:@"System/Library/ControlCenter/Bundles"];
    NSMutableArray *modules = [NSMutableArray array];
    NSMutableSet *found = [NSMutableSet set];
    NSFileManager *manager = [NSFileManager defaultManager];
    for (NSURL *directory in [cls _defaultModuleDirectories]) {
        if (!directory.isFileURL || ![directory.path isEqualToString:path]) continue;
        NSError *error = nil;
        NSArray *items = [manager contentsOfDirectoryAtURL:directory includingPropertiesForKeys:nil
                                                  options:NSDirectoryEnumerationSkipsHiddenFiles error:&error];
        if (!items) {
            fprintf(stderr, "ios27: Control Center catalog read failed: %ld\n", (long)error.code);
            continue;
        }
        for (NSURL *url in items) {
            if (![url.pathExtension isEqualToString:@"bundle"]) continue;
            id<ControlMetadata> entry = [metadataClass metadataForBundleAtURL:url];
            NSString *identifier = [entry moduleIdentifier];
            if (!identifier || ![allowed containsObject:identifier] || [found containsObject:identifier]) continue;
            [found addObject:identifier];
            [modules addObject:entry];
        }
    }
    fprintf(stderr, "ios27: Control Center catalog installed=%lu\n", (unsigned long)modules.count);
    return modules.count ? [NSArray arrayWithArray:modules] : existing;
}

__attribute__((constructor)) static void installCatalog(void) {
    const char *build = getenv("SIMULATOR_RUNTIME_BUILD_VERSION");
    if (!build || strcmp(build, "24A434")) return;
    @autoreleasepool {
        if (!dlopen("/System/Library/PrivateFrameworks/ControlCenterServices.framework/ControlCenterServices",
                    RTLD_NOW | RTLD_LOCAL)) return;
        Class repo = NSClassFromString(@"CCSModuleRepository");
        metadataClass = NSClassFromString(@"CCSModuleMetadata");
        Method method = class_getInstanceMethod(repo, NSSelectorFromString(@"_queue_loadAllModuleMetadata"));
        if (!method || strcmp(method_getTypeEncoding(method), "@16@0:8") ||
            ![repo respondsToSelector:@selector(_defaultModuleDirectories)] ||
            ![repo respondsToSelector:@selector(_defaultModuleIdentifierAllowedList)] ||
            !class_respondsToSelector(object_getClass(metadataClass), @selector(metadataForBundleAtURL:)) ||
            !class_respondsToSelector(metadataClass, @selector(moduleIdentifier))) return;
        originalCatalog = (NSArray *(*)(id, SEL))method_getImplementation(method);
        method_setImplementation(method, (IMP)catalog);
    }
}
