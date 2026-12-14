/*
 * The VIZC runtime for --target amiga (EXPERIMENTAL): vizrt.c without its Windows parts, on AmigaOS's exec, dos and
 * graphics libraries. It's for any Amiga with Kickstart 1.3 or later. There's no --profile.
 *
 * AmigaOS takes nothing back when a program ends, so the runtime does: memory, files, and the hardware if the program
 * still has it. That includes programs that end in exitProcess, a failed assert or a bad index.
 */
#define VIZC_AMIGA 1
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <dos/dosextens.h>
#include <graphics/gfxbase.h>
#include <hardware/custom.h>
#include <workbench/startup.h>
#include <devices/timer.h>
#include <exec/execbase.h>

typedef signed char i8;
typedef unsigned char u8;
typedef short i16;
typedef unsigned short u16;
typedef int i32;
typedef unsigned int u32;
typedef long long i64;
typedef unsigned long long u64;

struct DosLibrary* DOSBase;
struct GfxBase* GfxBase;
extern char* vizc_command; /* crt0.asm: the command line after the program's name, which ends in a newline */
extern LONG vizc_command_size;
static int rt_exit_code;
static struct rt_task* volatile rt_system_taken; /* the thread that has the hardware */
void system_give(void);

void* memcpy(void*, const void*, unsigned long);
void* memset(void*, int, unsigned long);
void* memmove(void*, const void*, unsigned long);
int memcmp(const void*, const void*, unsigned long);

static struct Process* rt_process(void) { return (struct Process*)FindTask(0); }
static void rt_set_ioerr(LONG error) { rt_process()->pr_Result2 = error; }

/* Every block is in a list, to be freed at the end. A block starts on 4 bytes. */
typedef struct rt_block { struct rt_block *prev, *next; u32 size; } rt_block;
static rt_block rt_blocks = {&rt_blocks, &rt_blocks, 0};
static void* rt_alloc_mem(unsigned long bytes, u32 kind) {
    if (bytes >= 0x7ffffff0) return 0;
    Forbid();
    rt_block* b = AllocMem(bytes + sizeof(rt_block), kind);
    if (b) {
        b->size = bytes + sizeof(rt_block);
        b->prev = &rt_blocks;
        b->next = rt_blocks.next;
        b->next->prev = rt_blocks.next = b;
    }
    Permit();
    return b ? b + 1 : 0;
}
#define GetProcessHeap() 0
static void* HeapAlloc(int heap, u32 flags, unsigned long bytes) { /* 8: HEAP_ZERO_MEMORY */
    return rt_alloc_mem(bytes, flags & 8 ? MEMF_ANY | MEMF_CLEAR : MEMF_ANY);
}
static int HeapFree(int heap, u32 flags, void* mem) {
    rt_block* b = (rt_block*)mem - 1;
    Forbid();
    b->prev->next = b->next;
    b->next->prev = b->prev;
    FreeMem(b, b->size);
    Permit();
    return 1;
}
static int HeapValidate(int heap, u32 flags, const void* mem) {
    Forbid();
    rt_block* b = rt_blocks.next;
    while (b != &rt_blocks && b + 1 != mem) b = b->next;
    Permit();
    return b != &rt_blocks;
}

static int CloseHandle(void* thread);
#include "vizrt_threads_amiga.c"

/* Output is buffered, as each Write is a message to another task. While the program has the hardware nothing can be
   written: what's printed waits for system_give, and anything past the buffer's end is lost. rt_out_lock guards it. */
static char rt_out[2048];
static int rt_out_used;
static void* rt_out_lock;
static BPTR rt_console; /* a window, for a program started from its icon that prints */
static void rt_flush(void) {
    if (!rt_out_used || rt_system_taken) return;
    RT_HOLD;
    struct Process* first = (struct Process*)rt_main.task; /* the others have no output of their own */
    BPTR out = first->pr_COS;
    if (!out && !first->pr_CLI) {
        if (!rt_console) rt_console = Open(DOSBase->dl_lib.lib_Version >= 36 ? "CON:0/20/640/180/VizC/CLOSE/WAIT" : "CON:0/20/640/180/VizC", MODE_NEWFILE);
        out = rt_console;
    }
    if (out) Write(out, rt_out, rt_out_used);
    rt_out_used = 0;
}
static void rt_write(const char* buf, unsigned long len) {
    AcquireSRWLockExclusive(&rt_out_lock);
    while (len--) {
        if (rt_out_used == sizeof rt_out) rt_flush();
        if (rt_out_used == sizeof rt_out) break;
        if ((rt_out[rt_out_used++] = *buf++) == '\n') rt_flush();
    }
    ReleaseSRWLockExclusive(&rt_out_lock);
}

