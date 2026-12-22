/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_IOKIT_IOLOCKS_H
#define STUB_IOKIT_IOLOCKS_H
struct IOLock;
IOLock *IOLockAlloc(void);
void IOLockFree(IOLock *lk);
void IOLockLock(IOLock *lk);
void IOLockUnlock(IOLock *lk);
#endif
