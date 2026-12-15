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

static NSData *sign_absinthe(NSData *input) {
    Class cls = objc_getClass("AAAbsintheSigner");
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
    printf("[absinthe-relay] signed %lu bytes -> sig=%lu bytes err=%s\n",
           (unsigned long)input.length, (unsigned long)outSig.length,
           outErr ? outErr.description.UTF8String : "(nil)");
    fflush(stdout);
    return outSig;
}

int main(void) {
    @autoreleasepool {
        dlopen("/System/Library/PrivateFrameworks/AppleAccount.framework/AppleAccount", RTLD_NOW);
        // Warm up once
        NSData *warm = sign_absinthe([@"warmup" dataUsingEncoding:NSUTF8StringEncoding]);
        printf("[absinthe-relay] warmup sig=%lu bytes\n", (unsigned long)warm.length);
        fflush(stdout);

        int srv = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(16969);
        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 16) != 0) {
            perror("bind/listen");
            return 1;
        }
        printf("[absinthe-relay] listening on 0.0.0.0:16969\n");
        fflush(stdout);

        for (;;) {
            int c = accept(srv, NULL, NULL);
            if (c < 0) continue;
            @autoreleasepool {
                NSMutableData *buf = [NSMutableData data];
                char tmp[4096];
                ssize_t n;
                NSUInteger headerEnd = NSNotFound;
                NSUInteger contentLen = 0;
                struct timeval tv = {5, 0};
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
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
                    NSString *hdrPrefix = [[NSString alloc] initWithBytes:buf.bytes length:headerEnd encoding:NSUTF8StringEncoding] ?: @"";
                    if ([hdrPrefix hasPrefix:@"GET /healthz"] || [hdrPrefix hasPrefix:@"GET /health "]) {
                        const char *okResp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}";
                        send(c, okResp, strlen(okResp), 0);
                        close(c);
                        continue;
                    }
                    NSData *body = [buf subdataWithRange:NSMakeRange(headerEnd, buf.length - headerEnd)];
                    NSData *sig = sign_absinthe(body);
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
                close(c);
            }
        }
    }
    return 0;
}
