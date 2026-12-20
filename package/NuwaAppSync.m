// SPDX-License-Identifier: GPL-3.0-or-later
// UniXNU AppSync installation and FrontBoard adapter for iOS 18.6.2 (22G100) and iOS 27.
// Reuses UniXNU/scripts/appsync/Signing.{h,m} with per-property ABI probing on MICodeSigningVerifier.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import "Signing.h"

#ifdef AS_HOST_TEST
#define AS_VERIFIER "ASFixtureVerifier"
#define AS_TRUST "ASFixtureSignatureService"
#else
#define AS_VERIFIER "MICodeSigningVerifier"
#define AS_TRUST "FBSSignatureValidationService"
#endif

@interface NSObject (UniXNUAppSyncPrivate)
- (NSURL *)bundleURL;
- (id)bundle;
- (BOOL)allowAdhocSigning;
- (BOOL)verifyTrustCachePresence;
- (BOOL)performOnlineAuthorization;
- (BOOL)skipProfileIDValidation;
- (void)setAllowAdhocSigning:(BOOL)value;
- (void)setVerifyTrustCachePresence:(BOOL)value;
- (void)setPerformOnlineAuthorization:(BOOL)value;
- (void)setSkipProfileIDValidation:(BOOL)value;
@end

enum {
    kASPropAdhoc = 1u << 0,
    kASPropTrustCache = 1u << 1,
    kASPropOnlineAuth = 1u << 2,
    kASPropSkipProfile = 1u << 3,
};

static BOOL (*originalValidation)(id, SEL, NSError **);
static id (*originalClassValidation)(id, SEL, NSURL *, id, NSError **);
static NSUInteger (*originalTrust)(id, SEL, id);
static unsigned activeVerifierProps = 0;
static BOOL classVerifierActive = NO;

// Installation staging, installed apps and their nested bundles live on Data.
// Classify their location, never their identifier, version or executable hash.
static BOOL userBundle(NSURL *url) {
    if (![url isKindOfClass:[NSURL class]] || !url.isFileURL) return NO;
    // Do not allow an explicit '..' component to escape or re-target the path.
    for (NSString *component in url.path.pathComponents)
        if ([component isEqual:@".."]) return NO;
    NSString *path = url.URLByResolvingSymlinksInPath.URLByStandardizingPath.path;
    if (![path hasPrefix:@"/private/var/"] && ![path hasPrefix:@"/var/"]) return NO;
    for (NSString *component in path.pathComponents)
        if ([component hasSuffix:@".app"] && component.length > 4) return YES;
    return NO;
}

// +[MICodeSigningVerifier _validateSignatureAndCopyInfoForURL:withOptions:error:]
// is the actual verifier that emits the 0xe8008019 failure. Hooking it directly
// covers install paths that call the class method without our instance hook,
// while still leaving non-user bundles on the native code path.
static NSString *bundleIdentifierAtURL(NSURL *bundle) {
    NSDictionary *plist = [NSDictionary dictionaryWithContentsOfURL:
        [bundle URLByAppendingPathComponent:@"Info.plist"]];
    if (![plist isKindOfClass:[NSDictionary class]]) return nil;
    id identifier = plist[@"CFBundleIdentifier"];
    return [identifier isKindOfClass:[NSString class]] && [(NSString *)identifier length] > 0
        ? (NSString *)identifier : nil;
}

static NSString *bundleIdentifierForURL(NSURL *url) {
    if (![url isKindOfClass:[NSURL class]]) return nil;
    NSString *identifier = bundleIdentifierAtURL(url);
    if (identifier) return identifier;
    NSArray<NSString *> *parts = url.URLByResolvingSymlinksInPath.URLByStandardizingPath.pathComponents;
    for (NSUInteger i = 0; i < parts.count; ++i) {
        if ([parts[i] hasSuffix:@".app"] && parts[i].length > 4) {
            NSURL *root = [NSURL fileURLWithPath:
                [NSString pathWithComponents:[parts subarrayWithRange:NSMakeRange(0, i + 1)]]];
            return bundleIdentifierAtURL(root);
        }
    }
    return nil;
}

