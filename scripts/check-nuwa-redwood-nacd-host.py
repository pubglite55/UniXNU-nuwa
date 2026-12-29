#!/usr/bin/env python3
"""Static host gate for the iOS 18 Apple ID redwood_nacd stack.

Pure static assertions: reads the repository sources (package/redwood_nacd.mm,
package/rw_apns_crypto.h, the build scripts, the CI workflow, both Apple ID
patches and package/FuxiAppleID.mm) and the host gate wiring. No compiler,
no device access, no third-party dependencies. Prints PASS N checks on
success; prints FAIL ... and exits 1 on the first failed assertion.
"""
import ast
from pathlib import Path
import re
import sys

DEVICE = Path(__file__).resolve().parents[1]
REDWOOD_NACD = DEVICE / 'package/redwood_nacd.mm'
RW_APNS_CRYPTO = DEVICE / 'package/rw_apns_crypto.h'
BUILD_REDWOOD = DEVICE / 'scripts/build-redwood-nacd.py'
BUILD_APPLEID = DEVICE / 'scripts/build-appleid-userspace.py'
WORKFLOW = DEVICE / '.github/workflows/package.yml'
PATCH_0007 = DEVICE / 'unixnu-patches/0007-nuwa-ios18-appsync-appleid-runtime.patch'
FUXI_APPLEID = DEVICE / 'package/FuxiAppleID.mm'
XNU_PATCH = DEVICE / 'patches/xnu-11417/nuwa-appleid-compat-inject.patch'
PREPUSH = DEVICE / 'scripts/pre-push-check.py'
PORTING = DEVICE / 'porting.toml'

APSD_BINARY_CANDIDATES = (
    DEVICE / '.tmp/live-22g100-facts/apsd_22G100',
    DEVICE.parent / '.tmp/live-22g100-facts/apsd_22G100',
    DEVICE.parent.parent / '.tmp/live-22g100-facts/apsd_22G100',
)
APSD_SELECTORS = (
    'baaPushIdentityEnabled',
    'useMultiIdentityProvider',
    'deviceIdentitySupported',
    'albertIdentitySupported',
    '_copyClientIdentityFromKeychain:',
    'hasUnderlyingIdentityChanged',
)
RW_APNS_SYMBOLS = (
    'build_pkcs10_csr_info_der',
    'build_pkcs10_csr_pem',
    'build_sha1_digest_info',
    'url_encode_form_value',
    'extract_plist_from_albert_xml',
    'build_pkcs12_legacy_3des_sha1',
    'parse_x509_basic_info',
    'cert_needs_renewal',
)
CONFLICT_CHECKED = (
    REDWOOD_NACD,
    RW_APNS_CRYPTO,
    BUILD_REDWOOD,
    BUILD_APPLEID,
    WORKFLOW,
    PATCH_0007,
    FUXI_APPLEID,
    XNU_PATCH,
    PREPUSH,
    PORTING,
)

CHECKS = 0


def fail(message):
    print(f'FAIL {message}')
    raise SystemExit(1)


def need(condition, message):
    global CHECKS
    if not condition:
        fail(message)
    CHECKS += 1


def read_text(path):
    if not path.is_file():
        fail(f'missing file {path}')
    return path.read_text(encoding='utf-8', errors='replace')


def has_line_with(text, *needles):
    return any(all(needle in line for needle in needles) for line in text.splitlines())


