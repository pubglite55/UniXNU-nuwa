/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_IOKIT_IODEVICEMEMORY_H
#define STUB_IOKIT_IODEVICEMEMORY_H
#include <IOKit/IOMemoryDescriptor.h>

class IODeviceMemory {
public:
    virtual ~IODeviceMemory() = default;
    static IODeviceMemory *withRange(uint64_t address, size_t length);
    virtual IOMemoryMap *map(IOOptionBits options) = 0;
    virtual void release() = 0;
};
#endif
