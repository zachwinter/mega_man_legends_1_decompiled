#ifndef PC_CORO_H
#define PC_CORO_H

#include "common.h"

#include <stddef.h>

/* Coroutines for the kernel-thread HLE (docs/pc-port.md, "Kernel and events"). A coroutine is a native stack and the place a
 * function stopped on it; pc_coro_switch hands the one CPU from one coroutine to another, so exactly one runs at any time and
 * nothing is preempted. The game's threads are cooperative (a task runs until it calls ChangeTh back to the scheduler), which is
 * all this has to model.
 *
 * The backends live in src/pc/runtime/coro.c (the only code that knows the mechanism): POSIX ucontext on desktop, a hand-written
 * arm64 switch on iOS (ucontext is not reliable on arm64e devices), and a hand-written x86-64 switch on Windows. Under ASan the
 * switches carry the fiber annotations.
 *
 * pc_coro_main() is the coroutine of the host thread (the PS1 main thread); it needs no creation and cannot be destroyed. A
 * coroutine's entry is never called with arguments and must not return: a return is a loud failure (a kernel thread that returns
 * is undefined on the PS1 too). Destroying a coroutine that is suspended mid-function is supported: its frames never unwind (the
 * game's restart pattern abandons a thread that way), its stack is just freed. Single-threaded: call from one host thread. */
typedef struct PcCoro PcCoro;

/* the default stack of pc_coro_new(entry, 0): the PS1's stacks were 1-4 KiB, native (and sanitizer) frames are several times larger */
#define PC_CORO_STACK_SIZE (256 * 1024)

PcCoro *pc_coro_main(void);
PcCoro *pc_coro_current(void);

/* Creates a suspended coroutine that starts at `entry` on its first switch-to. `stack` bytes (rounded up to a page; 0 means
 * PC_CORO_STACK_SIZE) of a fresh mapping with an inaccessible guard page below it. A failure to map is loud (ps1_fatal). */
PcCoro *pc_coro_new(void (*entry)(void), size_t stack);

/* Suspends `from` (which must be the current coroutine) and runs `to`; returns when something switches back to `from`. Switching to
 * the current coroutine is a no-op. */
void pc_coro_switch(PcCoro *from, PcCoro *to);

/* Frees the stack and the record; the main coroutine cannot be destroyed (loud failure). Under ASan the coroutine's fake stack is
 * retired too (coro.c, san_retire), without running a single abandoned frame. Destroying the running coroutine is allowed: it is
 * marked and keeps running (its own stack cannot be freed under it) until its next pc_coro_switch, which never returns to it; the
 * coroutine switched to frees it, at once after that switch or at its first entry. A doomed coroutine cannot be switched to or
 * destroyed again (loud failures). */
void pc_coro_destroy(PcCoro *c);

/* Destroys every coroutine except the running one: what the atexit hook does with threads the game never closed; public so a test
 * can look at the resources before and after. */
void pc_coro_release_all(void);

/* The lowest usable byte of the stack (the guard page lies right below it), for the guard test; NULL for the main coroutine. */
const u8 *pc_coro_stack_low(const PcCoro *c);

/* One optional observer of coroutine lifetimes (m7-callmap1fix2: the call map's shadow stacks are keyed by the record's address): called
 * with each coroutine just before its record is freed (pc_coro_destroy, the reap of a doomed one, pc_coro_release_all), so state keyed by
 * that address is dropped before the address can be handed out again. It must not switch, create or destroy coroutines. NULL removes it. */
typedef void (*PcCoroFreeHook)(const PcCoro *c);
void pc_coro_set_free_hook(PcCoroFreeHook hook);

#endif /* PC_CORO_H */
