# FairPlay hooks 22G100 selector & integration audit

Scope: local 22G100 Mach-O samples, current Nuwa hooks, and contract with `redwood_fpd`.

## Binary evidence

Observed files:
- `.tmp/dbg3705933/appstored` (arm64e Mach-O, 6,427,403 bytes)
- `.tmp/dbg3705933/installd` (arm64e Mach-O, 746,699 bytes)
- `.tmp/sym-22g100/dsc/dyld_shared_cache_arm64e*` (69 cache pieces)
- `.tmp/22g100-bins` was empty.

### Confirmed appstored Objective-C metadata
- `AppInstallDownloadTask -main`: `v16@0:8`
- `AppInstallInstallTask -main`: `v16@0:8`
- `AppInstallDownloadTask` inherits `Task`; `Task -mainWithCompletionHandler:` is **not** the target method. Its method table has `main`, not `mainWithCompletionHandler:`. `AppInstallInstallTask` likewise has `main`.
- `AMSDevice`, `AMSUserAgent`, `AMSURLRequestEncoder`, and `deviceGUID` strings occur in the sample. These strings establish presence only; complete class/method ABI mapping is not done.
- `AMSEncodedBuy`, `ClonedAppStoreBuy`, `BagService`, `lastBagNoAsyncBlocking`, and appstored `mainWithCompletionHandler:` were not found as corresponding appstored class/method metadata in the sample.

### Confirmed installd Objective-C metadata
- `MIInstallableBundle -finalizeInstallationWithError:`: `B24@0:8^@16`
- `MIInstallableBundle -isPlaceholderInstall`: `B16@0:8`
- `MIInstallableBundle -_validateSinfsWithError:`: `B24@0:8^@16`
- `MIExecutableBundle` is not defined in the `installd` executable’s class list.
- `validateSinfWithError:` appears in the split dyld shared-cache strings, but class ownership and method encoding have not been resolved from that cache. Hooking it in the installer dylib remains gated by runtime class/encoding check.
- `MIInstallerErrorDomain` is present as a string, but codes 120/174 were not mapped from this binary.

The samples reside under `.tmp/dbg3705933`; the accompanying sample/source note identifies the device as 3705933 on 22G100. Treat details not directly present in the binary artifacts above as `[待实机验证]` rather than fully validated.

## Existing hook ownership and non-overlap

`package/FuxiAppleID.mm` already swizzles Apple ID, Anisette, Bag shim, FairPlay UA, AMS Mescal, `AMSURLRequestEncoder enableRemoteSecuritySigning`, URL sessions, storefront/account and related Apple ID paths. The new store dylib does not install Mescal or the existing AMS encoder signing method.

`package/NuwaAppSync.m` swizzles `MICodeSigningVerifier` and `FBSSignatureValidationService` paths for ad-hoc signing/application-identifier handling. The new installer source does not replace those selector targets and scopes its intended MI behavior to FairPlay class selectors.

## IPC contract with redwood_fpd

- Host/port: `127.0.0.1:19837`
- State directory: `/private/var/db/fuxi-redwood-adi/fairplay`
- Armed marker: `/private/var/db/fuxi-redwood-adi/fairplay/.rw_fpdec_armed`
- Auto-enroll: `POST /v1/fairplay/auto_enroll`; JSON includes `dsid` and exactly one of `keybag_b64` or `keybag_path`, optional `hw_hex` and `force`.
- Decrypt: `POST /v1/fairplay/decrypt`; JSON `{ "bundle": "/private/var/containers/Bundle/Application/<UUID>/<Name>.app" }` (handler also accepts `path`).
- SINF handoff path: `/private/var/tmp/rw_sinf_<itemId>.bin`
- Marker fallback: `/private/var/containers/Bundle/Application/.rw_fpdec_req_<pid>_<seq>`, contents are the normalized `.app` path; daemon deletes it after processing.
- All injected-process socket calls use blocking `connect`/`send`/`recv` with `SO_RCVTIMEO` and `SO_SNDTIMEO`; no `poll()` or `select()`.

## Injection target delta

Append separate `libNuwaFairPlayStore.dylib` routing to only:
- `/System/Library/PrivateFrameworks/AppStoreDaemon.framework/Support/appstored`
- `/Applications/AppStore.app/AppStore`

Append separate `libNuwaFairPlayInstall.dylib` routing to only:
- `/usr/libexec/installd`
- `/System/Library/PrivateFrameworks/MobileInstallation.framework/Support/MobileInstallationHelperService` `[待实机验证 exact executable path]`
- `/System/Library/PrivateFrameworks/InstallCoordination.framework/Support/installcoordinationd` `[待实机验证 exact executable path]`

Use distinct dylib paths in the existing compatibility injection mechanism; do not change the Fuxi dylib’s target list. Before adding target routes, verify exact executable paths in the 22G100 launchd metadata/system image.

## Build flags for integration

Use the repo’s `build-appleid-userspace.py`/`build-redwood-nacd.py` conventions:

```text
xcrun clang++ -target arm64e-apple-ios18.0 -isysroot <iphoneos-sdk> \
  -dynamiclib -std=c++20 -O2 -g0 -Wall -Wextra -fobjc-arc \
  -Wl,-not_for_dyld_shared_cache \
  -install_name /usr/lib/libNuwaFairPlayStore.dylib \
  package/NuwaFairPlayStore.mm -framework Foundation -o libNuwaFairPlayStore.dylib

xcrun clang -target arm64e-apple-ios18.0 -isysroot <iphoneos-sdk> \
  -dynamiclib -std=c11 -O2 -g0 -Wall -Wextra \
  -Wl,-not_for_dyld_shared_cache \
  -install_name /usr/lib/libNuwaFairPlayInstall.dylib \
  package/NuwaFairPlayInstall.m -framework Foundation -o libNuwaFairPlayInstall.dylib
```

Sign each with the established ad-hoc `codesign --force --sign - --pagesize 4096 --identifier <unique-id>` step and verify strict signature. Do not claim these Apple-targeted sources were compiled on this Windows host.

## Implemented vs. gated

- Host-tested pure-C policy: Variant rewrite decision, bounded SINF LRU/path checks, auto-enroll JSON construction, retry schedule, marker format/wait caps, optional D64AP identity helper, blocking loopback HTTP.
- Store dylib currently hooks only verified task `main` selectors, captures SINF, attempts auto-enroll only if task properties contain explicit keybag data/path and DSID. `AMSEncodedBuy`/Bag bootstrap/Variant A-to-B rewrite is gated pending exact 22G100 AMS selectors, object properties, and metadata ABI.
- Install dylib currently has exact runtime encoding guards and calls finalize only for armed installs with `SC_Info`. `validateSinfWithError:` is also runtime-gated and not shown in this installd class list; its 22G100 ownership/ABI needs further cache mapping before treating it as validated.
- Success of the Windows host suite does not verify Apple SDK compilation, 22G100 runtime behavior, `MIInstallerErrorDomain` 120/174 semantics, or installation target paths.
