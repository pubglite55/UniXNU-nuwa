/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_IOKIT_IOMEMORYDESCRIPTOR_H
#define STUB_IOKIT_IOMEMORYDESCRIPTOR_H
#include <IOKit/IOLib.h>

class IOMemoryMap {
public:
    virtual ~IOMemoryMap() = default;
    virtual uint64_t getVirtualAddress() const = 0;
    virtual void release() = 0;
};
#endif
