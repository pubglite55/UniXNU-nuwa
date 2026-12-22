/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_IOKIT_IOLIB_H
#define STUB_IOKIT_IOLIB_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

typedef int32_t IOReturn;
typedef uint32_t IOOptionBits;
typedef uint64_t IOByteCount;
typedef uint64_t addr64_t;
typedef void *task_t;
typedef void *event_t;

static constexpr IOReturn kIOReturnSuccess = 0;
static constexpr IOOptionBits kIOMapAnywhere = 1u;
static constexpr IOOptionBits kIOMapInhibitCache = 2u;
static constexpr IOOptionBits kIODirectionInOut = 3u;
static constexpr IOOptionBits kIOMemoryPhysicallyContiguous = 4u;
static constexpr IOOptionBits kIOMemoryMapperNone = 8u;

extern task_t kernel_task;

void IODelay(uint32_t us);
void IOSleep(uint32_t ms);
void *IOMallocData(size_t sz);
void IOFreeData(void *p, size_t sz);
#endif