/* Milliseconds, from a clock that ticks every 20. */
i64 timer_now(void);
static u64 GetTickCount64(void) { return (u64)timer_now() * 20; }

/* Ends the program from any thread: the first one to call it gives the exit code. */
__attribute__((noreturn)) static void ExitProcess(u32 code) {
    Forbid();
    if (!rt_exiting) rt_exit_code = (int)code;
    rt_exiting = 1;
    Permit();
    rt_leave(rt_self());
}

/* A 68000 has no instructions for these that GCC knows. One CPU: it's enough that no other task runs in between. */
#define __atomic_load_n(p, order) (*(volatile __typeof__(*(p))*)(p))
#define __atomic_store_n(p, v, order) ((void)(*(volatile __typeof__(*(p))*)(p) = (v)))
#define __atomic_fetch_add(p, v, order) ({ Forbid(); __typeof__(*(p)) old_ = *(p); *(p) = old_ + (v); Permit(); old_; })
#define __atomic_fetch_sub(p, v, order) ({ Forbid(); __typeof__(*(p)) old_ = *(p); *(p) = old_ - (v); Permit(); old_; })

#include "../vizrt.c"

/* These are only filled in with --profile. */
vizc_arr vizc_heat_map, vizc_profile_map, vizc_call_map, vizc_spike_map;
void vizc_frame(void) {}
void clear_spikes(void) {}

/* Ticks are 1/50 s, from dos.library's clock, which stops while the program has the hardware. */
i64 timer_now(void) {
    struct DateStamp d;
    RT_HOLD;
    DateStamp(&d);
    return ((i64)d.ds_Days * 1440 + d.ds_Minute) * 3000 + d.ds_Tick;
}
i64 timer_ticks_per_second(void) { return 50; }

/* ------------------------------------------------------------------ command line */
/* Spaces and tabs separate arguments unless they're in "double quotes", where AmigaDOS's escapes are *" for a quote,
   ** for a star, *n for a newline and *e for an escape. args[0] is the program's name, as it was typed. */
void vizc_args_init(vizc_arr* args) {
    const char *p = vizc_command, *end = p;
    struct CommandLineInterface* cli = BADDR(rt_process()->pr_CLI);
    if (cli) while (end < vizc_command + vizc_command_size && *end && *end != '\n') ++end;
    vizc_arr_init(args, 1 + (i32)(end - p + 1) / 2, sizeof(vizc_str)); /* room for the most there could be */
    vizc_str* s = (vizc_str*)args->data;
    const u8* name = cli ? BADDR(cli->cli_CommandName) : 0; /* its length, then its characters */
    if (name) vizc_str_set(s, (const char*)name + 1, name[0]);
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        if (p == end) break;
        ++s;
        i32 quoted = 0;
        for (; p < end && (quoted || (*p != ' ' && *p != '\t')); ++p) {
            char c = *p;
            if (c == '"') { quoted = !quoted; continue; }
            if (c == '*' && quoted && p + 1 < end) {
                c = *++p;
                if ((c | 32) == 'n') c = '\n';
                else if ((c | 32) == 'e') c = 27;
            }
            vizc_str_append(s, &c, 1);
        }
    }
    args->size = (i32)(s - (vizc_str*)args->data) + 1;
}
static void args_drop(void* s) { vizc_str_release((vizc_str*)s); }
void vizc_args_free(vizc_arr* args) { vizc_arr_release(args, sizeof(vizc_str), args_drop); }

/* ----------------------------------------------------------------- for lib/amiga.vc */
#define CUSTOM ((volatile struct Custom*)0xdff000)

/* Memory the custom chips can reach, zeroed. Null if there isn't enough. */
void* chip_alloc(u32 bytes) { return rt_alloc_mem(bytes, MEMF_CHIP | MEMF_CLEAR); }
void chip_free(void* mem) { if (mem) HeapFree(0, 0, mem); }

static struct View* rt_view;
static u16 rt_dma, rt_interrupts;

/* Takes the display, the blitter and the interrupts from AmigaOS. All DMA is off. Other threads stop, unless this one
   waits for them. */
void system_take(void) {
    if (rt_system_taken) return;
    RT_HOLD;
    AcquireSRWLockExclusive(&rt_out_lock); /* no other thread is writing */
    if (!GfxBase) GfxBase = (struct GfxBase*)OpenLibrary("graphics.library", 0);
    rt_flush();
    rt_view = GfxBase->ActiView;
    LoadView(0); /* a plain display, whatever the old one was */
    WaitTOF();
    WaitTOF(); /* twice, for an interlaced one */
    OwnBlitter();
    WaitBlit();
    Forbid();
    rt_dma = CUSTOM->dmaconr;
    rt_interrupts = CUSTOM->intenar;
    CUSTOM->intena = 0x7fff;
    CUSTOM->intreq = 0x7fff;
    CUSTOM->dmacon = 0x7fff;
    rt_system_taken = rt_self();
    ReleaseSRWLockExclusive(&rt_out_lock);
}

