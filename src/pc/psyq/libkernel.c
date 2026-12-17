/* The BIOS kernel calls the game makes (docs/pc-port.md, "Kernel and events"): threads (OpenTh, ChangeTh, CloseTh) as coroutines
 * (src/pc/runtime/coro.h), critical sections (EnterCriticalSection, ExitCriticalSection) as counters, and the event table (OpenEvent,
 * EnableEvent, DisableEvent, CloseEvent, TestEvent, DeliverEvent). Sources: the way the game calls them (the M7 study,
 * .team/m7-design-r1-report.md, A and B: counts and values measured in PCSX-Redux, nothing copied from it) and psx-spx for the handle
 * forms; values neither gives are marked [A].
 *
 * Threads: the game runs one scheduler (the program's main thread, handle 0xFF000000) and at most two more contexts; a task runs
 * until it calls ChangeTh back to the scheduler, the scheduler closes it (CloseTh) when the slot asks for a restart and opens the
 * new entry (OpenTh). The PS1 stack and gp arguments of OpenTh are recorded in the TCB and never used: the native stack is the
 * coroutine's. ChangeTh returns 1 on resume, on both sides (measured on the BIOS Redux loaded (probably SCPH-7001, not recorded)). The kernel block in ps1ram (kernel.h) is what the two game
 * functions that read the kernel area see: [0x108] the PCB, whose word 0 is the running thread's TCB, [0x110] the TCB table.
 *
 * Events: a table with no timing, each entry in one of the three EvCB states of psx-spx ("BIOS Event Functions", "Control Blocks"):
 * disabled (a new event, or after DisableEvent), busy (enabled, waiting) and ready (a no-callback event that happened, awaiting
 * TestEvent). Nothing delivers one yet (the libspu and memory card HLE do not exist), so a TestEvent returns 0, which is what the boot
 * rung measured. DeliverEvent is for them and for the tests. */
#include "psyq/libapi.h"

#include "coro.h"
#include "kernel.h"
#include "pc_log.h"
#include "runtime.h"

#include <string.h>

typedef struct {
    PcCoro *coro;
    int used;
} Thread;

typedef enum {
    EV_FREE,
    EV_DISABLED,       /* psx-spx EvCB status 0x1000: opened, not enabled (or disabled again) */
    EV_BUSY,           /* 0x2000: enabled, waiting for a delivery */
    EV_READY           /* 0x4000: a delivery happened and TestEvent has not taken it */
} EventState;

typedef struct {
    EventState state;
    u32 desc;
    u32 spec;
    u32 mode;
    s32 (*func)(void);
} Event;

#define EVENT_MODE_CALLBACK 0x1000     /* psx-spx: EvMdINTR, the function is called; the event never becomes ready */
#define EVENT_MODE_FLAG 0x2000         /* EvMdNOINTR: the event becomes ready, TestEvent takes it */

static Thread threads[PC_KERNEL_THREADS];
static u32 current;                    /* the index of the running thread */
static Event events[PC_KERNEL_EVENTS];
static s32 cs_depth;

static PcPcb *pcb(void) {
    return MEMMAP_PTR(PS1_KERNEL_BLOCK);
}

static u32 *kvar(u32 off) {
    return (u32 *)(ps1ram + off);
}

PcTcb *pc_kernel_tcb(u32 i) {
    if (i >= PC_KERNEL_THREADS) {
        ps1_fatal("pc_kernel_tcb: thread index %u out of range", i);
    }
    return PS1_P(PcTcb, pc_kernel_tcb_addr(i));
}

u32 pc_kernel_tcb_addr(u32 i) {
    return *kvar(PS1_KVAR_TCB) + i * PC_KERNEL_TCB_SIZE;
}

u32 pc_kernel_current_thread(void) {
    return TH_HANDLE(current);
}

s32 pc_kernel_critical_depth(void) {
    return cs_depth;
}

