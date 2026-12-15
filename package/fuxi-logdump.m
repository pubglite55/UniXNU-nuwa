// SPDX-License-Identifier: MIT
// nuwa iOS 18.6.2 (22G100) / iOS 27 log dump, adapted from UniXNU-fuxi package/fuxi-logdump.m.
//
// Follows LoggingSupport's live os_activity_stream on qcom-usb-debug=1 diagnostic builds and
// prints critical/error/fault "FXLOG" lines for key system daemons to /dev/console (rate limited,
// no disk writes, INFO/DEBUG omitted to keep boot overhead minimal).
// Optional: /private/var/ngpu/etc/logdump/processes.txt, one process name (or path part) per line,
// replaces the built-in list.
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <time.h>

typedef struct fx_stream_entry {
    uint32_t type;
    int32_t pid;
    uint64_t proc_id;
    uint64_t word16;
    uint64_t word24;
    uint64_t word32;
    uint64_t word40;
    uint64_t word48;
    uint64_t word56;
    uint8_t rest[];
} fx_stream_entry;
typedef bool (^fx_stream_block)(fx_stream_entry *entry, int error);

static const char *const kDefaultProcesses[] = {
    "audiomxd", "VirtualAudio", "mediaserverd",
    "hapticd", "mediaplaybackd", "AudioConverterService", "voicememod",
    "cameracaptured", "Camera", "Files", "Weather", "backboardd",
    "SpringBoard", "bluetoothd", "wifid", "wifip2pd",
    "Journal", "Podcasts", "MobileStore", "AppStore", "Freeform", "Translate",
    "Setup", "budd", "mobileactivationd", "purplebuddy",
    "akd", "Preferences", "accountsd", "appleaccountd",
    "amsaccountsd", "adid", "absd", "fuxi-anisetted", "fairplayd.H2",
};
static char gProcesses[64][48];
static unsigned gProcessCount;

static void loadProcesses(void)
{
    FILE *f = fopen("/private/var/ngpu/etc/logdump/processes.txt", "r");
    char line[64];
    while (f && fgets(line, sizeof line, f) && gProcessCount < 64) {
        line[strcspn(line, "\r\n#")] = 0;
        if (line[0]) strlcpy(gProcesses[gProcessCount++], line, sizeof gProcesses[0]);
    }
    if (f) fclose(f);
    if (gProcessCount) return;
    for (unsigned i = 0; i < sizeof kDefaultProcesses / sizeof kDefaultProcesses[0] && i < 64; ++i)
        strlcpy(gProcesses[gProcessCount++], kDefaultProcesses[i], sizeof gProcesses[0]);
}

static bool plausible(uint64_t p)
{
    return p >= 0x100000000ULL && p < 0x1000000000ULL;
}

static const char *imagePath(const fx_stream_entry *e, size_t *messageOffset)
{
    static const size_t at[] = {28, 20, 40, 32};
    for (unsigned k = 0; k < 4; ++k) {
        uint64_t p;
        memcpy(&p, (const uint8_t *)e + at[k], 8);
        if (plausible(p) && *(const char *)(uintptr_t)p == '/') {
            *messageOffset = at[k] + 24;
            return (const char *)(uintptr_t)p;
        }
    }
    return NULL;
}

static bool wanted(const char *path)
{
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    for (unsigned i = 0; i < gProcessCount; ++i) {
        if (!strcmp(name, gProcesses[i])) return true;
        if (strchr(gProcesses[i], '/') && strstr(path, gProcesses[i])) return true;
    }
    return false;
}

static bool noisy(const char *text)
{
    static const char *const skip[] = {
        "MediaSafetyNet", "runningboardd", "Decoded RBSProcessHandle",
        "Received state update", "Update skipped", "Hit the server",
        "CFPrefsManagedSource", "Update delivered for", "Country code",
        "country code", "Ping timer fired", "IOPowerSources",
        "com.apple.iokit.powerdxpc", "Monitoring process with pid",
        "Updating configuration of monitor", "Successfully synced configuration",
        "VirtualAudio_PlugIn.mm:5943", "VirtualAudio_PlugIn.mm:6300", "VirtualAudio_PlugIn.mm:6303",
        "Checking whether the alternate", "Alternate device specification",
        "Creating alternate vad specification",
        "HALS_IOStreamDSP.cpp:756", "HALS_IOStreamDSP.cpp:642",
        "BindingEvaluator::CreateWithBundleInfo", "Truncating a list of bindings",
        "Successfully built alternate concrete route", "Alt VAD type", "Attempt ActivateFor",
        "Using cached colistening", "Applying PolicyMute",
        "nw_", "CFPrefs", "CloudKit", "APSConnection", "CKErrorDomain",
        "Transaction created", "Transaction released", "rtaid::Manager",
        "MXAccessor.mm", "AudioSessionServerImpCommon.mm", "CMSMDebugUtility",
        "Evaluating dispatch of UIEvent", "Sending UIEvent", "CADisplayLink",
        "Reloading input views", "FigPlayMonitor", "MX_SystemStatus",
        "MX_RunningBoardServices", "DetectorNode.cpp", "Detector.cpp",
        "SpatializationManager", "SessionCore_NotificationHandlers",
        "AVAudioSessionCallbackDispatcher", "SessionMap.mm",
        "AVAudioSessionCachingUtils", "Recording audio file exists",
        "AudioSessionClock", "audioSessionClock_GetAnchorTime",
        "Sampling value:", "Flush manager", "personaAttributesForPersonaType",
        "Current reporterIDs", "Destroying reporter", "Stopping reporter",
        "Sending message. { reporterID=",
    };
    for (unsigned i = 0; i < sizeof skip / sizeof skip[0]; ++i)
        if (strstr(text, skip[i])) return true;
    return false;
}