// A repaired ad-hoc signature has no provisioning identity, so libmis returns
// no application-identifier entitlement. installd's
// -[MIInstallableBundle _validateApplicationIdentifierForNewBundleSigningInfo:error:]
// rejects such fresh installs ("Application is missing the application-identifier
// entitlement."). Supply the identifier in the in-memory signing info for user
// bundles only, as AppSync Unified does; the bundle on disk and its runtime
// entitlements are unchanged.
static id signingInfoWithApplicationIdentifier(id info, NSURL *url) {
    if (![info isKindOfClass:[NSDictionary class]]) return info;
    NSDictionary *source = (NSDictionary *)info;
    id current = source[@"Entitlements"];
    NSDictionary *entitlements = [current isKindOfClass:[NSDictionary class]] ? (NSDictionary *)current : nil;
    id existing = entitlements[@"application-identifier"];
    if ([existing isKindOfClass:[NSString class]] && [(NSString *)existing length] > 0) return info;
    NSString *bundleIdentifier = bundleIdentifierForURL(url);
    if (!bundleIdentifier) {
        id signingIdentifier = source[@"SigningID"];
        if ([signingIdentifier isKindOfClass:[NSString class]] && [(NSString *)signingIdentifier length] > 0)
            bundleIdentifier = (NSString *)signingIdentifier;
    }
    if (!bundleIdentifier) return info;
    id team = entitlements[@"com.apple.developer.team-identifier"];
    NSString *applicationIdentifier = [team isKindOfClass:[NSString class]] && [(NSString *)team length] > 0
        ? [NSString stringWithFormat:@"%@.%@", (NSString *)team, bundleIdentifier] : bundleIdentifier;
    NSMutableDictionary *patched = [source mutableCopy];
    NSMutableDictionary *updated = entitlements ? [entitlements mutableCopy] : [NSMutableDictionary dictionary];
    updated[@"application-identifier"] = applicationIdentifier;
    patched[@"Entitlements"] = [updated copy];
    return [patched copy];
}

static id validateURL(id self, SEL command, NSURL *url, id options, NSError **error) {
    if (!classVerifierActive || !userBundle(url))
        return originalClassValidation(self, command, url, options, error);
    // Direct callers of the class method may not have our instance-hook
    // options. Apply the same user-bundle policy on a private copy.
    NSMutableDictionary *adjusted = [NSMutableDictionary dictionary];
    if ([options isKindOfClass:[NSDictionary class]]) [adjusted addEntriesFromDictionary:options];
    adjusted[@"AllowAdHocSigning"] = @YES;
    adjusted[@"OnlineAuthorization"] = @NO;
    adjusted[@"TrustCacheOnly"] = @NO;
    adjusted[@"SkipProfileIdentifierPolicy"] = @YES;
    __block id result = nil;
    BOOL valid = ASValidateUserBundle(url, ^BOOL(NSError **nativeError) {
        id info = originalClassValidation(self, command, url, adjusted, nativeError);
        if (info) result = info;
        return info != nil;
    }, error);
    return valid ? signingInfoWithApplicationIdentifier(result, url) : nil;
}

static BOOL validate(id self, SEL command, NSError **error) {
    id bundle = [self bundle];
    if (![bundle respondsToSelector:@selector(bundleURL)] || !userBundle([bundle bundleURL]))
        return originalValidation(self, command, error);
    // Validate ad-hoc user packages without a preloaded hash or provisioning
    // profile ID. The kernel trusts their validated CodeDirectories on demand.
    BOOL adhoc = NO, trust = NO, online = NO, profile = NO;
    if (activeVerifierProps & kASPropAdhoc) {
        adhoc = [self allowAdhocSigning];
        [self setAllowAdhocSigning:YES];
    }
    if (activeVerifierProps & kASPropTrustCache) {
        trust = [self verifyTrustCachePresence];
        [self setVerifyTrustCachePresence:NO];
    }
    if (activeVerifierProps & kASPropOnlineAuth) {
        online = [self performOnlineAuthorization];
        [self setPerformOnlineAuthorization:NO];
    }
    if (activeVerifierProps & kASPropSkipProfile) {
        profile = [self skipProfileIDValidation];
        [self setSkipProfileIDValidation:YES];
    }
    @try {
        // When the class verifier hook is active it owns bundle locking and
        // repair. Calling ASValidateUserBundle here as well would nest the
        // repair lock inside the native verifier call.
        if (classVerifierActive)
            return originalValidation(self, command, error);
        return ASValidateUserBundle([bundle bundleURL], ^BOOL(NSError **nativeError) {
            return originalValidation(self, command, nativeError);
        }, error);
    } @finally {
        if (activeVerifierProps & kASPropAdhoc) [self setAllowAdhocSigning:adhoc];
        if (activeVerifierProps & kASPropTrustCache) [self setVerifyTrustCachePresence:trust];
        if (activeVerifierProps & kASPropOnlineAuth) [self setPerformOnlineAuthorization:online];
        if (activeVerifierProps & kASPropSkipProfile) [self setSkipProfileIDValidation:profile];
    }
}