void pc_kernel_init(void) {
    u32 i;

    if (current != 0) {
        ps1_fatal("pc_kernel_init: called from a thread other than the main one");
    }
    for (i = 1; i < PC_KERNEL_THREADS; i++) {
        if (threads[i].used) {
            pc_coro_destroy(threads[i].coro);
        }
    }
    memset(threads, 0, sizeof(threads));
    memset(events, 0, sizeof(events));
    cs_depth = 0;
    memset(pcb(), 0, PC_KERNEL_BLOCK_SIZE);
    *kvar(PS1_KVAR_PCB) = PS1_KERNEL_BLOCK;
    *kvar(PS1_KVAR_TCB) = PS1_KERNEL_BLOCK + (u32)sizeof(PcPcb);
    for (i = 0; i < PC_KERNEL_THREADS; i++) {
        pc_kernel_tcb(i)->status = i == 0 ? PC_TCB_IN_USE : PC_TCB_FREE;
    }
    threads[0].coro = pc_coro_main();
    threads[0].used = 1;
    pcb()->current_tcb = pc_kernel_tcb_addr(0);
}

static u32 thread_index(u32 handle, const char *call) {
    u32 i = handle - TH_HANDLE(0);

    if (i >= PC_KERNEL_THREADS || !threads[i].used) {
        ps1_fatal("%s: 0x%08X is not an open thread (pc_kernel_init not called?)", call, handle);
    }
    return i;
}

/* The lowest free TCB takes it (a restart, CloseTh then OpenTh on the same slot, gets the same handle again [A]); a full table is a
 * loud failure. Only the fields the call owns change: status, and the gp and sp the caller passes (the PS1 values: recorded, never
 * used); everything else the game wrote to the TCB first, SR above all (Thread_init_slots sets it before any thread is opened), stays, as
 * psx-spx has it (OpenTh leaves SR alone). The thread's entry (the TCB's saved pc) is not stored: it is a native pointer here (R4). */
u32 OpenTh(void (*entry)(void), u32 sp, u32 gp) {
    /* R4: `entry` is a native function pointer here; a thread entry the asm-era code reads from a ps1ram table is a u32 and goes
     * through PS1_FN (pc_ps1_fn) at that call site, when the table exists (docs/pc-data-model.md, "Callbacks and resident targets") */
    PcTcb *t;
    u32 i;

    for (i = 1; i < PC_KERNEL_THREADS && threads[i].used; i++) {
    }
    if (i == PC_KERNEL_THREADS) {
        ps1_fatal("OpenTh: no free thread control block (the game's table holds %d threads)", PC_KERNEL_THREADS);
    }
    if (i == current) {
        /* [A] the running thread closed itself and has not yet switched away: its TCB is free and the next ChangeTh saves the
         * context into it, over the thread this call would open there; undefined on the real kernel, so loud here */
        ps1_fatal("OpenTh: the TCB of the running thread (closed, not yet switched away) would be reopened");
    }
    threads[i].coro = pc_coro_new(entry, 0);
    threads[i].used = 1;
    t = pc_kernel_tcb(i);
    t->status = PC_TCB_IN_USE;
    t->reg[28] = gp;
    t->reg[29] = sp;
    PC_LOG_INFO("thread", "OpenTh: slot=%u handle=0x%08X entry=%p sp=0x%08X gp=0x%08X", i, (unsigned)TH_HANDLE(i),
                (void *)entry, (unsigned)sp, (unsigned)gp);
    return TH_HANDLE(i);
}

/* Runs the thread `handle` until something switches back; returns 1 when this thread is resumed. A thread's first run starts its entry
 * function from the top. */
s32 ChangeTh(u32 handle) {
    u32 to = thread_index(handle, "ChangeTh");
    PcCoro *from = pc_coro_current();
    static u32 switch_seen_bits;

    if (threads[to].coro != from) {
        int first = to < 32u && (switch_seen_bits & (1u << to)) == 0u;
        if (first) switch_seen_bits |= 1u << to;
        PC_LOG_DEBUG("thread", "ChangeTh: from=%u to=%u first=%d", current, to, first);
        if (first) {
            PC_LOG_INFO("thread", "ChangeTh: first switch to slot=%u handle=0x%08X", to, (unsigned)handle);
        }
        current = to;
        pcb()->current_tcb = pc_kernel_tcb_addr(to);
        pc_coro_switch(from, threads[to].coro);
        PC_LOG_DEBUG("thread", "ChangeTh: resumed in slot=%u requested=0x%08X", current, (unsigned)handle);
    }
    return 1;
}

