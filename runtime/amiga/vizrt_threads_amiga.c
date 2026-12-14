/*
 * Threads for --target amiga: the few Windows functions that vizrt.c's threads, mutexes and semaphores are made of, on
 * exec and dos. vizrt_amiga.c includes this file.
 *
 * A thread is a process, at the program's priority. AmigaOS has one CPU and shares nothing but time, so Forbid, which
 * stops other tasks from running, is what makes a few instructions happen at once. Something to wait for is an address: a
 * waiting thread is in a list with it, and Waits for its own signal.
 *
 * AmigaOS can't end another process safely, and a program's memory is freed when its first process ends, so every thread
 * has to leave by itself. When one ends the program (exitProcess, a failed assert), each of the others is made to call
 * vizc_unwind: at once if it's busy, by an exec exception, or when it comes out of the runtime if it's in there. rt_hold
 * and rt_unhold go round what mustn't be left halfway, which is anything that uses dos.library.
 */
#define __stdcall
typedef void* HANDLE;
#define INFINITE 0xFFFFFFFFu
#ifndef VIZC_THREAD_STACK
#define VIZC_THREAD_STACK 16384
#endif

typedef struct rt_task {
    struct Message start;      /* what a new process waits for; it's first, so it's the rt_task's address too */
    struct rt_task* next;
    struct Task* task;         /* 0 until it runs */
    i32 wake_bit, except_bit;  /* its signals */
    u32 wake, except;
    volatile i32 hold;         /* in the runtime or dos.library: not to be interrupted */
    volatile i32 leaving;      /* it has left the program's code, or is about to */
    volatile i32 finished;
    void* stack;               /* for vizc_unwind */
    void* tls;
    u32 (*run)(void*);
    void* param;
} rt_task;
typedef struct rt_waiter {
    struct rt_waiter* next;
    struct Task* task;
    u32 signal;
    const void* on;
    volatile i32 woken;
} rt_waiter;

static rt_task rt_main;        /* the program's first process */
static rt_task* rt_tasks;      /* the others */
static volatile i32 rt_alive;  /* how many of them haven't finished */
static volatile i32 rt_exiting;
static rt_waiter* rt_waiters;
static struct timerequest rt_timer; /* timer.device, open if io_Device isn't 0 */
void vizc_call(void (*fn)(void*), void* arg, void** saved, void* top); /* stack.asm */
__attribute__((noreturn)) void vizc_unwind(void* saved);
void vizc_exception(void);
extern u32 vizc_segment[];

static rt_task* rt_self(void) {
    struct Task* t = FindTask(0);
    return t == rt_main.task ? &rt_main : (rt_task*)t->tc_UserData;
}
__attribute__((noreturn)) static void rt_leave(rt_task* me) {
    me->leaving = 1;
    vizc_unwind(me->stack);
}
static i32 rt_hold(void) {
    ++rt_self()->hold;
    return 0;
}
static void rt_unhold(i32* unused) {
    rt_task* me = rt_self();
    if (--me->hold == 0 && rt_exiting && !me->leaving) rt_leave(me);
}
/* The rest of the block is held. */
#define RT_HOLD __attribute__((cleanup(rt_unhold))) i32 held = rt_hold()
void rt_exception(rt_task* me) {
    if (rt_exiting && !me->hold && !me->leaving) rt_leave(me);
}

/* Waits for rt_wake(list, on), at most ms, and returns 0 if it didn't come. Forbid first, which holds except while it
   waits. It gives up when the program's ending. The clock has stopped while the program has the hardware, so then it
   doesn't wait if there's a limit. */