def check_redwood_nacd():
    text = read_text(REDWOOD_NACD)
    need('SPDX-License-Identifier: GPL-3.0-or-later' in text,
         'redwood_nacd.mm missing SPDX-License-Identifier: GPL-3.0-or-later')
    need('GIT-LINCC' in text and 'github.com/GIT-LINCC/nx789j-hakios-ios26' in text,
         'redwood_nacd.mm missing GIT-LINCC upstream header line')
    need(has_line_with(text, 'method == "GET"', 'path == "/health"',
                       'path == "/absinthe-healthz"', 'path == "/healthz"'),
         'redwood_nacd.mm /health, /absinthe-healthz and /healthz must share one GET condition')
    need(has_line_with(text, 'method == "GET"', 'path == "/v1/apns/status"'),
         'redwood_nacd.mm missing GET /v1/apns/status route')
    need(has_line_with(text, 'method == "POST"', 'path == "/v1/apns/mint"'),
         'redwood_nacd.mm missing POST /v1/apns/mint route')
    need(has_line_with(text, 'method == "POST"', 'path == "/absinthe-sign"'),
         'redwood_nacd.mm missing POST /absinthe-sign route')
    need(re.search(r'kDefaultPort\s*=\s*19836\s*;', text) is not None,
         'redwood_nacd.mm kDefaultPort must be 19836')
    need('kDefaultStateDir = "/private/var/db/fuxi-redwood-adi/nac"' in text,
         'redwood_nacd.mm kDefaultStateDir must be /private/var/db/fuxi-redwood-adi/nac')
    need('/private/var/db/fuxi-redwood-adi/apns_identity.p12' in text,
         'redwood_nacd.mm missing primary p12 path /private/var/db/fuxi-redwood-adi/apns_identity.p12')
    need('/private/var/mobile/Library/ApplePushService/apns_identity.p12' in text,
         'redwood_nacd.mm missing fallback p12 path /private/var/mobile/Library/ApplePushService/apns_identity.p12')
    need('https://albert.apple.com/deviceservices/deviceActivation?device=MacOS' in text,
         'redwood_nacd.mm albert URL must carry device=MacOS')
    need('/private/var/hakios_sapd' not in text,
         'redwood_nacd.mm must not reference /private/var/hakios_sapd')


def check_rw_apns_crypto():
    text = read_text(RW_APNS_CRYPTO)
    need('SPDX-License-Identifier: GPL-3.0-or-later' in text,
         'rw_apns_crypto.h missing SPDX-License-Identifier: GPL-3.0-or-later')
    need('GIT-LINCC' in text, 'rw_apns_crypto.h missing GIT-LINCC upstream header line')
    for symbol in RW_APNS_SYMBOLS:
        need(symbol in text, f'rw_apns_crypto.h missing symbol {symbol}')


def iosstore_srcs_length(source):
    tree = ast.parse(source)
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and target.id == 'IOSSTORE_SRCS'
                for target in node.targets):
            return len(ast.literal_eval(node.value))
    return None


def check_build_redwood():
    text = read_text(BUILD_REDWOOD)
    need('9883225cbacb7af257477d009eaa2ef1dda2abba' in text,
         'build-redwood-nacd.py missing WindySha/iOSStore pin 9883225cbacb7af257477d009eaa2ef1dda2abba')
    need('arm64-apple-ios18.0' in text, 'build-redwood-nacd.py target must be arm64-apple-ios18.0')
    need('ensure_unicorn_archive' in text, 'build-redwood-nacd.py must reuse ensure_unicorn_archive')
    need(iosstore_srcs_length(text) == 38, 'build-redwood-nacd.py IOSSTORE_SRCS must list 38 sources')
    need(has_line_with(text, '--pagesize', '4096'),
         'build-redwood-nacd.py codesign must use --pagesize 4096')


def check_build_appleid():
    text = read_text(BUILD_APPLEID)
    for needle in ('--nacd-bin', '127.0.0.1:19836', 'org.unixnu.redwood.nacd', '/usr/libexec/redwood_nacd'):
        need(needle in text, f'build-appleid-userspace.py missing {needle}')


def check_workflow():
    text = read_text(WORKFLOW)
    match = re.search(r'^(\s+)redwood_nacd:\s*\n((?:\1\s+.*\n){0,8})', text, re.M)
    block = match.group(0) if match else ''
    need('redwood_nacd:' in block and 'type: boolean' in block and 'default: true' in block,
         'package.yml workflow_dispatch input redwood_nacd (type boolean, default true) missing')
    need('NUWA_NACD_BIN' in text, 'package.yml missing NUWA_NACD_BIN env')
    need('build-redwood-nacd.py' in text, 'package.yml missing build-redwood-nacd.py build step')
    lines = text.splitlines()
    host_line = 'python3 scripts/check-nuwa-redwood-nacd-host.py'
    need(host_line in [line.strip() for line in lines],
         f'package.yml missing host test line: {host_line}')
    step_start = next((i for i, line in enumerate(lines) if 'test 22G100 native account' in line), None)
    step_end = None
    if step_start is not None:
        step_end = next((i for i in range(step_start + 1, len(lines))
                         if lines[i].lstrip().startswith('- name:')), None)
    need(step_start is not None and step_end is not None and
         any(lines[i].strip() == host_line for i in range(step_start, step_end)),
         'package.yml host test line must sit inside the 22G100 host test step')


def check_patch_0007():
    text = read_text(PATCH_0007)
    need('NUWA_NACD_BIN' in text, '0007 patch missing NUWA_NACD_BIN')
    need('--nacd-bin' in text, '0007 patch missing --nacd-bin')