/* Frees a thread; its frames never unwind (the restart pattern abandons a thread suspended mid-function). Only the status changes
 * (psx-spx: the TCB is marked free); the other words, SR included, stay. Returns 1 [psx-spx: also for a handle already closed; the
 * self-close case below is also [M] on the BIOS Redux loaded (probably SCPH-7001, not recorded)]. The main thread cannot be closed. A CloseTh on a handle that is not open (already
 * closed, never opened) is an explicit HLE restriction: psx-spx has the real call return 1 there, the HLE stops loudly.
 *
 * The running thread can close itself (the game's Thread_exit does: CloseTh on its own handle, ExitCriticalSection, ChangeTh to the
 * main thread). Measured on the BIOS Redux loaded (probably SCPH-7001, not recorded) on that call: it returns 1, the TCB's status is free (0x1000) at once, and the PCB's current
 * pointer stays on the closed TCB until the ChangeTh. Here the slot is free at once the same way, while the coroutine runs on (its
 * stack cannot be freed under it): pc_coro_destroy marks it and the coroutine switched to by the next ChangeTh frees it. `current`
 * keeps the closed thread's index until then. */
s32 CloseTh(u32 handle) {
    u32 i = thread_index(handle, "CloseTh");

    if (i == 0) {
        ps1_fatal("CloseTh: the main thread (0x%08X) cannot be closed", handle);
    }
    PC_LOG_DEBUG("thread", "CloseTh: slot=%u handle=0x%08X", i, (unsigned)handle);
    pc_coro_destroy(threads[i].coro);
    memset(&threads[i], 0, sizeof(threads[i]));
    pc_kernel_tcb(i)->status = PC_TCB_FREE;
    return 1;
}

/* Returns 1 if no section was open (the real call reports whether interrupts were on [A]: the game ignores it), else 0. */
s32 EnterCriticalSection(void) {
    return cs_depth++ == 0;
}

void ExitCriticalSection(void) {
    cs_depth--;
}

static Event *event_of(s32 handle, const char *call) {
    u32 i = (u32)handle - PC_KERNEL_EVENT_BASE;

    if (i >= PC_KERNEL_EVENTS || events[i].state == EV_FREE) {
        ps1_fatal("%s: 0x%08X is not an open event", call, (u32)handle);
    }
    return &events[i];
}

/* The lowest free entry takes it, so the memory card's 8 events after the exception event get consecutive handles. A new event is
 * disabled (EnableEvent starts it). */
s32 OpenEvent(u32 desc, u32 spec, u32 mode, s32 (*func)(void)) {
    /* R4: `func` is native here, as in OpenTh */
    u32 i;

    for (i = 0; i < PC_KERNEL_EVENTS && events[i].state != EV_FREE; i++) {
    }
    if (i == PC_KERNEL_EVENTS) {
        ps1_fatal("OpenEvent: all %d events are open", PC_KERNEL_EVENTS);
    }
    events[i].state = EV_DISABLED;
    events[i].desc = desc;
    events[i].spec = spec;
    events[i].mode = mode;
    events[i].func = func;
    return (s32)(PC_KERNEL_EVENT_BASE + i);
}

/* Enabling makes the event busy: a delivery that happened earlier is forgotten (psx-spx: EnableEvent sets the status to 0x2000). */
s32 EnableEvent(s32 event) {
    event_of(event, "EnableEvent")->state = EV_BUSY;
    return 1;
}

s32 DisableEvent(s32 event) {
    event_of(event, "DisableEvent")->state = EV_DISABLED;
    return 1;
}

