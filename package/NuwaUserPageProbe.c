// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Standalone Darwin process diagnostic. No special privileges, kernel probe, or device-wide inference.
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>

static void print_page(const char *name, long long value)
{
    printf(",\"%s\":", name);
    if (value > 0) printf("%lld", value);
    else fputs("null", stdout);
}

int main(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "--expect") || (strcmp(argv[2], "4096") && strcmp(argv[2], "16384"))) {
        fputs("usage: NuwaUserPageProbe --expect 4096|16384\n", stderr);
        return 2;
    }
    const int expected = !strcmp(argv[2], "4096") ? 4096 : 16384;
    const int libc_page = getpagesize();
    const long posix_page = sysconf(_SC_PAGESIZE);
    // XNU 11417 kern_mib.c: sysctl_pagesize returns a quad for the calling task's VM map.
    long long hw_page = 0;
    size_t length = sizeof hw_page;
    if (sysctlbyname("hw.pagesize", &hw_page, &length, NULL, 0) || length != sizeof hw_page) hw_page = 0;
    const int measured = (libc_page == 4096 || libc_page == 16384) && libc_page == posix_page &&
                         libc_page == hw_page ? libc_page : 0;
    const int ok = measured == expected;
    printf("{\"scope\":\"current_process\",\"ok\":%s,\"expected_user_page\":%d", ok ? "true" : "false", expected);
    print_page("getpagesize", libc_page);
    print_page("sysconf", posix_page);
    print_page("hw.pagesize", hw_page);
    print_page("runtime_user_page", measured);
    puts("}");
    return ok ? 0 : 1;
}