static i32 rt_wait(rt_waiter** list, const void* on, u32 ms) {
    rt_task* me = rt_self();
    rt_waiter w = {0, me->task, me->wake, on, 0}, **at = list;
    struct MsgPort port = {0};
    struct timerequest t;
    i32 timed = ms != INFINITE;
    if (timed && (rt_system_taken || !ms || !rt_timer.tr_node.io_Device)) return 0;
    while (*at) at = &(*at)->next;
    *at = &w;
    if (timed) {
        port.mp_Node.ln_Type = NT_MSGPORT;
        port.mp_SigBit = (UBYTE)me->wake_bit;
        port.mp_SigTask = me->task;
        port.mp_MsgList.lh_Head = (struct Node*)&port.mp_MsgList.lh_Tail;
        port.mp_MsgList.lh_TailPred = (struct Node*)&port.mp_MsgList.lh_Head;
        t = rt_timer;
        t.tr_node.io_Message.mn_ReplyPort = &port;
        t.tr_node.io_Command = TR_ADDREQUEST;
        t.tr_time.tv_secs = ms / 1000;
        t.tr_time.tv_micro = ms % 1000 * 1000;
        SendIO(&t.tr_node);
    }
    while (!w.woken && (me->leaving || !rt_exiting) && !(timed && CheckIO(&t.tr_node))) Wait(me->wake);
    if (timed) {
        if (!CheckIO(&t.tr_node)) AbortIO(&t.tr_node);
        WaitIO(&t.tr_node);
    }
    if (!w.woken)
        for (at = list; *at; at = &(*at)->next)
            if (*at == &w) {
                *at = w.next;
                break;
            }
    return w.woken;
}
/* Wakes the first thread waiting for on, or all of them. Returns whether there was one. Forbid first. */
static i32 rt_wake(rt_waiter** list, const void* on, i32 all) {
    i32 found = 0;
    for (rt_waiter* w; (w = *list) != 0;) {
        if (w->on != on) {
            list = &w->next;
            continue;
        }
        *list = w->next; /* before woken: w is on the other thread's stack */
        struct Task* task = w->task;
        u32 signal = w->signal;
        w->woken = found = 1;
        Signal(task, signal);
        if (!all) break;
    }
    return found;
}

/* A lock is 0, or 1 while a thread has it. Releasing it wakes the thread that has waited longest, but doesn't give it the
   lock: this thread can take it again first. Otherwise, once two threads want the same lock, each use of it would need a
   switch to the other. */
static u8 TryAcquireSRWLockExclusive(void** lock) {
    Forbid();
    u8 mine = !*lock;
    *lock = (void*)1;
    Permit();
    return mine;
}
static void AcquireSRWLockExclusive(void** lock) {
    if (TryAcquireSRWLockExclusive(lock)) return;
    rt_task* me = rt_self();
    if (me->leaving) return; /* the thread that had it may have gone */
    ++me->hold;
    Forbid();
    while (*lock && rt_wait(&rt_waiters, lock, INFINITE)) {}
    *lock = (void*)1;
    Permit();
    rt_unhold(0);
}
static void ReleaseSRWLockExclusive(void** lock) {
    Forbid();
    *lock = 0;
    if (rt_waiters) rt_wake(&rt_waiters, lock, 0);
    Permit();
}
static int SleepConditionVariableSRW(void** cv, void** lock, u32 ms, u32 flags) {
    i32 woken;
    {
        RT_HOLD;
        Forbid();
        ReleaseSRWLockExclusive(lock);
        woken = rt_wait(&rt_waiters, cv, ms);
        Permit();
    }
    AcquireSRWLockExclusive(lock);
    return woken;
}
static void WakeConditionVariable(void** cv) { Forbid(); rt_wake(&rt_waiters, cv, 0); Permit(); }
static void WakeAllConditionVariable(void** cv) { Forbid(); rt_wake(&rt_waiters, cv, 1); Permit(); }

#define TlsAlloc() 0
static void* TlsGetValue(u32 index) { return rt_self()->tls; }
static int TlsSetValue(u32 index, void* value) { rt_self()->tls = value; return 1; }
static u32 GetCurrentThreadId(void) { return (u32)FindTask(0); }
#define GetActiveProcessorCount(group) 1

static void Sleep(u32 ms) {
    RT_HOLD;
    Forbid();
    rt_wait(&rt_waiters, &held, ms); /* nothing wakes it */
    Permit();
}

/* Lets the other threads run. exec has no call for that, so it waits for an interrupt that comes at once. */
void vizc_yielded(void); /* stack.asm: calls this */
void rt_yielded(rt_waiter* w) {
    w->woken = 1;
    Signal(w->task, w->signal);
}
static int SwitchToThread(void) {
    if (rt_system_taken) return 0;
    RT_HOLD;
    rt_task* me = rt_self();
    rt_waiter w = {0, me->task, me->wake, 0, 0};
    struct Interrupt i = {0};
    i.is_Node.ln_Type = NT_INTERRUPT;
    i.is_Data = &w;
    i.is_Code = (void*)vizc_yielded;
    Disable();
    Cause(&i);
    while (!w.woken) Wait(me->wake);
    Enable();
    return 1;
}