def check_fuxi_appleid():
    text = read_text(FUXI_APPLEID)
    for needle in ('kRolePush', 'APSIdentityUtilities', 'APSKeychainClientIdentityProvider',
                   'baaPushIdentityEnabled', 'useMultiIdentityProvider', 'deviceIdentitySupported',
                   'albertIdentitySupported', '_copyClientIdentityFromKeychain:',
                   'hasUnderlyingIdentityChanged'):
        need(needle in text, f'FuxiAppleID.mm missing {needle}')
    need('/private/var/db/fuxi-redwood-adi/apns_identity.p12' in text,
         'FuxiAppleID.mm missing primary apns_identity.p12 path')
    need('/private/var/mobile/Library/ApplePushService/apns_identity.p12' in text,
         'FuxiAppleID.mm missing fallback apns_identity.p12 path')
    lines = text.splitlines()
    apsd_index = next((i for i, line in enumerate(lines) if 'strcmp(prog, "apsd")' in line), None)
    need(apsd_index is not None and any(
        'gRoles = kRoleKeychain | kRolePush;' in lines[i]
        for i in range(apsd_index, min(apsd_index + 3, len(lines)))),
         'FuxiAppleID.mm getprogname apsd branch must set gRoles = kRoleKeychain | kRolePush')
    need('fuxi_host_equals_localhost' in text and 'fuxi_is_loopback_host' in text and
         'IN6_IS_ADDR_LOOPBACK' in text and 'inet_pton(AF_INET6' in text,
         'FuxiAppleID.mm missing loopback host detection for 127.0.0.1 / ::1 / localhost')
    fn_start = text.find('static int fuxi_connect_timeout(')
    need(fn_start >= 0, 'FuxiAppleID.mm missing fuxi_connect_timeout')
    fn_end = text.find('\n}\n', fn_start)
    need(fn_end > fn_start, 'FuxiAppleID.mm fuxi_connect_timeout function end not found')
    fn_body = text[fn_start:fn_end]
    need('fuxi_is_loopback_host(host)' in fn_body,
         'FuxiAppleID.mm fuxi_connect_timeout must classify loopback hosts')
    loop_at = fn_body.find('if (loopback) {', fn_body.find('SO_NOSIGPIPE'))
    need(loop_at >= 0, 'FuxiAppleID.mm fuxi_connect_timeout missing loopback connect branch')
    loop_ret = fn_body.find('return fd;', loop_at)
    need(loop_ret > loop_at, 'FuxiAppleID.mm loopback connect branch must return fd before poll')
    loop_block = fn_body[loop_at:loop_ret + len('return fd;')]
    need('connect(' in loop_block and 'SO_RCVTIMEO' in loop_block and 'SO_SNDTIMEO' in loop_block,
         'FuxiAppleID.mm loopback connect must use blocking connect with SO_RCVTIMEO/SO_SNDTIMEO')
    need('poll(' not in loop_block and 'O_NONBLOCK' not in loop_block and 'fcntl(' not in loop_block,
         'FuxiAppleID.mm loopback connect must not use O_NONBLOCK, fcntl or poll')
    need('errno == EINTR' in loop_block,
         'FuxiAppleID.mm loopback connect must retry on EINTR')
    need('poll(&pfd' in fn_body[loop_ret:],
         'FuxiAppleID.mm non-loopback connect must retain the poll timeout path')
    need('st2 == 0 || st2 == 404' in text and 'st2 == 0 || st2 == 404 || st2 == 503' not in text,
         'FuxiAppleID.mm sapd signing fallback must keep the configured relay path for errors/404 only')
    for needle in (
        'AMSAnisetteProvisionTask',
        '_handleActionName:actionData:account:type:bag:',
        '_syncMachineWithActionData:type:account:bag:',
        '_eraseProvisioningForType:account:',
        '_eraseProvisioningInformationForType:account:',
        '_startProvisioningWithOutputSessionID:error:',
        '_processFinishProvisioningResult:sessionID:error:',
        'fuxi_anisetted_post_json',
        'AMSURLAction',
        '/store/start',
        '/store/finish',
        '/md/start',
        '/md/finish',
        '/store/erase',
        'com.apple.sbd',
        'EscrowSecurityAlert',
        'ProtectedCloudKeySyncing',
        '/setup/prefpane/loginDelegates',
        'X-MMe-Nas-Qualify',
        'LakituRequest',
        'C2RequestOptions',
        'CDPDClientHandler',
        'ACDAccountNotifier',
        'IDSSignInController',
        'appleIDHeadersForRequest:',
        'AALoginDelegatesRequest',
        'AALoginAccountRequest',
    ):
        need(needle in text, f'FuxiAppleID.mm missing {needle}')
    for needle in (
        'requestWithURL:data:clientInfo:proxiedClientInfo:companionClientInfo:appleITeamId:appleIClientId:additionalHeaders:',
        'deviceProvisioningInfo',
        'AKAnisetteProvisioningService',
        'fetchAnisetteDataForContext:provisionIfNecessary:withCompletion:',
        'ak_addAnisetteHeaders',
        'ak_addAttestationDataHeaders',
        'ak_addClientInfoHeader',
        'ak_addDeviceUDIDHeader',
        'ak_addProvisioningUDIDHeader',
        'encodeWithCoder:',
        '_shouldExcludeBAAForProcessName:requestHostName:completion:',
        'signInTimeout',
        'signInUsername:withProvidedCredential:onService:waitUntilRegistered:completion:',
        'signInUsername:onService:waitUntilRegistered:withCompletion:',
        'AAUIAccountConversionSignOutFlowControllerDelegate',
        'initWithHTTPResponse:data:mediaType:',
        '/setup/iosbuddy/loginDelegates',
        'photolibraryd',
        'calaccessd',
        'syncdefaultsd',
        'gamed',
        'icloudmailagent',
        'mstreamd',
        'CDPDFollowUpController',
        'postFollowUpItemForContext:error:',
        'AAFollowUpController',
        'postFollowUpWithIdentifier:forAccount:userInfo:completion:',
        'ACDAccountStore',
        'renewCredentialsForAccount:options:completion:',
        'AKAppleIDCodeGenerator',
        'generateLoginCode:',
        'FuxiC2CopyDecorateFn',
        'fuxi_url_is_icloud_for_proc',
        'X-Apple-Client-Info',
    ):
        need(needle in text, f'FuxiAppleID.mm missing {needle}')
    ani_text = read_text(DEVICE / 'package/fuxi-anisetted.mm')
    need('@"X-Apple-AMD-RINFO": @FUXI_ANI_DEFAULT_RINFO' in ani_text,
         'fuxi-anisetted.mm must advertise v1 FUXI_ANI_DEFAULT_RINFO (17106176) for Store AMD')
    for needle in (
        'apple_auth::ProfilePlatform::iphone',
        'X-Redwood-ADI-Platform',
        'X-Apple-I-Locale',
        'build_login_code_json',
        '"/login_code"',
        r'\"login_code\":true',
    ):
        need(needle in ani_text, f'fuxi-anisetted.mm missing {needle}')


