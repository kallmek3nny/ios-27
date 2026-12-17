#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static id g_listener = nil;
static id g_delegate = nil;
static id g_interface = nil;
static id g_quality = nil;

@interface IOS27UISensorService : NSObject
@end

@implementation IOS27UISensorService

- (void)proximityDidUnoccludeScreenAfterWakeForDisplayUUID:(NSString *)uuid {
    (void)uuid;
}

- (NSNumber *)requestEstimatedProximityEventWithTimeout:(NSNumber *)timeout displayUUID:(NSString *)uuid {
    (void)timeout;
    (void)uuid;
    return @0;
}

- (void)requestProximityStatusEventForReason:(NSString *)reason displayUUID:(NSString *)uuid {
    (void)reason;
    (void)uuid;
}

- (void)requestUISensorModes:(NSDictionary *)modes {
    (void)modes;
}

- (void)resetProximityCalibrationForDisplayUUID:(NSString *)uuid {
    (void)uuid;
}

- (id)sensorCharacteristicsForDisplayUUID:(NSString *)uuid {
    (void)uuid;
    Class cls = NSClassFromString(@"BKSMutableHIDUISensorCharacteristics");
    return cls ? [[[cls alloc] init] copy] : nil;
}

- (void)listener:(id)listener didReceiveConnection:(id)connection withContext:(id)context {
    (void)listener;
    (void)context;
    void (^configure)(id) = ^(id cfg) {
        ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setInterface:"), g_interface);
        ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setInterfaceTarget:"), self);
        if (g_quality) {
            ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setServiceQuality:"), g_quality);
        }
        void (^inv)(id) = ^(id c) { (void)c; };
        ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setInvalidationHandler:"), inv);
    };
    ((void (*)(id, SEL, id))objc_msgSend)(connection, sel_registerName("configureConnection:"), configure);
    ((void (*)(id, SEL))objc_msgSend)(connection, sel_registerName("activate"));
    fprintf(stderr, "ios27-uisensor: accepted BKHIDUISensorService connection %p\n", (__bridge void *)connection);
    fflush(stderr);
}

@end

__attribute__((constructor))
static void install_uisensor_listener(void) {
    const char *prog = getprogname();
    if (!prog || strcmp(prog, "backboardd") != 0) {
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        Class listenerCls = NSClassFromString(@"BSServiceConnectionListener");
        Class ifaceCls = NSClassFromString(@"BSMutableServiceInterface");
        Class protoCls = NSClassFromString(@"BSObjCProtocol");
        Class qualityCls = NSClassFromString(@"BSServiceQuality");
        Protocol *srvProto = objc_getProtocol("BKSHIDUISensorServerInterface");
        Protocol *cliProto = objc_getProtocol("BKSHIDUISensorClientInterface");
        if (!listenerCls || !ifaceCls || !protoCls || !srvProto || !cliProto) {
            fprintf(stderr, "ios27-uisensor: missing classes/protocols (%p %p %p %p %p)\n",
                    (__bridge void *)listenerCls, (__bridge void *)ifaceCls, (__bridge void *)protoCls,
                    (__bridge void *)srvProto, (__bridge void *)cliProto);
            fflush(stderr);
            return;
        }
        id iface = ((id (*)(id, SEL, id))objc_msgSend)(ifaceCls, sel_registerName("interfaceWithIdentifier:"), @"BKHIDUISensorService");
        id bsSrv = ((id (*)(id, SEL, id))objc_msgSend)(protoCls, sel_registerName("protocolForProtocol:"), srvProto);
        id bsCli = ((id (*)(id, SEL, id))objc_msgSend)(protoCls, sel_registerName("protocolForProtocol:"), cliProto);
        ((void (*)(id, SEL, id))objc_msgSend)(iface, sel_registerName("setServer:"), bsSrv);
        ((void (*)(id, SEL, id))objc_msgSend)(iface, sel_registerName("setClient:"), bsCli);
        g_interface = iface;
        if (qualityCls) {
            g_quality = ((id (*)(id, SEL))objc_msgSend)(qualityCls, sel_registerName("userInteractive"));
        }
        g_delegate = [[IOS27UISensorService alloc] init];
        void (^configurator)(id) = ^(id cfg) {
            ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setDomain:"), @"BKSHIDServices");
            ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setService:"), @"BKHIDUISensorService");
            ((void (*)(id, SEL, id))objc_msgSend)(cfg, sel_registerName("setDelegate:"), g_delegate);
        };
        g_listener = ((id (*)(id, SEL, id))objc_msgSend)(listenerCls, sel_registerName("listenerWithConfigurator:"), configurator);
        ((void (*)(id, SEL))objc_msgSend)(g_listener, sel_registerName("activate"));
        fprintf(stderr, "ios27-uisensor: activated BKHIDUISensorService listener %p\n", (__bridge void *)g_listener);
        fflush(stderr);
    });
}
