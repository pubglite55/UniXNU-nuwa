/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_IOKIT_IOBUFFERMEMORYDESCRIPTOR_H
#define STUB_IOKIT_IOBUFFERMEMORYDESCRIPTOR_H
#include <IOKit/IOMemoryDescriptor.h>

class IOBufferMemoryDescriptor {
public:
    virtual ~IOBufferMemoryDescriptor() = default;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(task_t task, IOOptionBits options,
                                                              size_t capacity, uint64_t physicalMask);
    virtual IOReturn prepare() = 0;
    virtual void complete() = 0;
    virtual addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *length, IOOptionBits options) = 0;
    virtual IOMemoryMap *createMappingInTask(task_t intoTask, uint64_t atAddress, IOOptionBits options) = 0;
    virtual void release() = 0;
};
#endif
