// Additional tests beyond test1: callee-saved register and FP state
// preservation across context switches, independent per-thread stacks, nested
// spawning, and many concurrent threads.

#include "chloros.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

// Check that callee-saved registers survive a context switch. The asm
// barriers keep the locals live in registers across thread_yield(), so a
// ctxswitch that fails to save or restore rbx/rbp/r12-r15 corrupts them.
static void worker_regs(void* arg) {
    long base = (long) arg;
    long a = base + 1, b = base + 2, c = base + 3;
    long d = base + 4, e = base + 5, f = base + 6;

    for (int i = 0; i < 50; i++) {
        __asm__ volatile(""
                         : "+r"(a), "+r"(b), "+r"(c), "+r"(d), "+r"(e), "+r"(f));
        assert(thread_yield());
        __asm__ volatile(""
                         : "+r"(a), "+r"(b), "+r"(c), "+r"(d), "+r"(e), "+r"(f));
        assert(a == base + 1);
        assert(b == base + 2);
        assert(c == base + 3);
        assert(d == base + 4);
        assert(e == base + 5);
        assert(f == base + 6);
    }
}

static void check_registers(void) {
    for (long i = 0; i < 4; i++) {
        thread_spawn(worker_regs, (void*) (i * 1000));
    }
    thread_wait();
}

// Check that floating point state survives context switches.
static void worker_fp(void* arg) {
    double acc = 0.0;
    for (int i = 0; i < 100; i++) {
        acc += 1.5;
        assert(thread_yield());
    }
    *((double*) arg) = acc;
}

static void check_fp(void) {
    double r1 = 0.0, r2 = 0.0;
    thread_spawn(worker_fp, &r1);
    thread_spawn(worker_fp, &r2);
    thread_wait();
    assert(r1 == 150.0);
    assert(r2 == 150.0);
}

// Recurse deeply, yielding at the bottom, to confirm each thread has its own
// large stack and that the frames are not clobbered by other threads.
static int recurse(int depth) {
    volatile char pad[512];
    pad[0] = (char) depth;
    pad[511] = (char) depth;

    if (depth == 0) {
        assert(thread_yield());
        return 0;
    }

    int r = recurse(depth - 1);
    assert(pad[0] == (char) depth);
    assert(pad[511] == (char) depth);
    return r + 1;
}

static int deep_results[3];

static void worker_deep(void* arg) {
    long idx = (long) arg;
    deep_results[idx] = recurse(1000);
}

static void check_deep_stacks(void) {
    for (long i = 0; i < 3; i++) {
        thread_spawn(worker_deep, (void*) i);
    }
    thread_wait();
    for (int i = 0; i < 3; i++) {
        assert(deep_results[i] == 1000);
    }
}

// Threads spawning threads.
static int nested_count;

static void worker_leaf(void* arg) {
    (void) arg;
    nested_count++;
    thread_yield();
    nested_count++;
}

static void worker_parent(void* arg) {
    long n = (long) arg;
    for (long i = 0; i < n; i++) {
        thread_spawn(worker_leaf, NULL);
    }
    thread_yield();
}

static void check_nested_spawn(void) {
    nested_count = 0;
    thread_spawn(worker_parent, (void*) 5);
    thread_spawn(worker_parent, (void*) 5);
    thread_wait();
    assert(nested_count == 20);
}

// Many threads at once, to exercise the run queue and stack allocation.
#define NTHREADS 64
#define NYIELDS 20

static int many_count;

static void worker_many(void* arg) {
    (void) arg;
    for (int i = 0; i < NYIELDS; i++) {
        many_count++;
        thread_yield();
    }
}

static void check_many_threads(void) {
    many_count = 0;
    for (int i = 0; i < NTHREADS; i++) {
        thread_spawn(worker_many, NULL);
    }
    thread_wait();
    assert(many_count == NTHREADS * NYIELDS);
}

// A thread that never yields still has to be reaped by the scheduler.
static int ran_noyield;

static void worker_noyield(void* arg) {
    (void) arg;
    ran_noyield++;
}

static void check_no_yield(void) {
    ran_noyield = 0;
    for (int i = 0; i < 10; i++) {
        thread_spawn(worker_noyield, NULL);
    }
    thread_wait();
    assert(ran_noyield == 10);
    assert(!thread_yield());
}

int main(void) {
    thread_init();
    assert(!thread_yield());
    check_registers();
    check_fp();
    check_deep_stacks();
    check_nested_spawn();
    check_many_threads();
    check_no_yield();
    assert(!thread_yield());
    printf("threads2: pass\n");
    return 0;
}
