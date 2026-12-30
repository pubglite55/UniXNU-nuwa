// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static dispatch_queue_t gSignQueue = NULL;
static dispatch_queue_t gMescalQueue = NULL;
static id gMescalBag = nil;
static id gMescalSession = nil;

static NSData *sign_absinthe(NSData *input) {
    __block NSData *result = nil;
    dispatch_sync(gSignQueue, ^{
        Class cls = objc_getClass("AAAbsintheSigner");
        if (!cls) {
            printf("[absinthe-relay] ERROR: AAAbsintheSigner class not found\n");
            fflush(stdout);
            return;
        }
        id signer = ((id (*)(id, SEL))objc_msgSend)((id)cls, sel_registerName("sharedSigner"));
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSData *outSig = nil;
        __block NSError *outErr = nil;
        void (^cb)(id, NSError *) = ^(id sig, NSError *err) {
            if ([sig isKindOfClass:NSData.class]) outSig = (NSData *)sig;
            else if ([sig isKindOfClass:NSString.class]) outSig = [(NSString *)sig dataUsingEncoding:NSUTF8StringEncoding];
            outErr = err;
            dispatch_semaphore_signal(sem);
        };
        ((void (*)(id, SEL, NSData *, void (^)(id, NSError *)))objc_msgSend)(
            signer, sel_registerName("signatureForData:completion:"), input, cb);
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC));
        unsigned sigType = (outSig.length > 0) ? ((const uint8_t *)outSig.bytes)[0] : 0u;
        printf("[absinthe-relay] absinthe signed %lu bytes -> sig=%lu bytes type=0x%02x err=%s\n",
               (unsigned long)input.length, (unsigned long)outSig.length, sigType,
               outErr ? outErr.description.UTF8String : "(nil)");
        fflush(stdout);
        result = outSig;
    });
    return result;
}

static NSData *sign_mescal(NSData *input) {
    if (input.length == 0) return nil;
    __block NSData *result = nil;
    dispatch_sync(gMescalQueue, ^{
        if (!gMescalBag) {
            Class bagCls = objc_getClass("AMSBag");
            if (bagCls) {
                gMescalBag = ((id (*)(id, SEL, id, id))objc_msgSend)(
                    (id)bagCls, sel_registerName("bagForProfile:profileVersion:"), @"AppStore", @"1");
            }
        }
        if (!gMescalSession) {
            Class msCls = objc_getClass("AMSMescalSession");
            if (msCls) {
                gMescalSession = ((id (*)(id, SEL))objc_msgSend)((id)msCls, sel_registerName("defaultSession"));
            }
        }
        if (!gMescalBag || !gMescalSession) {
            printf("[absinthe-relay] ERROR: AMSBag=%p AMSMescalSession=%p\n",
                   (__bridge void *)gMescalBag, (__bridge void *)gMescalSession);
            fflush(stdout);
            return;
        }
        NSError *err = nil;
        NSData *sig = ((NSData *(*)(id, SEL, id, id, NSError **))objc_msgSend)(
            gMescalSession, sel_registerName("signData:bag:error:"), input, gMescalBag, &err);
        if (sig.length == 0) {
            SEL resetSel = sel_registerName("_resetSession");
            if ([gMescalSession respondsToSelector:resetSel]) {
                ((void (*)(id, SEL))objc_msgSend)(gMescalSession, resetSel);
            }
            err = nil;
            sig = ((NSData *(*)(id, SEL, id, id, NSError **))objc_msgSend)(
                gMescalSession, sel_registerName("signData:bag:error:"), input, gMescalBag, &err);
        }
        if (sig.length == 0) {
            Class mescalCls = objc_getClass("AMSMescal");
            if (mescalCls) {
                err = nil;
                sig = ((NSData *(*)(id, SEL, id, NSInteger, id, NSError **))objc_msgSend)(
                    (id)mescalCls, sel_registerName("signatureFromData:type:bag:error:"),
                    input, (NSInteger)1, gMescalBag, &err);
            }
        }
        printf("[absinthe-relay] mescal signed %lu bytes -> sig=%lu bytes err=%s\n",
               (unsigned long)input.length, (unsigned long)sig.length,
               err ? err.description.UTF8String : "(nil)");
        fflush(stdout);
        result = sig;
    });
    return result;
}

