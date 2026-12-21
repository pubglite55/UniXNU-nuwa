/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STUB_KERN_SCHED_PRIM_H
#define STUB_KERN_SCHED_PRIM_H
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <stdint.h>
typedef int wait_interrupt_t;
typedef int wait_result_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_CONTINUE_NULL ((thread_continue_t)0)
void thread_wakeup(event_t event);
wait_result_t assert_wait_timeout(event_t event, wait_interrupt_t interruptible,
                                  uint32_t interval, uint32_t scale_factor);
kern_return_t thread_wakeup_thread(event_t event, thread_t thread);
wait_result_t thread_block(thread_continue_t continuation);
thread_t current_thread(void);
#endif