s32 CloseEvent(s32 event) {
    memset(event_of(event, "CloseEvent"), 0, sizeof(Event));
    return 1;
}

/* 1 if the event is ready, and it is busy again; 0 for every other state (a disabled event never reports). */
s32 TestEvent(s32 event) {
    Event *e = event_of(event, "TestEvent");

    if (e->state != EV_READY) {
        return 0;
    }
    e->state = EV_BUSY;
    return 1;
}

/* Every busy event of the same class and spec (psx-spx's rule; a disabled, ready or closed one is left as it is): in callback mode
 * (0x1000) the function is called, if there is one, and the event stays busy (a callback event is never ready); in flag mode
 * (0x2000) it becomes ready. [A: another mode value does nothing; the game uses only these two.] */
void DeliverEvent(u32 desc, u32 spec) {
    u32 i;

    for (i = 0; i < PC_KERNEL_EVENTS; i++) {
        Event *e = &events[i];

        if (e->state != EV_BUSY || e->desc != desc || e->spec != spec) {
            continue;
        }
        if (e->mode == EVENT_MODE_CALLBACK) {
            if (e->func != NULL) {
                e->func();
            }
        } else if (e->mode == EVENT_MODE_FLAG) {
            e->state = EV_READY;
        }
    }
}

/* B(20h) UnDeliverEvent (psx-spx, "BIOS Event Functions": "undelivers all events that are enabled/ready, and that have mode=2000h, and that
 * have the specified class and spec values. Undeliver means that the events are marked as enabled/busy"; no return value is documented). Every
 * ready flag-mode event of that class and spec becomes busy again; a busy one stays busy, a disabled or closed one and a callback-mode one
 * are left as they are. The memory-card BIOS makes these calls itself (libcard.c): through the vector for the software class, internally
 * for the hardware class (docs/pc-card.md, "T3: operation model and HLE"); the internal one is pc_kernel_undeliver_internal, the same
 * routine for a caller that is not the game. */
void pc_kernel_undeliver_internal(u32 desc, u32 spec) {
    u32 i;

    for (i = 0; i < PC_KERNEL_EVENTS; i++) {
        Event *e = &events[i];

        if (e->state == EV_READY && e->desc == desc && e->spec == spec && e->mode == EVENT_MODE_FLAG) {
            e->state = EV_BUSY;
        }
    }
}

void UnDeliverEvent(u32 desc, u32 spec) {
    pc_kernel_undeliver_internal(desc, spec);
}

/* [M] The BIOS random generator (docs/pc-port.md, "BIOS random generator"). psx-spx ("BIOS Misc Functions"): rand advances the generator as
 * x = x * 41C64E6Dh + 3039h and returns the 15 bit value (x / 10000h) AND 7FFFh; srand changes the current 32 bit value. Measured against PCSX-Redux
 * running this checkout's Scph7001.bin (SCPH-7001 US; tools/pc/redux_rand.py, black box: the results of the calls only): 14 cases, 64 + 11 x 40
 * + 16 + 1 rand results, every one equal to this formula. psx-spx is silent about the value the generator holds when a program starts; that BIOS
 * holds 0x00AFB97F (bit 31 is unobservable: it never reaches an output bit), independent of the time since the start (the first 64 results
 * after a 100,000,000 iteration delay are the same), and the game's own first rand() in a boot from the disc image returns the first value of
 * that sequence (`redux_rand.py --game`: 27 calls in the boot smoke, all on it): that is the start value here. (OpenBIOS, `--bios`, starts at 0
 * and agrees on the formula; it is not the machine the game ran on.) */
static u32 rand_state = PC_RAND_SEED_INITIAL;
static u32 rand_calls;

u32 psyq_rand_calls(void) {
    return rand_calls;
}

int psyq_rand(void) {
    rand_calls++;
    rand_state = rand_state * 0x41C64E6Du + 0x3039u;
    return (int)((rand_state >> 16) & 0x7FFF);
}

void psyq_srand(u32 seed) {
    rand_state = seed;
}