static NSUInteger trustState(id self, SEL command, id application) {
    NSUInteger state = originalTrust(self, command, application);
    // AppSync's iOS 14+ trusted value (8 = trusted), used on iOS 18.6.2 (22G100) and iOS 27.
    if (state == 8 || ![application respondsToSelector:@selector(bundleURL)]) return state;
    return userBundle([application bundleURL]) ? 8 : state;
}

static BOOL signature(Method method, const char *result, unsigned count, const char **args) {
    if (!method || method_getNumberOfArguments(method) != count + 2) return NO;
    char type[64];
    method_getReturnType(method, type, sizeof(type));
    if (strcmp(type, result)) return NO;
    for (unsigned i = 0; i < count; ++i) {
        method_getArgumentType(method, i + 2, type, sizeof(type));
        // NSError ** may carry the out qualifier in a private ABI.
        const char *plain = type;
        while (*plain && strchr("rnNoORV", *plain)) ++plain;
        if (strcmp(plain, args[i])) return NO;
    }
    return YES;
}

__attribute__((constructor)) static void start(void) {
    @autoreleasepool {
        NSString *process = NSProcessInfo.processInfo.processName;
        if ([process isEqual:@"installd"] || [process isEqual:@"com.apple.MobileInstallationHelperService"]) {
#ifndef AS_HOST_TEST
            dlopen("/System/Library/PrivateFrameworks/InstalledContentLibrary.framework/InstalledContentLibrary", RTLD_NOW);
            if (!objc_getClass(AS_VERIFIER)) {
                dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
            }
#endif
            Class cls = objc_getClass(AS_VERIFIER);
            SEL selector = @selector(performValidationWithError:);
            Method method = class_getInstanceMethod(cls, selector);
            const char *arguments[] = {"^@"};
            const char *getters[] = {"allowAdhocSigning", "verifyTrustCachePresence", "performOnlineAuthorization", "skipProfileIDValidation"};
            const char *setters[] = {"setAllowAdhocSigning:", "setVerifyTrustCachePresence:", "setPerformOnlineAuthorization:", "setSkipProfileIDValidation:"};
            const unsigned bits[] = {kASPropAdhoc, kASPropTrustCache, kASPropOnlineAuth, kASPropSkipProfile};
            BOOL coreValid = signature(method, "B", 1, arguments) &&
                signature(class_getInstanceMethod(cls, @selector(bundle)), "@", 0, NULL);
            const char *boolean[] = {"B"};
            unsigned found = 0;
            for (unsigned i = 0; i < 4; ++i) {
                if (signature(class_getInstanceMethod(cls, sel_registerName(getters[i])), "B", 0, NULL) &&
                    signature(class_getInstanceMethod(cls, sel_registerName(setters[i])), "v", 1, boolean)) {
                    found |= bits[i];
                }
            }
            if (!coreValid || !(found & kASPropAdhoc)) {
                NSLog(@"[UniXNU AppSync] installation ABI mismatch (core=%d props=0x%x); inactive", coreValid ? 1 : 0, found);
                return;
            }
            // Class-method hook for the signature verifier called by installd.
            SEL classSelector = @selector(_validateSignatureAndCopyInfoForURL:withOptions:error:);
            Method classMethod = class_getClassMethod(cls, classSelector);
            const char *classArguments[] = {"@", "@", "^@"};
            if (signature(classMethod, "@", 3, classArguments)) {
                originalClassValidation = (void *)method_setImplementation(classMethod, (IMP)validateURL);
                classVerifierActive = originalClassValidation != NULL;
            }
            activeVerifierProps = found;
            originalValidation = (void *)method_setImplementation(method, (IMP)validate);
            NSLog(@"[UniXNU AppSync] installation adapter active (props=0x%x, class=0x%x, all user bundles)",
                found, classVerifierActive ? 1u : 0u);
        } else if ([process isEqual:@"SpringBoard"]) {
#ifndef AS_HOST_TEST
            dlopen("/System/Library/PrivateFrameworks/FrontBoardServices.framework/FrontBoardServices", RTLD_NOW);
#endif
            Method method = class_getInstanceMethod(objc_getClass(AS_TRUST),
                @selector(trustStateForApplication:));
            const char *arguments[] = {"@"};
            if (!signature(method, "Q", 1, arguments)) {
                NSLog(@"[UniXNU AppSync] FrontBoard ABI mismatch; inactive");
                return;
            }
            originalTrust = (void *)method_setImplementation(method, (IMP)trustState);
            NSLog(@"[UniXNU AppSync] FrontBoard adapter active (all user bundles)");
        }
    }
}