static bool urgent(const char *text)
{
    static const char *const words[] = {
        "rror", "ail", "fault", "ault", "denied", "Denied", "nvalid", "nable to", "annot",
        "imeout", "imed out", "rejected", "not allowed", "unsupported", "nsupported",
        "EXCEPTION", "Exception", "Terminating", "unrecognized", "ASSERTION", "PRECONDITION", "CAException", "ExceptionBarrier",
        "Could not", "Unknown product", "Initial route", "SubPort", "ssrc",
        "ShengAudio:", "19.2MHz", "AHSFirmwareReadyNotifier",
        "AQMEIO", "AudioQueue", "-66681", "StartIO", "StartInput",
        "DigitalMic", "PlayAndRecord", "ClientEntry.mm:921", "SynthOutput.mm:725",
        "fuxi-camera-hal", "ISPCapture", "ISP.mediacapture", "BWFigCapture", "FigCapture",
        "[fuxi-metal-refuse]", "native-metal:", "protection",
        "Activation", "activation", "Buddy", "buddy", "Setup", "Passcode", "passcode", "Biometric", "Pearl", "Keybag",
        "FuxiAppleID", "AARequest", "AAResponse", "AAAbsintheSigner", "AKURLSessHdrs", "AKSessionHeaders",
        "AKAnisette", "AIASSession", "WireReq", "fuxi-anisetted", "anisette", "AuthKit", "AppleAccount", "GrandSlam",
        "AKAuthentication", "authkit", "fairplay",
        "PencilKit", "InstalledApps", "SettingsHost", "AppSystemSettings",
        "AMSBag", "AMSError", "Journaling", "Moments", "Freeform", "Podcasts", "MobileStore", "Translate",
    };
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
        if (strstr(text, words[i])) return true;
    return false;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    @autoreleasepool {
        char bootargs[1024] = {0};
        size_t bootargs_len = sizeof(bootargs) - 1;
        if (sysctlbyname("kern.bootargs", bootargs, &bootargs_len, NULL, 0) != 0 ||
            !strstr(bootargs, "qcom-usb-debug=1")) {
            return 0;
        }
        const int console = open("/dev/console", O_WRONLY | O_NOCTTY);
        if (console >= 0) {
            dup2(console, 1);
            dup2(console, 2);
            if (console > 2) close(console);
        }
        setvbuf(stdout, NULL, _IOLBF, 0);
        loadProcesses();
        void *ls = dlopen("/System/Library/PrivateFrameworks/LoggingSupport.framework/LoggingSupport", RTLD_NOW);
        void *(*forPid)(pid_t, uint32_t, fx_stream_block) =
            ls ? (void *(*)(pid_t, uint32_t, fx_stream_block))dlsym(ls, "os_activity_stream_for_pid") : NULL;
        void (*resume)(void *) = ls ? (void (*)(void *))dlsym(ls, "os_activity_stream_resume") : NULL;
        char *(*formatted)(void *) = ls ? (char *(*)(void *))dlsym(ls, "os_log_copy_formatted_message") : NULL;
        printf("FXLOG start: LoggingSupport %d stream %d resume %d format %d processes %u (default/error/fault only)\n",
               ls != NULL, forPid != NULL, resume != NULL, formatted != NULL, gProcessCount);
        if (!forPid || !resume || !formatted) { sleep(3600); return 1; }
        static double windowStart;
        static unsigned windowLines, dropped, seen, kept, printed;
        const double started = now();
        void *stream = forPid(-1, 0, ^bool(fx_stream_entry *entry, int error) {
            if (error || !entry) return true;
            if (entry->type != 0x400 && entry->type != 0x480) return true;
            size_t offset = 0;
            const char *path = imagePath(entry, &offset);
            if (!path) return true;
            ++seen;
            if (!wanted(path)) return true;
            const char *name = strrchr(path, '/');
            name = name ? name + 1 : path;
            char *text = formatted((uint8_t *)entry + offset);
            if (!text) return true;
            ++kept;
            if (!noisy(text) && urgent(text)) {
                const double t = now();
                const double at = t - started;
                if (t - windowStart >= 1.0) {
                    if (dropped) printf("FXLOG %9.3f (%u critical lines throttled)\n", at, dropped);
                    windowStart = t; windowLines = 0; dropped = 0;
                }
                if (windowLines < 60u) {
                    ++windowLines;
                    ++printed;
                    printf("FXLOG %9.3f %s[%d] %.420s\n", at, name, entry->pid, text);
                } else {
                    ++dropped;
                }
            }
            free(text);
            return true;
        });
        printf("FXLOG stream %s\n", stream ? "open" : "failed");
        if (!stream) { sleep(3600); return 1; }
        resume(stream);
        for (;;) {
            sleep(300);
            printf("FXLOG status: seen %u kept %u printed %u\n", seen, kept, printed);
        }
    }
}