static void rt_task_ready(rt_task* me, struct Task* task) { /* me is the running process's */
    me->task = task;
    me->hold = 1;
    me->wake_bit = AllocSignal(-1);
    me->wake = 1u << me->wake_bit;
    me->except_bit = AllocSignal(-1);
    me->except = 1u << me->except_bit;
    if (me != &rt_main) task->tc_UserData = me;
    task->tc_ExceptCode = (void*)vizc_exception;
    task->tc_ExceptData = me;
    SetExcept(me->except, me->except);
}

/* The program's ending: gets t, another thread, to leave. */
static void rt_stop(rt_task* t) {
    Forbid();
    if (t->task && !t->leaving) {
        if (t->hold) Signal(t->task, t->wake);
        else if (t->task->tc_State == TS_READY) Signal(t->task, t->except); /* otherwise it's waiting in C code's own call */
    }
    Permit();
}
static void rt_await_stop(void) { /* a thread has left, or it's time to look again */
    Forbid();
    rt_wait(&rt_waiters, &rt_exiting, rt_system_taken ? INFINITE : 20);
    Permit();
}

static void rt_thread_run(void* p) {
    rt_task* me = p;
    me->hold = 0;
    if (rt_exiting) rt_leave(me);
    me->run(me->param);
}
void rt_thread_entry(void) {
    struct Process* p = rt_process();
    WaitPort(&p->pr_MsgPort);
    rt_task* me = (rt_task*)GetMsg(&p->pr_MsgPort);
    rt_task_ready(me, &p->pr_Task);
    BPTR old = CurrentDir(DupLock(((struct Process*)rt_main.task)->pr_CurrentDir));
    p->pr_WindowPtr = ((struct Process*)rt_main.task)->pr_WindowPtr;
    vizc_call(rt_thread_run, me, &me->stack, 0);
    me->leaving = 1;
    me->hold = 1;
    if (rt_system_taken == me) system_give();
    while (rt_exiting && !rt_main.leaving) { /* the first process does the rest */
        rt_stop(&rt_main);
        if (!rt_main.leaving) rt_await_stop();
    }
    SetExcept(0, me->except);
    UnLock(CurrentDir(old));
    Forbid(); /* until this process has ended: then nothing needs the program's code */
    me->finished = 1;
    --rt_alive;
    rt_wake(&rt_waiters, me, 1);
    rt_wake(&rt_waiters, &rt_exiting, 1);
}

static HANDLE CreateThread(void* attrs, u32 stack, u32 (*run)(void*), void* param, u32 flags, u32* id) {
    RT_HOLD;
    rt_task* t = HeapAlloc(0, 8, sizeof *t);
    if (!t) return 0;
    t->run = run;
    t->param = param;
    Forbid();
    t->next = rt_tasks;
    rt_tasks = t;
    ++rt_alive;
    Permit();
    struct MsgPort* port = CreateProc("VizC thread", rt_main.task->tc_Node.ln_Pri, (u32)vizc_segment >> 2, VIZC_THREAD_STACK);
    if (!port) {
        Forbid();
        --rt_alive;
        Permit();
        t->finished = 1;
        CloseHandle(t);
        return 0;
    }
    *id = (u32)port - sizeof(struct Task);
    PutMsg(port, &t->start);
    return t;
}
static u32 WaitForSingleObject(HANDLE thread, u32 ms) {
    rt_task* t = thread;
    RT_HOLD;
    Forbid();
    while (!t->finished && rt_wait(&rt_waiters, t, ms)) {}
    u32 late = !t->finished;
    Permit();
    return late;
}
static int CloseHandle(HANDLE thread) {
    rt_task* t = thread;
    Forbid();
    for (rt_task** at = &rt_tasks; *at; at = &(*at)->next)
        if (*at == t) {
            *at = t->next;
            break;
        }
    Permit();
    HeapFree(0, 0, t);
    return 1;
}

/* The first process has left the program's code: waits for the others, which it makes leave if the program's ending. */
static void rt_threads_end(void) {
    while (rt_alive) {
        if (rt_exiting) {
            Forbid();
            for (rt_task* t = rt_tasks; t; t = t->next) rt_stop(t);
            Permit();
        }
        if (rt_alive) rt_await_stop();
    }
}
