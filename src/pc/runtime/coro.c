/* Coroutines (src/pc/runtime/coro.h; docs/pc-port.md, "Kernel and events"). The file has three parts: the bookkeeping (the records, the
 * stacks, the atexit walk), the sanitizer annotations, and the one backend section, which is the only place that knows the
 * mechanism (pc_be_prepare, pc_be_swap, the main context): ucontext on desktop POSIX, a hand-written arm64 switch on iOS (where
 * ucontext/makecontext/swapcontext does not reliably enter a coroutine on arm64e devices), and a hand-written x86-64 Windows
 * switch (MinGW-w64, docs/pc-windows.md). Each backend runs on the same guarded stack; none depends on OS fibers, which own
 * their stacks (no guard page or stack bounds of ours to check). PC_IOS is set by tools/pc/configure_pc.py for both iOS slices. */
#if defined(__APPLE__)
/* Darwin hides <ucontext.h> behind _XOPEN_SOURCE; keep the BSD/Darwin mmap names (MAP_ANON, MAP_ANONYMOUS) as well. */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#endif
#if defined(PC_IOS) && (defined(__arm64__) || defined(__aarch64__))
#define PC_CORO_ARM64_IOS 1
#endif

#include "coro.h"

#include "runtime.h"
#ifdef PC_CORO_ARM64_IOS
#include "pc_log.h"
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include "../win/stack_map_win.h"
#else
#include <sys/mman.h>
#ifndef PC_CORO_ARM64_IOS
#include <ucontext.h>
#endif
#include <unistd.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef MAP_STACK
#define MAP_STACK 0       /* Darwin has MAP_ANON only; the guard page is mprotect'ed separately */
#endif
#endif

#if defined(__SANITIZE_ADDRESS__)
#define PC_CORO_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PC_CORO_ASAN 1
#endif
#endif

#ifdef PC_CORO_ASAN
#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
#endif

struct PcCoro {
    PcCoro *prev, *next;       /* every live coroutine but the main one, for the atexit walk */
    int is_main;
    int doomed;                /* destroyed while running: its stack is freed after the switch away from it (reap) */
    void (*entry)(void);
    u8 *map;                   /* the mapping: the guard page, then the stack */
    size_t map_size;
    u8 *stack;                 /* the usable part */
    size_t stack_size;
#ifdef _WIN32
    void *sp;                  /* backend: the saved stack pointer of a suspended coroutine (its frame: pc_win_swap) */
    uint64_t teb_base, teb_limit, teb_dealloc;   /* backend: its TEB stack bounds (gs:0x08, gs:0x10, gs:0x1478) while suspended */
#elif defined(PC_CORO_ARM64_IOS)
    void *sp;                  /* backend: the saved stack pointer of a suspended coroutine (its frame: pc_arm_swap) */
#else
    ucontext_t uc;             /* backend */
#endif
    void *fake;                /* ASan: the fake stack saved while this coroutine is suspended */
    const void *bottom;        /* ASan: this coroutine's stack bounds (the main one's are learnt at its first switch away) */
    size_t size;
};

static PcCoro main_coro = {.is_main = 1};
static PcCoro *current = &main_coro;
static PcCoro *live;            /* the list head */
static PcCoro *switching_from;  /* set around a swap: the coroutine that called pc_coro_switch */
static PcCoro *reap_pending;    /* a doomed coroutine that has just been left for good: freed by whoever runs next */
static int atexit_registered;
static PcCoroFreeHook free_hook; /* told about each coroutine just before its record is freed (pc_coro_set_free_hook) */

/* ---- sanitizer annotations: no-ops without ASan ---- */

#ifdef PC_CORO_ASAN
/* An abandoned or reused stack may carry poison from frames that never returned: the region is made clean when it is handed out and
 * when it goes away (the shadow of an unmapped range would otherwise poison whatever is mapped there next). Measured: with ucontext
 * ASan's own swapcontext interceptor already clears the target stack's shadow at every switch, so the abandon-and-reuse test is silent
 * with or without this; it stays because a backend without that interceptor (fibers, a hand-written switch) needs it. */
static void san_clean(const void *p, size_t n) {
    __asan_unpoison_memory_region(p, n);
}

