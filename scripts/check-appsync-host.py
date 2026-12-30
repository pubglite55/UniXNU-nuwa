#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host checks for the 22G100 AppSync verifier hook and repair fallback.

The ObjC adapter cannot be compiled on Windows. This gate pins the verified
22G100 ABI selectors/encodings and the safety boundaries that the C host test
cannot see (system-path rejection, FairPlay rejection, repair fallback and CI
artifact mapping).
"""
import ast
import importlib.util
from pathlib import Path
import re
import sys

DEVICE = Path(__file__).resolve().parents[1]
APPSYNC = DEVICE / 'package/NuwaAppSync.m'
BUILD = DEVICE / 'scripts/build-appsync.py'
PATCH = DEVICE / 'unixnu-patches/0012-nuwa-ios18-appsync-repair-flock-fallback.patch'
HOST_TEST = DEVICE / 'package/tests/nuwa_appsync_host.c'

# Verified from the 22G100 dyld shared cache (InstalledContentLibrary,
# MICodeSigningVerifier class/metaclass method lists, UUID
# cd6abddffe54315dac89b65becd210e7):
#   -[MICodeSigningVerifier performValidationWithError:] B24@0:8^@16
#   +[MICodeSigningVerifier _validateSignatureAndCopyInfoForURL:withOptions:error:]
#       @40@0:8@16@24^@32
#   +[MICodeSigningVerifier codeSigningVerifierForBundle:] @24@0:8@16
#   -[MICodeSigningVerifier _getMICodeSignerTypeFromMISInfoDict:codeSignerType:profileType:error:]
#       B48@0:8@16^Q24^Q32^@40 (0x1bcbf2244): requires SignerType in the libmis info
#       dict (0/1/2/4 accepted; libmis AllowAdHocSigning returns 1) and reads
#       ValidatedBy{Profile,UniversalProfile,LocalProfile}. installd's
#       -[MIInstallableBundle _validateApplicationIdentifierForNewBundleSigningInfo:error:]
#       requires Entitlements["application-identifier"], which a repaired
#       ad-hoc/unsigned bundle does not carry on disk (observed on 22G100 with
#       PackageType=Developer: "Application is missing the application-identifier
#       entitlement."), so NuwaAppSync.m supplies it in the in-memory info dict.
EXPECTED_METHODS = {
    'performValidationWithError:': ('B', 1, ('^@',)),
    'bundle': ('@', 0, ()),
    '_validateSignatureAndCopyInfoForURL:withOptions:error:': ('@', 3, ('@', '@', '^@')),
    'allowAdhocSigning': ('B', 0, ()),
    'verifyTrustCachePresence': ('B', 0, ()),
    'performOnlineAuthorization': ('B', 0, ()),
    'skipProfileIDValidation': ('B', 0, ()),
    'setAllowAdhocSigning:': ('v', 1, ('B',)),
    'setVerifyTrustCachePresence:': ('v', 1, ('B',)),
    'setPerformOnlineAuthorization:': ('v', 1, ('B',)),
    'setSkipProfileIDValidation:': ('v', 1, ('B',)),
}


def check_adapter():
    source = APPSYNC.read_text(encoding='utf-8')
    for selector, (ret, count, args) in EXPECTED_METHODS.items():
        if selector not in source:
            raise SystemExit(f'NuwaAppSync.m missing ABI selector {selector}')
    if 'class_getClassMethod(cls, classSelector)' not in source:
        raise SystemExit('NuwaAppSync.m must hook the class verifier method')
    if 'classArguments[] = {"@", "@", "^@"}' not in source:
        raise SystemExit('NuwaAppSync.m class verifier ABI arguments drifted')
    if 'signature(classMethod, "@", 3, classArguments)' not in source:
        raise SystemExit('NuwaAppSync.m class verifier signature guard missing')
    if 'ASValidateUserBundle(url' not in source:
        raise SystemExit('NuwaAppSync.m class verifier does not reuse Signing.m repair')
    if 'hasPrefix:@"/private/var/"' not in source or 'hasPrefix:@"/var/"' not in source:
        raise SystemExit('NuwaAppSync.m must restrict repair to /private/var or /var')
    if 'isEqual:@".."' not in source:
        raise SystemExit('NuwaAppSync.m must reject parent-directory path components')
    if re.search(r'hasPrefix:@"/(System|Applications|usr|bin|sbin)/"', source):
        raise SystemExit('NuwaAppSync.m widened to a system path')
    if re.search(r'\bcryptid\b', source):
        raise SystemExit('NuwaAppSync.m must not clear FairPlay cryptid')
    if 'method_setImplementation(classMethod' not in source:
        raise SystemExit('NuwaAppSync.m does not install the class verifier hook')
    if 'classVerifierActive' not in source:
        raise SystemExit('NuwaAppSync.m lacks class hook state guard')
    for needle in ('signingInfoWithApplicationIdentifier', 'bundleIdentifierForURL',
                   'CFBundleIdentifier', 'application-identifier',
                   'com.apple.developer.team-identifier', 'patched[@"Entitlements"]',
                   'return valid ? signingInfoWithApplicationIdentifier(result, url) : nil;'):
        if needle not in source:
            raise SystemExit(f'NuwaAppSync.m missing application-identifier signing info step: {needle}')
    # Static needles for the ObjC signing-info derivation that the C host test
    # cannot exercise (it mirrors the logic in C; ARM CI compiles the ObjC).
    for needle in (
            'if (![url isKindOfClass:[NSURL class]]) return nil;',
            'if (![plist isKindOfClass:[NSDictionary class]]) return nil;',
            'plist[@"CFBundleIdentifier"]',
            'hasSuffix:@".app"] && parts[i].length > 4',
            '[NSString pathWithComponents:[parts subarrayWithRange:NSMakeRange(0, i + 1)]]',
            'if (![info isKindOfClass:[NSDictionary class]]) return info;',
            'source[@"Entitlements"]',
            '[current isKindOfClass:[NSDictionary class]] ? (NSDictionary *)current : nil',
            'entitlements[@"application-identifier"]',
            'if ([existing isKindOfClass:[NSString class]] && [(NSString *)existing length] > 0) return info;',
            'source[@"SigningID"]',
            'if ([signingIdentifier isKindOfClass:[NSString class]] && [(NSString *)signingIdentifier length] > 0)',
            'if (!bundleIdentifier) return info;',
            'entitlements[@"com.apple.developer.team-identifier"]',
            'NSMutableDictionary *patched = [source mutableCopy];',
            'NSMutableDictionary *updated = entitlements ? [entitlements mutableCopy] : [NSMutableDictionary dictionary];',
            'updated[@"application-identifier"] = applicationIdentifier;',
            'patched[@"Entitlements"] = [updated copy];',
            'return [patched copy];'):
        if needle not in source:
            raise SystemExit(f'NuwaAppSync.m signing-info ObjC branch missing: {needle}')
    return 'NuwaAppSync ABI, path guards and signing-info repair match 22G100 evidence'


def check_patch():
    text = PATCH.read_text(encoding='utf-8')
    for needle in ('ASValidateUserBundle', 'flock(lock, LOCK_EX)', 'advisoryLockDenied',
                   'pthread_mutex_lock(&processLock)', 'isEqual:@".."',
                   '_Thread_local unsigned validationDepth'):
        if needle not in text:
            raise SystemExit(f'0012 patch missing {needle}')
    if 'return validate(error)' not in text:
        raise SystemExit('0012 patch must fall back to native validation')
    return '0012 Signing.m fallback preserves native validation on rejection'


def check_build_script():
    tree = ast.parse(BUILD.read_text(encoding='utf-8'), filename=str(BUILD))
    names = {n.name for n in tree.body if isinstance(n, ast.FunctionDef)}
    for required in ('build', 'foundation_versions', 'sign'):
        if required not in names:
            raise SystemExit(f'build-appsync.py missing {required}()')
    spec = importlib.util.spec_from_file_location('nuwa_build_appsync', BUILD)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    expected = {
        'usr/libexec/installd': 'libexec/installd',
        module.HELPER + '/com.apple.MobileInstallationHelperService':
            'helper/com.apple.MobileInstallationHelperService',
        module.SPRINGBOARD + '/SpringBoard': 'coreservices/SpringBoard.app/SpringBoard',
    }
    if module.TARGETS != expected:
        raise SystemExit('build-appsync.py TARGETS layout changed')
    if module.DYLIB != '/usr/lib/UniXNUAppSync.dylib':
        raise SystemExit('build-appsync.py adapter install name changed')
    if 'appsync/{name}' not in BUILD.read_text(encoding='utf-8'):
        raise SystemExit('build-appsync.py report directory map missing')
    return 'build-appsync.py targets match kernel addon directory map'


def check_host_test():
    text = HOST_TEST.read_text(encoding='utf-8')
    for required in ('user_bundle_path', 'thin_code', 'fat_code', 'test_paths', 'test_macho',
                     'LC_ENCRYPTION_INFO_64', 'FAT_CIGAM',
                     'fill_application_identifier', 'test_application_identifier'):
        if required not in text:
            raise SystemExit(f'nuwa_appsync_host.c missing {required}')
    if 'cryptid != 0' not in text:
        raise SystemExit('nuwa_appsync_host.c must reject cryptid != 0')
    if 'test_application_identifier();' not in text:
        raise SystemExit('nuwa_appsync_host.c must run test_application_identifier()')
    return 'nuwa_appsync_host.c covers path, thin/fat Mach-O, FairPlay and application-identifier synthesis'


def main():
    results = [check_adapter(), check_patch(), check_build_script(), check_host_test()]
    for result in results:
        print(f'  OK: {result}')
    print('PASS: check-appsync-host (4 checks)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