/* Gives them back, and shows AmigaOS's screen again. */
void system_give(void) {
    if (!rt_system_taken || rt_system_taken != rt_self()) return;
    RT_HOLD;
    while (CUSTOM->dmaconr & 0x4000) {} /* the blitter's busy */
    for (int i = 0; i < 4; ++i) CUSTOM->aud[i].ac_vol = 0;
    CUSTOM->dmacon = 0x7fff;
    CUSTOM->intena = 0x7fff;
    CUSTOM->intreq = 0x7fff;
    CUSTOM->cop1lc = (ULONG)GfxBase->copinit;
    CUSTOM->copjmp1 = 0;
    CUSTOM->dmacon = rt_dma | 0x8000;
    CUSTOM->intena = rt_interrupts | 0x8000;
    rt_system_taken = 0;
    Permit();
    DisownBlitter();
    LoadView(rt_view);
    WaitTOF();
    WaitTOF();
    AcquireSRWLockExclusive(&rt_out_lock);
    rt_flush();
    ReleaseSRWLockExclusive(&rt_out_lock);
}

/* -------------------------------------------------------------------------- the start */
i32 vizc_start(void);
static void rt_run(void* unused) {
    rt_main.hold = 0;
    i32 code = vizc_start();
    if (!rt_exiting) rt_exit_code = code;
}

/* A program gets a 4 KB stack unless the user asks for more, so it runs on its own. */
#ifndef VIZC_STACK
#define VIZC_STACK 65536
#endif
int main(void) {
    struct Process* me = rt_process();
    struct Message* icon = 0;
    if (!me->pr_CLI) { /* started from its icon: Workbench sends a message, and wants it back at the end */
        WaitPort(&me->pr_MsgPort);
        icon = GetMsg(&me->pr_MsgPort);
    }
    DOSBase = (struct DosLibrary*)OpenLibrary("dos.library", 0);
    char* stack = AllocMem(VIZC_STACK, MEMF_ANY);
    rt_exit_code = 20;
    if (DOSBase && stack) {
        BPTR folder = 0;
        if (icon) { /* the program's own folder is the current one */
            struct WBStartup* w = (struct WBStartup*)icon;
            if (w->sm_NumArgs > 0 && w->sm_ArgList[0].wa_Lock) folder = CurrentDir(w->sm_ArgList[0].wa_Lock);
        }
        struct Task* task = &me->pr_Task;
        APTR lower = task->tc_SPLower, upper = task->tc_SPUpper;
        task->tc_SPLower = stack;
        task->tc_SPUpper = stack + VIZC_STACK;
        APTR exceptCode = task->tc_ExceptCode, exceptData = task->tc_ExceptData;
        OpenDevice("timer.device", UNIT_MICROHZ, &rt_timer.tr_node, 0);
        rt_task_ready(&rt_main, task);
        vizc_call(rt_run, 0, &rt_main.stack, stack + VIZC_STACK);
        rt_main.leaving = 1;
        rt_main.hold = 1;
        task->tc_SPLower = lower;
        task->tc_SPUpper = upper;
        system_give();
        rt_threads_end();
        SetExcept(0, rt_main.except);
        task->tc_ExceptCode = exceptCode;
        task->tc_ExceptData = exceptData;
        FreeSignal(rt_main.wake_bit);
        FreeSignal(rt_main.except_bit);
        if (rt_timer.tr_node.io_Device) CloseDevice(&rt_timer.tr_node);
        rt_flush();
        if (rt_console) {
            if (DOSBase->dl_lib.lib_Version < 36) { /* the window goes as soon as it's closed */
                char c;
                Write(rt_console, "\n(press Return)", 15);
                Read(rt_console, &c, 1);
            }
            Close(rt_console);
        }
        while (fs_all) fs_remove(fs_all);
        while (rt_blocks.next != &rt_blocks) HeapFree(0, 0, rt_blocks.next + 1);
        if (folder) CurrentDir(folder);
    }
    if (stack) FreeMem(stack, VIZC_STACK);
    if (GfxBase) CloseLibrary((struct Library*)GfxBase);
    if (DOSBase) CloseLibrary((struct Library*)DOSBase);
    if (icon) {
        Forbid(); /* so that Workbench doesn't unload the program before it has returned */
        ReplyMsg(icon);
    }
    return rt_exit_code;
}