/* A doomed `from` leaves definitely: NULL tells ASan to destroy its fake stack (nothing is saved, it is never resumed). */
static void san_start(PcCoro *from, const PcCoro *to) {
    if (from->doomed) {
        from->fake = NULL;
        __sanitizer_start_switch_fiber(NULL, to->bottom, to->size);
    } else {
        __sanitizer_start_switch_fiber(&from->fake, to->bottom, to->size);
    }
}

/* Retires the fake stack (detect_stack_use_after_return) of a suspended coroutine that will never run again. ASan allocates one per
 * stack that ever ran a function with address-taken locals, and only start_switch_fiber(NULL, ...) called by the dying fiber frees it
 * ("when leaving a fiber definitely, NULL must be passed", sanitizer/common_interface_defs.h). A coroutine abandoned mid-function
 * cannot make that call itself and must not be resumed (its frames would run), so the survivor does the protocol on its behalf: a
 * switch to the doomed coroutine's sanitizer context (its saved fake stack, its stack bounds) that never leaves the survivor's stack,
 * the terminal switch away from it (NULL: the fake stack is destroyed) and the switch back. The survivor's own bounds are what the
 * first finish reports. */
static void san_retire(PcCoro *c) {
    void *survivor_fake;
    const void *bottom;
    size_t size;

    if (c->fake == NULL) {
        return;
    }
    __sanitizer_start_switch_fiber(&survivor_fake, c->bottom, c->size);
    __sanitizer_finish_switch_fiber(c->fake, &bottom, &size);
    __sanitizer_start_switch_fiber(NULL, bottom, size);
    __sanitizer_finish_switch_fiber(survivor_fake, NULL, NULL);
    c->fake = NULL;
}

/* The first entry of a coroutine passes no saved fake stack. What comes back is the bounds of the stack just left: that is how the
 * main coroutine's get known. */
static void san_finish(void *fake) {
    const void *bottom;
    size_t size;

    __sanitizer_finish_switch_fiber(fake, &bottom, &size);
    if (switching_from != NULL && switching_from->is_main && switching_from->bottom == NULL) {
        switching_from->bottom = bottom;
        switching_from->size = size;
    }
}
#else
static void san_clean(const void *p, size_t n) {
    (void)p;
    (void)n;
}

static void san_start(PcCoro *from, const PcCoro *to) {
    (void)from;
    (void)to;
}

static void san_retire(PcCoro *c) {
    (void)c;
}

static void san_finish(void *fake) {
    (void)fake;
}
#endif

static void free_stack(PcCoro *c);
static void unlink_coro(PcCoro *c);
static void release(PcCoro *c);

/* Frees the doomed coroutine the last switch left, if any. Runs on the stack of whoever was switched to (never on the doomed one):
 * after the swap in pc_coro_switch, and at the start of a coroutine's first run. */
static void reap(void) {
    PcCoro *c = reap_pending;

    if (c != NULL) {
        reap_pending = NULL;
        release(c);
    }
}

#ifdef _WIN32
/* ---- Windows backend: a hand-written switch (x86-64 Windows ABI) ---- */

static void pc_be_trampoline(void) __attribute__((used));   /* called from pc_win_start only */

/* the running thread's TEB stack fields, by their offsets in the NT_TIB (gs-relative on x86-64) */
static inline uint64_t teb_read(unsigned off) {
    uint64_t v;

    __asm__ volatile("movq %%gs:(%1), %0" : "=r"(v) : "r"((uint64_t)off));
    return v;
}

static inline void teb_write(unsigned off, uint64_t v) {
    __asm__ volatile("movq %0, %%gs:(%1)" : : "r"(v), "r"((uint64_t)off) : "memory");
}

/* pc_win_swap(void **save_sp, void *new_sp): saves the callee-saved state of the Windows x64 ABI (rbx, rbp, rdi, rsi, r12-r15,
 * xmm6-xmm15, MXCSR, the x87 control word) on the running stack, stores the stack pointer in *save_sp, loads new_sp and restores the
 * same frame from there. A frame is 0xA8 bytes of vector state (16-aligned) under the eight pushed registers and the return address.
 * pc_win_start is the return address of a new coroutine's first frame: the stack is 16-aligned there, so it makes the 32-byte shadow
 * space and calls the trampoline, which never returns. */
void pc_win_swap(void **save_sp, void *new_sp);
void pc_win_start(void);

