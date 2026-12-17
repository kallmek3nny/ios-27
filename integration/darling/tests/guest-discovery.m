/* Check the runtime's own Control Center catalog and Foundation directory reads. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void describeMethods(Class cls) {
    unsigned count = 0;
    Method *methods = class_copyMethodList(cls, &count);
    for (unsigned i = 0; i < count; ++i) {
        const char *name = sel_getName(method_getName(methods[i]));
        if (strstr(name, "odule") || strstr(name, "irectory") || strstr(name, "shared") ||
            strstr(name, "amily") || strstr(name, "efault"))
            printf("%c%s %s\n", class_isMetaClass(cls) ? '+' : '-', name, method_getTypeEncoding(methods[i]));
    }
    free(methods);
}

static id readProperty(id obj, NSString *name) {
    SEL selector = NSSelectorFromString(name);
    if (![obj respondsToSelector:selector]) return nil;
    id value = [obj performSelector:selector];
    printf("%s = %.1600s\n", name.UTF8String, [value description].UTF8String ?: "nil");
    return value;
}

static void showCatalog(id catalog) {
    unsigned count = 0;
    Ivar *ivars = class_copyIvarList([catalog class], &count);
    for (unsigned i = 0; i < count; ++i) {
        const char *name = ivar_getName(ivars[i]);
        const char *type = ivar_getTypeEncoding(ivars[i]);
        if (!name || !type || type[0] != '@') continue;
        id value = object_getIvar(catalog, ivars[i]);
        if ([value isKindOfClass:NSDictionary.class] || [value isKindOfClass:NSArray.class] ||
                [value isKindOfClass:NSSet.class]) {
            printf("catalog %s count=%lu\n", name, (unsigned long)[value count]);
        } else {
            printf("catalog %s type=%s\n", name, value ? object_getClassName(value) : "nil");
        }
    }
    free(ivars);
}

static NSUInteger checkDirectory(NSString *path, Class metadata) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSError *error = nil;
    NSArray *files = [fm contentsOfDirectoryAtPath:path error:&error];
    NSURL *url = [NSURL fileURLWithPath:path isDirectory:YES];
    NSArray *urls = [fm contentsOfDirectoryAtURL:url includingPropertiesForKeys:@[NSURLIsDirectoryKey]
                                         options:0 error:&error];
    printf("dir %s names=%lu urls=%lu error=%s\n", path.UTF8String, (unsigned long)files.count,
           (unsigned long)urls.count, error.description.UTF8String ?: "none");
    if (!metadata || !files.count) return files.count;
    NSURL *item = [url URLByAppendingPathComponent:@"OrientationLockModule.bundle" isDirectory:YES];
    NSBundle *bundle = [NSBundle bundleWithURL:item];
    printf("bundle=%s\n", bundle.bundleIdentifier.UTF8String ?: "nil");
    SEL lookup = NSSelectorFromString(@"metadataForBundleAtURL:");
    if ([metadata respondsToSelector:lookup]) {
        id entry = [metadata performSelector:lookup withObject:item];
        printf("metadata=%.800s\n", [entry description].UTF8String ?: "nil");
    }
    return files.count;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    @autoreleasepool {
        NSString *root = NSProcessInfo.processInfo.environment[@"SIMULATOR_ROOT"];
        if (!root) return 1;
        NSString *framework = @"/System/Library/PrivateFrameworks/ControlCenterServices.framework/ControlCenterServices";
        if (!dlopen(framework.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL)) {
            printf("ControlCenterServices unavailable: %s\n", dlerror());
            return 2;
        }
        Class repo = NSClassFromString(@"CCSModuleRepository");
        Class metadata = NSClassFromString(@"CCSModuleMetadata");
        if (!repo || !metadata) return 3;
        if (getenv("IOS27_DISCOVERY_METHODS")) {
            describeMethods(object_getClass(repo));
            describeMethods(repo);
        }
        NSArray *paths = NSSearchPathForDirectoriesInDomains(NSLibraryDirectory, NSSystemDomainMask, YES);
        printf("system library = %s\n", paths.description.UTF8String);
        NSString *controls = @"/System/Library/ControlCenter/Bundles";
        checkDirectory([root stringByAppendingPathComponent:controls], metadata);
        checkDirectory(controls, metadata);
        checkDirectory(@"/System/Library/ExtensionKit/Extensions", Nil);
        readProperty(repo, @"_deviceFamily");
        void *gestalt = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW | RTLD_LOCAL);
        if (gestalt) {
            id (*answer)(id) = dlsym(gestalt, "MGCopyAnswer");
            if (answer) for (NSString *key in @[@"DeviceClass", @"ProductType", @"DeviceClassNumber", @"ipad", @"idiom"]) {
                id value = answer(key);
                printf("%s = %s\n", key.UTF8String, [value description].UTF8String ?: "nil");
                [value release];
            }
        }
        readProperty(repo, @"_defaultModuleDirectories");
        readProperty(repo, @"_defaultModuleIdentifierAllowedList");
        id catalog = readProperty(repo, @"sharedInstance");
        if (!catalog) catalog = [[repo alloc] init];
        readProperty(catalog, @"_defaultModuleDirectories");
        readProperty(catalog, @"_defaultModuleIdentifierAllowedList");
        readProperty(catalog, @"allModuleIdentifiers");
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.25]];
        id available = readProperty(catalog, @"loadableModuleIdentifiers");
        if (getenv("IOS27_DISCOVERY_METHODS")) showCatalog(catalog);
        if (![available count]) return 4;
        printf("IOS27_MODULE_DISCOVERY_OK loadable=%lu\n", (unsigned long)[available count]);
        return 0;
    }
}
