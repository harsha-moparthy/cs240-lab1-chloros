#include "chloros.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include <stdio.h>

// The run queue is a doubly linked list of threads. The front and the back of
// the list are tracked here.
static struct thread* runq_front;
static struct thread* runq_back;

// Push a thread onto the front of the run queue.
static void runq_push_front(struct thread* n) {
    n->next = runq_front;
    n->prev = NULL;
    if (runq_front)
        runq_front->prev = n;
    else
        runq_back = n;
    runq_front = n;
}

// Push a thread onto the back of the run queue.
static void runq_push_back(struct thread* n) {
    n->next = NULL;
    n->prev = runq_back;
    if (runq_back)
        runq_back->next = n;
    else
        runq_front = n;
    runq_back = n;
}

// Remove a thread from the run queue.
static void runq_remove(struct thread* n) {
    if (n->next)
        n->next->prev = n->prev;
    else
        runq_back = n->prev;
    if (n->prev)
        n->prev->next = n->next;
    else
        runq_front = n->next;
}

static uint64_t next_id;

// Use a 2MB stack.
#define STACK_SIZE (1 << 21)

// Corresponds to thread_start in swtch.S.
void thread_start(void);

// Corresponds to ctxswitch in swtch.S.
void ctxswitch(struct context* old, struct context* new);

// The scheduler thread.
static struct thread* scheduler;

// The currently executing thread (or NULL).
static struct thread* running;

// This is the function that the scheduler runs. It should continuously pop a
// new thread from the run queue and attempt to run it.
static void schedule(void* _) {
    (void) _;

    // Whichever thread first switched into the scheduler is not on the run
    // queue (thread_yield switches without enqueueing), so put it back before
    // entering the loop. Every later entry into the scheduler resumes inside
    // the loop below instead, where the same requeueing happens.
    if (running != NULL && running != scheduler) {
        runq_push_back(running);
    }

    while (runq_front != NULL) {
        struct thread* t = runq_front;
        runq_remove(t);

        running = t;
        ctxswitch(&scheduler->ctx, &t->ctx);

        // 't' yielded back to us. Either it is still runnable and goes to the
        // back of the queue, or it exited and we destroy it. Its stack can
        // only be freed from here, since a thread cannot free the stack it is
        // currently executing on.
        if (t->state == STATE_EXITED) {
            free(t->stack);
            free(t);
        } else {
            runq_push_back(t);
        }
    }

    // Unreachable: a thread only reaches the scheduler by yielding, and
    // thread_yield only yields when the run queue is non-empty.
    assert(!"scheduler ran out of threads");
}

// Creates a new thread that will execute fn(arg) when scheduled. Return the
// allocated thread, or NULL on failure.
static struct thread* thread_new(threadfn_t fn, void* arg) {
    struct thread* t = calloc(1, sizeof(struct thread));
    if (t == NULL) {
        return NULL;
    }

    t->stack = malloc(STACK_SIZE);
    if (t->stack == NULL) {
        free(t);
        return NULL;
    }

    t->id = ++next_id;
    t->state = STATE_RUNNABLE;

    // Forge the frame that thread_start expects, at the top of the stack:
    //
    //   top[-1]  (padding, see below)
    //   top[-2]  arg              <- read by thread_start as 0x10(%rbp)
    //   top[-3]  fn               <- read by thread_start as 0x8(%rbp)
    //   top[-4]  &thread_start    <- popped by ctxswitch's 'ret'
    //
    // The padding slot exists for alignment. The ABI requires %rsp to be
    // 16-byte aligned immediately before a call, so on entry to thread_start
    // %rsp must be 8 (mod 16). ctxswitch's 'ret' pops one slot to get there,
    // which makes ctx.rsp itself 16-byte aligned. Without the pad, ctx.rsp
    // would land 8 bytes off and any SSE spill in a callee would fault.
    uint64_t* top = (uint64_t*) (t->stack + STACK_SIZE);
    top[-2] = (uint64_t) arg;
    top[-3] = (uint64_t) fn;
    top[-4] = (uint64_t) &thread_start;

    t->ctx.rsp = (uint64_t) &top[-4];
    assert(t->ctx.rsp % 16 == 0);

    t->ctx.mxcsr = 0x1F80;
    t->ctx.x87 = 0x037F;

    return t;
}

// Initializes the threading library. This should create the scheduler (a
// thread that executes schedule(NULL)), and register the caller as a thread.
// Returns true on success and false on failure.
bool thread_init(void) {
    // The scheduler is an ordinary thread that runs schedule(NULL); it needs
    // its own stack so it can free the stacks of threads that exit.
    scheduler = thread_new(&schedule, NULL);
    if (scheduler == NULL) {
        return false;
    }

    // The initial thread is already executing, so it needs no stack and no
    // initial context: ctxswitch will fill its context in the first time it
    // yields.
    struct thread* initial = calloc(1, sizeof(struct thread));
    if (initial == NULL) {
        free(scheduler->stack);
        free(scheduler);
        scheduler = NULL;
        return false;
    }
    initial->id = ++next_id;
    initial->state = STATE_RUNNABLE;

    running = initial;
    return true;
}

// Spawn a new thread. This should create a new thread for executing fn(arg),
// and switch to it immediately (push it on the front of the run queue, and
// switch to the scheduler).
bool thread_spawn(threadfn_t fn, void* arg) {
    struct thread* t = thread_new(fn, arg);
    if (t == NULL) {
        return false;
    }

    // Front of the queue, so that yielding runs the new thread immediately.
    runq_push_front(t);
    thread_yield();
    return true;
}

// Wait until there are no more other threads.
void thread_wait(void) {
    while (thread_yield()) {}
}

// Yield the currently executing thread. Returns true if it yielded to some
// other thread, and false if there were no other threads to yield to. If
// there are other threads, this should yield to the scheduler.
bool thread_yield(void) {
    assert(running != NULL);

    if (runq_front == NULL) {
        return false;
    }

    // Threads never switch to each other directly; every switch goes through
    // the scheduler, which picks the next thread to run.
    struct thread* self = running;
    ctxswitch(&self->ctx, &scheduler->ctx);

    // Back again, with 'running' pointing at us once more.
    return true;
}

// The entrypoint for a new thread. This should call the requested function
// with its argument, and then do any necessary cleanup after the function
// completes (to cause the thread to exit).
void thread_entry(threadfn_t fn, void* arg) {
    fn(arg);
    running->state = STATE_EXITED;
    thread_yield();
    // this should never happen
    assert(!"exited thread resumed");
}