/* pc_win_swap's saved frame, lowest address first: a host frame (not a PS1 record), its offsets fixed by the asm below */
typedef struct PcWinFrame {
    u8 xmm[10][16];            /* 0x00: xmm6-xmm15 (movaps: the frame is 16-aligned) */
    u32 mxcsr;                 /* 0xA0: stmxcsr / ldmxcsr */
    u16 fpucw;                 /* 0xA4: fnstcw / fldcw */
    u16 pad;                   /* 0xA6 */
    uint64_t gpr[8];           /* 0xA8: r15, r14, r13, r12, rsi, rdi, rbx, rbp (pop order) */
    uint64_t ret;              /* 0xE8: the return address (pc_win_start in a new coroutine's first frame) */
} PcWinFrame;
_Static_assert(offsetof(PcWinFrame, mxcsr) == 0xA0, "PcWinFrame: MXCSR at 0xA0(%rsp) in pc_win_swap");
_Static_assert(offsetof(PcWinFrame, fpucw) == 0xA4, "PcWinFrame: x87 control word at 0xA4(%rsp) in pc_win_swap");
_Static_assert(offsetof(PcWinFrame, gpr) == 0xA8, "PcWinFrame: the pushed registers above `subq $0xA8, %rsp`");
_Static_assert(offsetof(PcWinFrame, ret) == 0xA8 + 8 * 8, "PcWinFrame: the return address above the eight pushes");
_Static_assert(sizeof(PcWinFrame) == 0xF0, "PcWinFrame: 0xA8 + 8 pushes + the return address");
__asm__(".text\n"
        ".globl pc_win_swap\n.def pc_win_swap; .scl 2; .type 32; .endef\n"
        "pc_win_swap:\n"
        "  pushq %rbp\n  pushq %rbx\n  pushq %rdi\n  pushq %rsi\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
        "  subq $0xA8, %rsp\n"
        "  movaps %xmm6, 0x00(%rsp)\n  movaps %xmm7, 0x10(%rsp)\n  movaps %xmm8, 0x20(%rsp)\n  movaps %xmm9, 0x30(%rsp)\n"
        "  movaps %xmm10, 0x40(%rsp)\n  movaps %xmm11, 0x50(%rsp)\n  movaps %xmm12, 0x60(%rsp)\n  movaps %xmm13, 0x70(%rsp)\n"
        "  movaps %xmm14, 0x80(%rsp)\n  movaps %xmm15, 0x90(%rsp)\n  stmxcsr 0xA0(%rsp)\n  fnstcw 0xA4(%rsp)\n"
        "  movq %rsp, (%rcx)\n"
        "  movq %rdx, %rsp\n"
        "  movaps 0x00(%rsp), %xmm6\n  movaps 0x10(%rsp), %xmm7\n  movaps 0x20(%rsp), %xmm8\n  movaps 0x30(%rsp), %xmm9\n"
        "  movaps 0x40(%rsp), %xmm10\n  movaps 0x50(%rsp), %xmm11\n  movaps 0x60(%rsp), %xmm12\n  movaps 0x70(%rsp), %xmm13\n"
        "  movaps 0x80(%rsp), %xmm14\n  movaps 0x90(%rsp), %xmm15\n  ldmxcsr 0xA0(%rsp)\n  fldcw 0xA4(%rsp)\n"
        "  addq $0xA8, %rsp\n"
        "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rsi\n  popq %rdi\n  popq %rbx\n  popq %rbp\n"
        "  ret\n"
        ".globl pc_win_start\n.def pc_win_start; .scl 2; .type 32; .endef\n"
        "pc_win_start:\n"
        "  subq $32, %rsp\n"
        "  call pc_be_trampoline\n"
        "  int3\n");

static void pc_be_trampoline(void) {
    PcCoro *self = current;

    san_finish(NULL);
    reap();
    self->entry();
    ps1_fatal("coroutine: the entry function returned (a kernel thread never returns)");
}

/* the first frame of `c`: pc_win_start as the return address (at top - 24, 8 mod 16 as after a call), zeroed registers and the
 * running thread's MXCSR and x87 control word; the TEB bounds of its stack (base = top, limit = the lowest usable byte) */
