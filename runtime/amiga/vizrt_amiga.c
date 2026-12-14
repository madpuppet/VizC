/*
 * The VIZC runtime for --target amiga (EXPERIMENTAL): vizrt.c without its Windows parts, on AmigaOS's exec, dos and
 * graphics libraries. It's for any Amiga with Kickstart 1.3 or later. There are no threads, pipes or --profile.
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
void vizc_on_stack(void* top); /* stack.asm */
__attribute__((noreturn)) void vizc_leave(void);
static int rt_exit_code;
static int rt_system_taken;

void* memcpy(void*, const void*, unsigned long);
void* memset(void*, int, unsigned long);
void* memmove(void*, const void*, unsigned long);
int memcmp(const void*, const void*, unsigned long);

static struct Process* rt_process(void) { return (struct Process*)FindTask(0); }
static void rt_set_ioerr(LONG error) { rt_process()->pr_Result2 = error; }

/* Output is buffered, as each Write is a message to another task. While the program has the hardware nothing can be
   written: what's printed waits for system_give, and anything past the buffer's end is lost. */
static char rt_out[2048];
static int rt_out_used;
static BPTR rt_console; /* a window, for a program started from its icon that prints */
static void rt_flush(void) {
    if (!rt_out_used || rt_system_taken) return;
    BPTR out = Output();
    if (!out && !rt_process()->pr_CLI) {
        if (!rt_console) rt_console = Open(DOSBase->dl_lib.lib_Version >= 36 ? "CON:0/20/640/180/VizC/CLOSE/WAIT" : "CON:0/20/640/180/VizC", MODE_NEWFILE);
        out = rt_console;
    }
    if (out) Write(out, rt_out, rt_out_used);
    rt_out_used = 0;
}
static void rt_write(const char* buf, unsigned long len) {
    while (len--) {
        if (rt_out_used == sizeof rt_out) rt_flush();
        if (rt_out_used == sizeof rt_out) return;
        if ((rt_out[rt_out_used++] = *buf++) == '\n') rt_flush();
    }
}

void system_give(void);
__attribute__((noreturn)) static void ExitProcess(u32 code) {
    rt_exit_code = (int)code;
    vizc_leave();
}

/* Every block is in a list, to be freed at the end. A block starts on 4 bytes. */
typedef struct rt_block { struct rt_block *prev, *next; u32 size; } rt_block;
static rt_block rt_blocks = {&rt_blocks, &rt_blocks, 0};
static void* rt_alloc_mem(unsigned long bytes, u32 kind) {
    rt_block* b = bytes < 0x7ffffff0 ? AllocMem(bytes + sizeof(rt_block), kind) : 0;
    if (!b) return 0;
    b->size = bytes + sizeof(rt_block);
    b->prev = &rt_blocks;
    b->next = rt_blocks.next;
    b->next->prev = rt_blocks.next = b;
    return b + 1;
}
#define GetProcessHeap() 0
static void* HeapAlloc(int heap, u32 flags, unsigned long bytes) { /* 8: HEAP_ZERO_MEMORY */
    return rt_alloc_mem(bytes, flags & 8 ? MEMF_ANY | MEMF_CLEAR : MEMF_ANY);
}
static int HeapFree(int heap, u32 flags, void* mem) {
    rt_block* b = (rt_block*)mem - 1;
    b->prev->next = b->next;
    b->next->prev = b->prev;
    FreeMem(b, b->size);
    return 1;
}
static int HeapValidate(int heap, u32 flags, const void* mem) {
    for (rt_block* b = rt_blocks.next; b != &rt_blocks; b = b->next)
        if (b + 1 == mem) return 1;
    return 0;
}

/* There's only one thread. */
#define AcquireSRWLockExclusive(lock) ((void)(lock))
#define ReleaseSRWLockExclusive(lock) ((void)(lock))
#define __atomic_fetch_add(p, v, order) (*(p) += (v))
#define __atomic_fetch_sub(p, v, order) (*(p) -= (v))

typedef struct vizc_pointer { void* object; const void* type; } vizc_pointer;
#include "../vizrt.c"

i32 cpu_count(void) { return 1; }
void cpu_pause(void) {}
void thread_yield(void) {}

/* These are only filled in with --profile. */
vizc_arr vizc_heat_map, vizc_profile_map, vizc_call_map, vizc_spike_map;
void vizc_frame(void) {}
void clear_spikes(void) {}

/* Ticks are 1/50 s, from dos.library's clock, which stops while the program has the hardware. */
i64 timer_now(void) {
    struct DateStamp d;
    DateStamp(&d);
    return ((i64)d.ds_Days * 1440 + d.ds_Minute) * 3000 + d.ds_Tick;
}
i64 timer_ticks_per_second(void) { return 50; }
void sleep_ms(i32 ms) { if (ms > 0 && !rt_system_taken) Delay((ms + 19) / 20); }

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

/* Takes the display, the blitter and the interrupts from AmigaOS. All DMA is off. */
void system_take(void) {
    if (rt_system_taken) return;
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
    rt_system_taken = 1;
}

/* Gives them back, and shows AmigaOS's screen again. */
void system_give(void) {
    if (!rt_system_taken) return;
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
    rt_flush();
}

/* -------------------------------------------------------------------------- the start */
i32 vizc_start(void);
void vizc_run(void) { rt_exit_code = vizc_start(); }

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
        vizc_on_stack(stack + VIZC_STACK);
        task->tc_SPLower = lower;
        task->tc_SPUpper = upper;
        system_give();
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