def check_xnu_patch():
    text = read_text(XNU_PATCH)
    need('/System/Library/PrivateFrameworks/ApplePushService.framework/apsd' in text,
         'xnu patch missing /System/Library/PrivateFrameworks/ApplePushService.framework/apsd')
    for suffix in ('"/com.apple.sbd"', '"/EscrowSecurityAlert"', '"/ProtectedCloudKeySyncing"',
                   '"/photolibraryd"', '"/calaccessd"', '"/syncdefaultsd"', '"/gamed"',
                   '"/icloudmailagent"', '"/mstreamd"'):
        need(suffix in text, f'xnu patch missing {suffix}')


def check_conflict_markers():
    for path in CONFLICT_CHECKED:
        need('<<<<<<<' not in read_text(path), f'{path.name} contains conflict marker <<<<<<<')


def check_apsd_selectors():
    binary = next((path for path in APSD_BINARY_CANDIDATES if path.is_file()), None)
    if binary is None:
        print('SKIP .tmp/live-22g100-facts/apsd_22G100 not present; apsd selector strings not verified')
        return
    data = binary.read_bytes()
    for selector in APSD_SELECTORS:
        need(selector.encode() in data, f'apsd_22G100 missing selector {selector}')


def main():
    check_redwood_nacd()
    check_rw_apns_crypto()
    check_build_redwood()
    check_build_appleid()
    check_workflow()
    check_patch_0007()
    check_fuxi_appleid()
    check_xnu_patch()
    check_conflict_markers()
    check_apsd_selectors()
    print(f'PASS {CHECKS} checks')
    return 0


if __name__ == '__main__':
    sys.exit(main())