static void pc_be_prepare(PcCoro *c) {
    u8 *top = c->stack + c->stack_size;
    PcWinFrame *frame = (PcWinFrame *)(top - 24 - offsetof(PcWinFrame, ret));
    u32 mxcsr;
    u16 fpucw;

    __asm__ volatile("stmxcsr %0\n\tfnstcw %1" : "=m"(mxcsr), "=m"(fpucw));
    memset(frame, 0, (size_t)(top - (u8 *)frame));
    frame->ret = (uint64_t)(uintptr_t)pc_win_start;
    frame->mxcsr = mxcsr;
    frame->fpucw = fpucw;
    c->sp = frame;
    c->teb_base = (uint64_t)(uintptr_t)top;
    c->teb_limit = (uint64_t)(uintptr_t)c->stack;
    c->teb_dealloc = (uint64_t)(uintptr_t)c->map;
}

static void pc_be_swap(PcCoro *from, PcCoro *to) {
    from->teb_base = teb_read(0x08);
    from->teb_limit = teb_read(0x10);
    from->teb_dealloc = teb_read(0x1478);
    teb_write(0x08, to->teb_base);
    teb_write(0x10, to->teb_limit);
    teb_write(0x1478, to->teb_dealloc);
    pc_win_swap(&from->sp, to->sp);
}

static size_t pc_be_page(void) {
    return pc_win_stack_page();
}

static u8 *pc_be_map(size_t size, size_t page) {
    return pc_win_stack_map(size, page);
}

static void pc_be_unmap(u8 *map, size_t size) {
    (void)size;
    pc_win_stack_unmap(map);
}
#elif defined(PC_CORO_ARM64_IOS)
/* ---- arm64 iOS backend: a hand-written switch (AArch64 AAPCS64) ---- */
/* iOS 27 on arm64e devices was observed to return from swapcontext/makecontext without entering the new coroutine (and the
 * simulator, non-arm64e, worked). This saves and restores the AAPCS64 callee-saved state directly on the coroutine's guarded
 * stack: x19-x28, x29/x30, d8-d15, FPCR/FPSR and SP. The return address x30 is the raw `bl` link address (not signed by this
 * assembly), so plain `ret` resumes the call after pc_arm_swap correctly on both arm64 and arm64e: every C function still
 * signs/authenticates its own return frame on its own stack. */

static void pc_be_trampoline(void) __attribute__((used));   /* called from pc_arm_start only */

/* pc_arm_swap(void **save_sp, void *new_sp): saves the current context in a PcArmFrame below the stack pointer, stores that
 * frame's address in *save_sp, loads new_sp and restores the same frame from there. pc_arm_start is the return address of a
 * new coroutine's first frame: the frame restores SP to the 16-byte-aligned stack top before returning there, and pc_arm_start
 * calls the trampoline, which never returns. */
void pc_arm_swap(void **save_sp, void *new_sp);
void pc_arm_start(void);

/* pc_arm_swap's saved frame, lowest address first: a host frame (not a PS1 record), its offsets fixed by the asm below */
typedef struct PcArmFrame {
    uint64_t x19, x20, x21, x22, x23, x24, x25, x26, x27, x28;   /* 0x00 */
    uint64_t x29, x30;                                           /* 0x50 */
    uint64_t d8, d9, d10, d11, d12, d13, d14, d15;               /* 0x60 */
    uint64_t fpcr, fpsr;                                         /* 0xA0 */
} PcArmFrame;
_Static_assert(offsetof(PcArmFrame, x19) == 0x00, "PcArmFrame: x19 at 0x00(sp) in pc_arm_swap");
_Static_assert(offsetof(PcArmFrame, x29) == 0x50, "PcArmFrame: x29/x30 at 0x50(sp) in pc_arm_swap");
_Static_assert(offsetof(PcArmFrame, d8) == 0x60, "PcArmFrame: d8/d9 at 0x60(sp) in pc_arm_swap");
_Static_assert(offsetof(PcArmFrame, fpcr) == 0xA0, "PcArmFrame: fpcr/fpsr at 0xA0(sp) in pc_arm_swap");
_Static_assert(sizeof(PcArmFrame) == 0xB0, "PcArmFrame: 0xA0 + fpcr/fpsr (176 bytes)");
__asm__(".text\n"
        ".p2align 2\n"
        ".globl _pc_arm_swap\n"
        "_pc_arm_swap:\n"
        "  sub sp, sp, #176\n"
        "  stp x19, x20, [sp, #0]\n  stp x21, x22, [sp, #16]\n"
        "  stp x23, x24, [sp, #32]\n  stp x25, x26, [sp, #48]\n"
        "  stp x27, x28, [sp, #64]\n  stp x29, x30, [sp, #80]\n"
        "  stp d8, d9, [sp, #96]\n   stp d10, d11, [sp, #112]\n"
        "  stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
        "  mrs x9, fpcr\n  mrs x10, fpsr\n  stp x9, x10, [sp, #160]\n"
        "  mov x9, sp\n  str x9, [x0]\n"
        "  mov sp, x1\n"
        "  ldp x19, x20, [sp, #0]\n  ldp x21, x22, [sp, #16]\n"
        "  ldp x23, x24, [sp, #32]\n  ldp x25, x26, [sp, #48]\n"
        "  ldp x27, x28, [sp, #64]\n  ldp x29, x30, [sp, #80]\n"
        "  ldp d8, d9, [sp, #96]\n   ldp d10, d11, [sp, #112]\n"
        "  ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
        "  ldp x9, x10, [sp, #160]\n  msr fpcr, x9\n  msr fpsr, x10\n"
        "  add sp, sp, #176\n"
        "  ret\n"
        ".p2align 2\n"
        ".globl _pc_arm_start\n"
        "_pc_arm_start:\n"
        "  bl _pc_be_trampoline\n"
        "  brk #0\n");