static void handle_client(int c) {
    @autoreleasepool {
        NSMutableData *buf = [NSMutableData data];
        char tmp[4096];
        ssize_t n;
        NSUInteger headerEnd = NSNotFound;
        NSUInteger contentLen = 0;
        struct timeval tv = {10, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        while ((n = recv(c, tmp, sizeof(tmp), 0)) > 0) {
            [buf appendBytes:tmp length:(NSUInteger)n];
            if (headerEnd == NSNotFound) {
                NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSUTF8StringEncoding];
                NSRange r = [buf rangeOfData:sep options:0 range:NSMakeRange(0, buf.length)];
                if (r.location != NSNotFound) {
                    headerEnd = NSMaxRange(r);
                    NSString *hdrStr = [[NSString alloc] initWithBytes:buf.bytes length:headerEnd encoding:NSUTF8StringEncoding];
                    for (NSString *line in [hdrStr componentsSeparatedByString:@"\r\n"]) {
                        if ([[line lowercaseString] hasPrefix:@"content-length:"]) {
                            contentLen = (NSUInteger)[[line substringFromIndex:15] integerValue];
                        }
                    }
                }
            }
            if (headerEnd != NSNotFound && buf.length >= headerEnd + contentLen) break;
        }
        if (headerEnd != NSNotFound) {
            NSString *hdrStr = [[NSString alloc] initWithBytes:buf.bytes length:headerEnd encoding:NSUTF8StringEncoding] ?: @"";
            if ([hdrStr hasPrefix:@"GET /healthz"]) {
                const char *json = "{\"status\":\"ok\",\"engine\":\"mac\",\"mescal\":true}\n";
                char resp[256];
                int rl = snprintf(resp, sizeof(resp),
                                  "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                                  strlen(json), json);
                send(c, resp, (size_t)rl, 0);
            } else {
                NSUInteger avail = buf.length - headerEnd;
                NSUInteger bodyLen = (contentLen > 0 && contentLen <= avail) ? contentLen : avail;
                NSData *body = [buf subdataWithRange:NSMakeRange(headerEnd, bodyLen)];
                BOOL isMescal = [hdrStr hasPrefix:@"POST /mescal-sign"] ||
                                [hdrStr hasPrefix:@"POST /mescal "] ||
                                [hdrStr hasPrefix:@"POST /mescal\r"];
                NSData *sig = isMescal ? sign_mescal(body) : sign_absinthe(body);
                if (sig.length > 0) {
                    char hdr[256];
                    int hl = snprintf(hdr, sizeof(hdr),
                                      "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                                      (unsigned long)sig.length);
                    send(c, hdr, (size_t)hl, 0);
                    send(c, sig.bytes, sig.length, 0);
                } else {
                    const char *errResp = "HTTP/1.1 500 Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    send(c, errResp, strlen(errResp), 0);
                }
            }
        }
        close(c);
    }
}

int main(void) {
    @autoreleasepool {
        gSignQueue = dispatch_queue_create("fuxi.absinthe.sign", DISPATCH_QUEUE_SERIAL);
        gMescalQueue = dispatch_queue_create("fuxi.mescal.sign", DISPATCH_QUEUE_SERIAL);
        dlopen("/System/Library/PrivateFrameworks/AppleAccount.framework/AppleAccount", RTLD_NOW);
        dlopen("/System/Library/PrivateFrameworks/AppleMediaServices.framework/AppleMediaServices", RTLD_NOW);

        NSData *warm = sign_absinthe([@"warmup" dataUsingEncoding:NSUTF8StringEncoding]);
        printf("[absinthe-relay] warmup absinthe sig=%lu bytes\n", (unsigned long)warm.length);
        NSData *warmM = sign_mescal([@"warmup-mescal" dataUsingEncoding:NSUTF8StringEncoding]);
        printf("[absinthe-relay] warmup mescal   sig=%lu bytes\n", (unsigned long)warmM.length);
        fflush(stdout);

        int srv = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(16969);
        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 32) != 0) {
            perror("bind/listen");
            return 1;
        }
        printf("[absinthe-relay] listening on 0.0.0.0:16969 (absinthe + mescal, concurrent)\n");
        fflush(stdout);

        for (;;) {
            int c = accept(srv, NULL, NULL);
            if (c < 0) continue;
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                handle_client(c);
            });
        }
    }
    return 0;
}