static void pc_be_trampoline(void) {
    PcCoro *self = current;

    PC_LOG_INFO("coro", "trampoline: entered coro=%p entry=%p sp~%p", (void *)self, (void *)self->entry,
                (void *)&self);
    san_finish(NULL);
    reap();
    self->entry();
    ps1_fatal("coroutine: the entry function returned (a kernel thread never returns)");
}

/* the first frame of `c`: pc_arm_start as the return address, zeroed callee-saved registers, the running thread's FPCR/FPSR */
static void pc_be_prepare(PcCoro *c) {
    u8 *top = c->stack + c->stack_size;
    PcArmFrame *frame = (PcArmFrame *)(top - sizeof(PcArmFrame));
    uint64_t fpcr, fpsr;

    __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(fpcr), "=r"(fpsr));
    memset(frame, 0, sizeof(*frame));
    frame->x30 = (uint64_t)(uintptr_t)pc_arm_start;
    frame->fpcr = fpcr;
    frame->fpsr = fpsr;
    c->sp = frame;
}

static void pc_be_swap(PcCoro *from, PcCoro *to) {
    pc_arm_swap(&from->sp, to->sp);
}

static size_t pc_be_page(void) {
    return (size_t)sysconf(_SC_PAGESIZE);
}

/* `size` bytes mapped read-write, the first page made inaccessible (the guard); NULL on failure */
static u8 *pc_be_map(size_t size, size_t page) {
    u8 *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);

    if (map == MAP_FAILED) {
        return NULL;
    }
    if (mprotect(map, page, PROT_NONE) != 0) {
        munmap(map, size);
        ps1_fatal("pc_coro_new: cannot protect the guard page");
    }
    return map;
}

static void pc_be_unmap(u8 *map, size_t size) {
    munmap(map, size);
}
#else
/* ---- ucontext backend ---- */
/* Darwin deprecates the ucontext calls; they are still the backend here (docs/pc-port.md, "Kernel and events"). Suppress the warning
 * only around this backend, so the rest of the file keeps warning on deprecations. */
#if defined(__APPLE__) && defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

static void pc_be_trampoline(void) {
    PcCoro *self = current;

    san_finish(NULL);
    reap();
    self->entry();
    ps1_fatal("coroutine: the entry function returned (a kernel thread never returns)");
}

/* makes `c` startable: its first pc_be_swap into it runs pc_be_trampoline on its own stack */
static void pc_be_prepare(PcCoro *c) {
    getcontext(&c->uc);
    c->uc.uc_stack.ss_sp = c->stack;
    c->uc.uc_stack.ss_size = c->stack_size;
    c->uc.uc_link = NULL;
    makecontext(&c->uc, pc_be_trampoline, 0);
}

static void pc_be_swap(PcCoro *from, PcCoro *to) {
    swapcontext(&from->uc, &to->uc);
}

static size_t pc_be_page(void) {
    return (size_t)sysconf(_SC_PAGESIZE);
}

/* `size` bytes mapped read-write, the first page made inaccessible (the guard); NULL on failure */
static u8 *pc_be_map(size_t size, size_t page) {
    u8 *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);

    if (map == MAP_FAILED) {
        return NULL;
    }
    if (mprotect(map, page, PROT_NONE) != 0) {
        munmap(map, size);
        ps1_fatal("pc_coro_new: cannot protect the guard page");
    }
    return map;
}

static void pc_be_unmap(u8 *map, size_t size) {
    munmap(map, size);
}
#if defined(__APPLE__) && defined(__clang__)
#pragma clang diagnostic pop
#endif
#endif

/* ---- bookkeeping ---- */

/* the one place a coroutine record goes away: off the live list, its stack unmapped, the free hook told, the record freed */
static void release(PcCoro *c) {
    unlink_coro(c);
    free_stack(c);
    if (free_hook != NULL) {
        free_hook(c);
    }
    free(c);
}

void pc_coro_set_free_hook(PcCoroFreeHook hook) {
    free_hook = hook;
}

static void free_stack(PcCoro *c) {
    san_retire(c);
    san_clean(c->stack, c->stack_size);
    pc_be_unmap(c->map, c->map_size);
}

static void unlink_coro(PcCoro *c) {
    if (c->prev != NULL) {
        c->prev->next = c->next;
    } else {
        live = c->next;
    }
    if (c->next != NULL) {
        c->next->prev = c->prev;
    }
}

/* a coroutine the game never closed (the program ends with its threads alive): free it, so a leak report means something. The one
 * the walk is running on (exit() called from inside a coroutine) stays. */
void pc_coro_release_all(void) {
    PcCoro *c = live;

    while (c != NULL) {
        PcCoro *next = c->next;

        if (c != current) {
            release(c);
        }
        c = next;
    }
}

PcCoro *pc_coro_main(void) {
    return &main_coro;
}

PcCoro *pc_coro_current(void) {
    return current;
}

PcCoro *pc_coro_new(void (*entry)(void), size_t stack) {
    size_t page = pc_be_page();
    PcCoro *c;
    u8 *map;

    if (entry == NULL) {
        ps1_fatal("pc_coro_new: no entry function");
    }
    if (stack == 0) {
        stack = PC_CORO_STACK_SIZE;
    }
    stack = (stack + page - 1) / page * page;
    map = pc_be_map(stack + page, page);
    if (map == NULL) {
        ps1_fatal("pc_coro_new: cannot map a %zu-byte stack", stack);
    }
    c = calloc(1, sizeof(*c));
    if (c == NULL) {
        pc_be_unmap(map, stack + page);
        ps1_fatal("pc_coro_new: out of memory");
    }
    c->entry = entry;
    c->map = map;
    c->map_size = stack + page;
    c->stack = map + page;
    c->stack_size = stack;
    c->bottom = c->stack;
    c->size = stack;
    san_clean(c->stack, stack);
    pc_be_prepare(c);
    c->next = live;
    if (live != NULL) {
        live->prev = c;
    }
    live = c;
    if (!atexit_registered) {
        atexit_registered = 1;
        atexit(pc_coro_release_all);
    }
    return c;
}

void pc_coro_switch(PcCoro *from, PcCoro *to) {
    if (from != current) {
        ps1_fatal("pc_coro_switch: the coroutine to suspend is not the running one");
    }
    if (to == from) {
        return;
    }
    if (to->doomed) {
        ps1_fatal("pc_coro_switch: the coroutine to run has been destroyed");
    }
    current = to;
    switching_from = from;
    san_start(from, to);
    if (from->doomed) {
        reap_pending = from;    /* never resumed: the next coroutine to run frees it */
    }
    pc_be_swap(from, to);
    if (current != from) {
        ps1_fatal("pc_coro_switch: the backend returned without entering the target coroutine");
    }
    san_finish(from->fake);     /* resumed: `current` is `from` again (whoever switched back set it) */
    switching_from = NULL;
    reap();
}

void pc_coro_destroy(PcCoro *c) {
    if (c == &main_coro) {
        ps1_fatal("pc_coro_destroy: the main coroutine cannot be destroyed");
    }
    if (c == current) {
        /* The running coroutine cannot free the stack it stands on: it is marked, keeps running until its next switch, and the
         * coroutine switched to frees it (reap). It stays on the live list meanwhile, so the atexit walk still sees it. */
        if (c->doomed) {
            ps1_fatal("pc_coro_destroy: the running coroutine is already destroyed");
        }
        c->doomed = 1;
        return;
    }
    if (c->doomed) {
        ps1_fatal("pc_coro_destroy: the coroutine is already destroyed");
    }
    release(c);
}

const u8 *pc_coro_stack_low(const PcCoro *c) {
    return c->stack;
}
