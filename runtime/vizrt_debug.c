/*
 * The debugging built-ins, included at the end of vizrt.c: breakpoint() asks vizc_debugger_present, assert(...)
 * fails through vizc_assert_fail, stacktrace() (and the stack an assert prints) is vizc_stacktrace, and dump(x) is
 * vizc_dump.
 *
 * Stacks are read with RtlCaptureStackBackTrace and named with dbghelp.dll (part of Windows), which reads the PDB of
 * a build with debug information (-g, or any --debug build). Only frames in .vc source are listed, so the runtime's
 * own frames and the entry point are left out. Without a PDB there are no names, and the stack says so.
 */

#ifndef VIZC_AMIGA
__declspec(dllimport) int __stdcall IsDebuggerPresent(void);
__declspec(dllimport) HANDLE __stdcall LoadLibraryA(const char* name);
__declspec(dllimport) void* __stdcall GetProcAddress(HANDLE module, const char* name);
__declspec(dllimport) HANDLE __stdcall GetCurrentProcess(void);
__declspec(dllimport) u16 __stdcall RtlCaptureStackBackTrace(u32 skip, u32 count, void** frames, u32* hash);

i32 vizc_debugger_present(void) { return IsDebuggerPresent() != 0; }

typedef struct rt_symbol_info { /* dbghelp's SYMBOL_INFO, with room for the name */
    u32 SizeOfStruct, TypeIndex;
    u64 Reserved[2];
    u32 Index, Size;
    u64 ModBase;
    u32 Flags;
    u64 Value, Address;
    u32 Register, Scope, Tag, NameLen, MaxNameLen;
    char Name[256];
} rt_symbol_info;
typedef struct rt_line64 { /* dbghelp's IMAGEHLP_LINE64 */
    u32 SizeOfStruct;
    void* Key;
    u32 LineNumber;
    char* FileName;
    u64 Address;
} rt_line64;

typedef i32(__stdcall* rt_sym_from_addr_fn)(HANDLE, u64, u64*, rt_symbol_info*);
typedef i32(__stdcall* rt_sym_line_fn)(HANDLE, u64, u32*, rt_line64*);
typedef u32(__stdcall* rt_sym_options_fn)(u32);
typedef i32(__stdcall* rt_sym_init_fn)(HANDLE, const char*, i32);

static void* rt_sym_lock; /* an SRWLOCK: dbghelp isn't thread-safe */
static i32 rt_sym_state;  /* 0: not tried yet, 1: ready, -1: unavailable */
static rt_sym_from_addr_fn rt_SymFromAddr;
static rt_sym_line_fn rt_SymGetLineFromAddr64;

/* Loads dbghelp the first time. Call with rt_sym_lock held. */
static i32 rt_sym_ready(void) {
    if (rt_sym_state) return rt_sym_state > 0;
    rt_sym_state = -1;
    HANDLE dll = LoadLibraryA("dbghelp.dll");
    if (!dll) return 0;
    rt_sym_options_fn setOptions = (rt_sym_options_fn)GetProcAddress(dll, "SymSetOptions");
    rt_sym_init_fn init = (rt_sym_init_fn)GetProcAddress(dll, "SymInitialize");
    rt_SymFromAddr = (rt_sym_from_addr_fn)GetProcAddress(dll, "SymFromAddr");
    rt_SymGetLineFromAddr64 = (rt_sym_line_fn)GetProcAddress(dll, "SymGetLineFromAddr64");
    if (!setOptions || !init || !rt_SymFromAddr || !rt_SymGetLineFromAddr64) return 0;
    setOptions(0x10 /* SYMOPT_LOAD_LINES */ | 0x2 /* SYMOPT_UNDNAME */ | 0x4 /* SYMOPT_DEFERRED_LOADS */);
    if (!init(GetCurrentProcess(), 0, 1)) return 0;
    rt_sym_state = 1;
    return 1;
}

#endif
static usize rt_strlen(const char* s) {
    usize n = 0;
    while (s[n]) ++n;
    return n;
}

#ifndef VIZC_AMIGA
static i32 rt_ends_with_vc(const char* s) {
    usize n = rt_strlen(s);
    return n >= 3 && s[n - 3] == '.' && (s[n - 2] | 32) == 'v' && (s[n - 1] | 32) == 'c';
}

/* The name of the function at a, appended to dst ("main.lambda.1"). Call with rt_sym_lock held and dbghelp ready. */
static i32 rt_add_symbol(vizc_str* dst, u64 a) {
    rt_symbol_info sym;
    memset(&sym, 0, sizeof sym);
    sym.SizeOfStruct = 88; /* sizeof(SYMBOL_INFO) */
    sym.MaxNameLen = sizeof sym.Name - 1;
    u64 disp = 0;
    if (!rt_SymFromAddr(GetCurrentProcess(), a, &disp, &sym)) return 0;
    str_add(dst, sym.Name, sym.NameLen < sizeof sym.Name ? sym.NameLen : sizeof sym.Name - 1);
    return 1;
}

/* The name of the function at address a, appended to dst; false if there's no symbol for it. */
static i32 rt_symbol_name(vizc_str* dst, u64 a) {
    AcquireSRWLockExclusive(&rt_sym_lock);
    i32 found = rt_sym_ready() && rt_add_symbol(dst, a);
    ReleaseSRWLockExclusive(&rt_sym_lock);
    return found;
}

static void rt_add_u32(vizc_str* dst, u32 v) {
    char num[12];
    i32 k = 0;
    do {
        num[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (k) str_add(dst, &num[--k], 1);
}

/* The calling thread's stack, appended to dst: "  at Account.deposit (accounts.vc:12)\n" for each frame in VIZC
   source, innermost first. */
void vizc_stacktrace(vizc_str* dst) {
    void* frames[62];
    u16 n = RtlCaptureStackBackTrace(1, 61, frames, 0); /* skip + count must be under 63 */
    i32 listed = 0;
    AcquireSRWLockExclusive(&rt_sym_lock);
    i32 ready = rt_sym_ready();
    for (u16 i = 0; ready && i < n; ++i) {
        u64 a = (u64)frames[i] - 1; /* inside the call instruction rather than after it */
        rt_line64 line;
        memset(&line, 0, sizeof line);
        line.SizeOfStruct = sizeof line;
        u32 lineDisp = 0;
        if (!rt_SymGetLineFromAddr64(GetCurrentProcess(), a, &lineDisp, &line) || !line.FileName ||
            !rt_ends_with_vc(line.FileName))
            continue;
        str_add(dst, "  at ", 5);
        if (!rt_add_symbol(dst, a)) str_add(dst, "?", 1);
        const char* file = line.FileName;
        for (const char* p = line.FileName; *p; ++p)
            if (*p == '\\' || *p == '/') file = p + 1;
        str_add(dst, " (", 2);
        str_add(dst, file, rt_strlen(file));
        str_add(dst, ":", 1);
        rt_add_u32(dst, line.LineNumber);
        str_add(dst, ")\n", 2);
        ++listed;
    }
    ReleaseSRWLockExclusive(&rt_sym_lock);
    if (!listed) {
        const char* none = "  (no stack: build with --debug or -g to have one)\n";
        str_add(dst, none, rt_strlen(none));
    }
}

#else
#define IsDebuggerPresent() 0
#define __builtin_debugtrap() ((void)0)
i32 vizc_debugger_present(void) { return 0; }
static i32 rt_symbol_name(vizc_str* dst, u64 a) { return 0; }
void vizc_stacktrace(vizc_str* dst) {} /* no symbols to name the callers with */
#endif
/* assert(cond, msg) failed: prints the message, the place and the stack, then stops in a debugger if one is
   attached; otherwise the program exits with code 3. */
void vizc_assert_fail(const char* where, const vizc_str* msg) {
    vizc_str out = {0};
    const char* head = "vizc: assert failed ";
    str_add(&out, head, rt_strlen(head));
    str_add(&out, where, rt_strlen(where));
    if (msg && msg->size) {
        str_add(&out, ": ", 2);
        vizc_str_append_str(&out, msg);
    }
    str_add(&out, "\n", 1);
    vizc_stacktrace(&out);
    vizc_print_str(&out);
    if (IsDebuggerPresent()) __builtin_debugtrap();
    ExitProcess(3);
}

/* ---------------------------------------------------------------------- dump(x) */

/* ReflectionType's values (Sema::makeReflectionTypes). */
enum {
    RK_I8, RK_I16, RK_I32, RK_F32, RK_F64, RK_STRUCT, RK_ENUM, RK_STRING, RK_ARRAY, RK_FUNCTION, RK_U8, RK_U16,
    RK_U32, RK_I64, RK_U64, RK_BOOL, RK_DYNARRAY, RK_VOID, RK_HASHTABLE, RK_POINTER, RK_FILE, RK_DIR, RK_RAWPTR,
    RK_UNION, RK_ATOMIC, RK_ATOMIC_FLAG, RK_MUTEX, RK_SEMAPHORE, RK_THREAD, RK_INTERFACE
};

#define DUMP_SEEN 256 /* objects numbered for <see #k> */
#define DUMP_DEPTH 8  /* nesting shown before "..." */
#define DUMP_ITEMS 100 /* items of an array or hashtable shown */

typedef struct rt_dump {
    vizc_str out;
    const void* seen[DUMP_SEEN]; /* [0] is the value dumped; then objects reached through references or pointers */
    const vizc_reflect_type* seenType[DUMP_SEEN];
    i32 count;
    const char* label;
} rt_dump;

static const vizc_fmtspec rt_plain = {0, -1, ' ', 0, 0, 0, 0, 0};

static void dump_text(rt_dump* d, const char* s) { str_add(&d->out, s, rt_strlen(s)); }
static void dump_indent(rt_dump* d, i32 depth) { str_fill(&d->out, ' ', depth * 2); }
static void dump_int(rt_dump* d, i64 v) { vizc_fmt_int(&d->out, (u64)v, 1, &rt_plain); }
static void dump_uint(rt_dump* d, u64 v) { vizc_fmt_int(&d->out, v, 0, &rt_plain); }

static void dump_hex(rt_dump* d, u64 v) {
    vizc_fmtspec s = rt_plain;
    s.type = 'x';
    s.alt = '#';
    vizc_fmt_int(&d->out, v, 0, &s);
}

/* A type's alignment, which reflect_type doesn't record: what LLVM gives it. */
#ifdef VIZC_AMIGA
static u32 rt_align_of(const vizc_reflect_type* t) { /* 1, or 2 for anything with more than bytes in it */
    if (t->type == RK_STRUCT || t->type == RK_UNION) {
        const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data;
        for (i32 i = 0; i < t->members.size; ++i)
            if (m[i].isRef || rt_align_of(m[i].type) > 1) return 2;
        return 1;
    }
    if (t->type == RK_ARRAY && t->itemType) return rt_align_of(t->itemType);
    return t->size == 1 ? 1 : 2;
}
#define RT_REF_ALIGN 2
#else
#define RT_REF_ALIGN 8
static u32 rt_align_of(const vizc_reflect_type* t) {
    switch (t->type) {
    case RK_STRUCT:
    case RK_UNION: {
        u32 a = 1;
        const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data;
        for (i32 i = 0; i < t->members.size; ++i) {
            u32 f = m[i].isRef ? 8 : rt_align_of(m[i].type);
            if (f > a) a = f;
        }
        return a;
    }
    case RK_ARRAY:
    case RK_ATOMIC: return t->itemType ? rt_align_of(t->itemType) : 1;
    case RK_I8: case RK_U8: case RK_I16: case RK_U16: case RK_I32: case RK_U32: case RK_I64: case RK_U64:
    case RK_F32: case RK_F64: case RK_BOOL: case RK_ATOMIC_FLAG: case RK_ENUM:
        return t->size > 0 ? (u32)t->size : 1;
    default: return 8;
    }
}
#endif

/* Shown on one line: numbers, strings, enums and the like (not structs, arrays, hashtables or pointers). */
static i32 dump_is_inline(const vizc_reflect_type* t) {
    switch (t->type) {
    case RK_STRUCT: case RK_UNION: case RK_ARRAY: case RK_DYNARRAY: case RK_HASHTABLE: case RK_POINTER: case RK_INTERFACE: return 0;
    default: return 1;
    }
}

static void dump_value(rt_dump* d, const u8* p, const vizc_reflect_type* t, i32 depth);

static void dump_string(rt_dump* d, const vizc_str* s) {
    static const char hex[] = "0123456789abcdef";
    str_add(&d->out, "\"", 1);
    for (i32 i = 0; i < s->size; ++i) {
        u8 c = (u8)s->data[i];
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            str_add(&d->out, e, 2);
        } else if (c == '\n') str_add(&d->out, "\\n", 2);
        else if (c == '\t') str_add(&d->out, "\\t", 2);
        else if (c == '\r') str_add(&d->out, "\\r", 2);
        else if (c < 32 || c == 127) {
            char e[4] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
            str_add(&d->out, e, 4);
        } else str_add(&d->out, (const char*)&c, 1);
    }
    str_add(&d->out, "\"", 1);
}

/* An object reached through a reference or pointer: "#k value" the first time (structs, arrays and so on),
   "<see #k>" after that, and "null" for an empty one. */
static void dump_target(rt_dump* d, const u8* p, const vizc_reflect_type* t, i32 depth) {
    if (!p) {
        dump_text(d, "null");
        return;
    }
    for (i32 i = 0; i < d->count; ++i)
        if (d->seen[i] == p && d->seenType[i] == t) {
            dump_text(d, "<see ");
            if (i == 0 && d->label) dump_text(d, d->label);
            else {
                dump_text(d, "#");
                dump_int(d, i);
            }
            dump_text(d, ">");
            return;
        }
    if (depth >= DUMP_DEPTH) {
        dump_text(d, "...");
        return;
    }
    if (t && !dump_is_inline(t) && d->count < DUMP_SEEN) {
        d->seen[d->count] = p;
        d->seenType[d->count] = t;
        dump_text(d, "#");
        dump_int(d, d->count);
        dump_text(d, " ");
        ++d->count;
    }
    dump_value(d, p, t, depth);
}

/* n items of type item, size bytes apart from p: "[1, 2, 3]" on one line, or one per line. */
static void dump_items(rt_dump* d, const u8* p, i32 n, const vizc_reflect_type* item, i32 depth) {
    if (n <= 0 || !item) {
        dump_text(d, "[]");
        return;
    }
    if (depth >= DUMP_DEPTH) {
        dump_text(d, "[...]");
        return;
    }
    u32 size = (u32)item->size;
    i32 shown = n < DUMP_ITEMS ? n : DUMP_ITEMS;
    i32 oneLine = dump_is_inline(item);
    dump_text(d, oneLine ? "[" : "[\n");
    for (i32 i = 0; i < shown; ++i) {
        if (oneLine) {
            if (i) dump_text(d, ", ");
        } else {
            dump_indent(d, depth + 1);
            dump_text(d, "[");
            dump_int(d, i);
            dump_text(d, "] ");
        }
        dump_value(d, p + (u64)i * size, item, depth + 1);
        if (!oneLine) dump_text(d, "\n");
    }
    if (shown < n) {
        if (oneLine) dump_text(d, ", ");
        else dump_indent(d, depth + 1);
        dump_text(d, "... ");
        dump_int(d, n - shown);
        dump_text(d, " more");
        if (!oneLine) dump_text(d, "\n");
    }
    if (!oneLine) dump_indent(d, depth);
    dump_text(d, "]");
}

static void dump_value(rt_dump* d, const u8* p, const vizc_reflect_type* t, i32 depth) {
    if (!t) {
        dump_text(d, "?");
        return;
    }
    switch (t->type) {
    case RK_I8: dump_int(d, *(const i8*)p); return;
    case RK_I16: dump_int(d, *(const i16*)p); return;
    case RK_I32: dump_int(d, *(const i32*)p); return;
    case RK_I64: dump_int(d, *(const i64*)p); return;
    case RK_U8: dump_uint(d, *(const u8*)p); return;
    case RK_U16: dump_uint(d, *(const u16*)p); return;
    case RK_U32: dump_uint(d, *(const u32*)p); return;
    case RK_U64: dump_uint(d, *(const u64*)p); return;
    case RK_F32: vizc_fmt_float(&d->out, *(const float*)p, &rt_plain); return;
    case RK_F64: vizc_fmt_float(&d->out, *(const double*)p, &rt_plain); return;
    case RK_BOOL:
    case RK_ATOMIC_FLAG: dump_text(d, *p ? "true" : "false"); return;
    case RK_ENUM: {
        i64 v = t->size == 1 ? *(const i8*)p : t->size == 2 ? *(const i16*)p : t->size == 8 ? *(const i64*)p : *(const i32*)p;
        vizc_fmt_enum(&d->out, v, 1, t, &rt_plain);
        return;
    }
    case RK_STRING: dump_string(d, (const vizc_str*)p); return;
    case RK_RAWPTR: {
        u64 a = (usize)*(void* const*)p;
        if (a) dump_hex(d, a);
        else dump_text(d, "null");
        return;
    }
    case RK_FILE:
    case RK_DIR:
        vizc_str_append_str(&d->out, &t->name);
        dump_text(d, *(void* const*)p ? " (open)" : " (closed)");
        return;
    case RK_VOID: dump_text(d, "void"); return;
    case RK_ATOMIC: dump_value(d, p, t->itemType, depth); return;
#ifndef VIZC_AMIGA
    case RK_MUTEX: {
        const vizc_mutex* m = (const vizc_mutex*)p;
        i32 owner = __atomic_load_n(&m->owner, __ATOMIC_RELAXED);
        if (!owner) {
            dump_text(d, "mutex (unlocked)");
            return;
        }
        dump_text(d, "mutex (held by thread ");
        dump_int(d, owner - 1);
        dump_text(d, ", locked ");
        dump_int(d, m->count);
        dump_text(d, m->count == 1 ? " time)" : " times)");
        return;
    }
    case RK_SEMAPHORE: {
        const vizc_sem* s = (const vizc_sem*)p;
        dump_text(d, "semaphore (count ");
        dump_int(d, s->count);
        if (s->max) {
            dump_text(d, ", max ");
            dump_int(d, s->max);
        }
        dump_text(d, ")");
        return;
    }
    case RK_THREAD: {
        const vizc_thread_rec* r = *(vizc_thread_rec* const*)p;
        if (!r) {
            dump_text(d, "thread (not started)");
            return;
        }
        dump_text(d, "thread ");
        dump_string(d, &r->ctx.name);
        dump_text(d, " (index ");
        dump_int(d, r->ctx.index);
        dump_text(d, __atomic_load_n(&r->done, __ATOMIC_ACQUIRE) ? ", finished)" : ", running)");
        return;
    }
#endif
    case RK_FUNCTION: {
        const vizc_fn* f = (const vizc_fn*)p;
        dump_text(d, "function ");
        vizc_str_append_str(&d->out, &t->name);
        if (!f->action || f->action == (void*)vizc_fn_empty) { /* declared without a lambda */
            dump_text(d, " (empty)");
            return;
        }
        vizc_str name = {0};
        if (rt_symbol_name(&name, (u64)f->action)) {
            dump_text(d, " -> ");
            vizc_str_append_str(&d->out, &name);
        }
        vizc_str_release(&name);
        return;
    }
    case RK_POINTER: {
        const vizc_pointer* ptr = (const vizc_pointer*)p;
        if (!ptr->object) {
            dump_text(d, "pointer (empty)");
            return;
        }
        dump_text(d, "pointer -> ");
        dump_target(d, (const u8*)ptr->object, (const vizc_reflect_type*)ptr->type, depth);
        return;
    }
    case RK_INTERFACE: { /* { object, vtable }: the vtable starts with the object's reflect_type */
        const vizc_pointer* iv = (const vizc_pointer*)p;
        if (!iv->object) {
            vizc_str_append_str(&d->out, &t->name);
            dump_text(d, " (empty)");
            return;
        }
        vizc_str_append_str(&d->out, &t->name);
        dump_text(d, " -> ");
        dump_target(d, (const u8*)iv->object, *(const vizc_reflect_type* const*)iv->type, depth);
        return;
    }
    case RK_ARRAY: dump_items(d, p, t->count, t->itemType, depth); return;
    case RK_DYNARRAY: {
        const vizc_arr* a = (const vizc_arr*)p;
        dump_items(d, (const u8*)a->data, a->size, t->itemType, depth);
        return;
    }
    case RK_HASHTABLE: {
        const vizc_ht* h = (const vizc_ht*)p;
        if (h->size == 0 || !t->itemType) {
            dump_text(d, "{}");
            return;
        }
        if (depth >= DUMP_DEPTH) {
            dump_text(d, "{...}");
            return;
        }
        /* Slots as vizcomp lays them out (IrGen::htLayout): the hash, a used flag at byte 8, the item. */
        u32 size = t->itemIsRef ? (u32)sizeof(void*) : (u32)t->itemType->size;
        u32 align = t->itemIsRef ? RT_REF_ALIGN : rt_align_of(t->itemType);
        u32 itemOffset = (9 + align - 1) / align * align;
        u32 slotAlign = align > 8 ? align : 8;
        u32 slotSize = (itemOffset + size + slotAlign - 1) / slotAlign * slotAlign;
        dump_text(d, "{\n");
        i32 shown = 0;
        for (i32 i = 0; i < h->capacity && shown < DUMP_ITEMS; ++i) {
            const u8* slot = h->data + (u64)i * slotSize;
            if (!slot[8]) continue;
            dump_indent(d, depth + 1);
            dump_hex(d, *(const u64*)slot);
            dump_text(d, ": ");
            if (t->itemIsRef) {
                dump_text(d, "&");
                dump_target(d, *(const u8* const*)(slot + itemOffset), t->itemType, depth + 1);
            } else dump_value(d, slot + itemOffset, t->itemType, depth + 1);
            dump_text(d, "\n");
            ++shown;
        }
        if (shown < h->size) {
            dump_indent(d, depth + 1);
            dump_text(d, "... ");
            dump_int(d, h->size - shown);
            dump_text(d, " more\n");
        }
        dump_indent(d, depth);
        dump_text(d, "}");
        return;
    }
    case RK_STRUCT:
    case RK_UNION: {
        if (t->type == RK_UNION) dump_text(d, "union ");
        vizc_str_append_str(&d->out, &t->name);
        if (t->members.size == 0) {
            dump_text(d, " {}");
            return;
        }
        if (depth >= DUMP_DEPTH) {
            dump_text(d, " {...}");
            return;
        }
        dump_text(d, " {\n");
        const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data;
        for (i32 i = 0; i < t->members.size; ++i) {
            dump_indent(d, depth + 1);
            vizc_str_append_str(&d->out, &m[i].name);
            dump_text(d, ": ");
            const u8* f = p + m[i].offset;
            if (m[i].isRef) {
                dump_text(d, "&");
                dump_target(d, *(const u8* const*)f, m[i].type, depth + 1);
            } else dump_value(d, f, m[i].type, depth + 1);
            dump_text(d, "\n");
        }
        dump_indent(d, depth);
        dump_text(d, "}");
        return;
    }
    default: vizc_str_append_str(&d->out, &t->name); return;
    }
}

/* dump(x): "label = value\n" (or the value alone), printed in one piece. */
void vizc_dump(const void* p, const vizc_reflect_type* t, const char* label) {
    rt_dump* d = (rt_dump*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, sizeof(rt_dump));
    if (!d) return;
    d->label = label;
    d->seen[0] = p; /* the value itself: a reference back to it shows as <see label> */
    d->seenType[0] = t;
    d->count = 1;
    if (label) {
        dump_text(d, label);
        dump_text(d, " = ");
    }
    if (p) dump_value(d, (const u8*)p, t, 0);
    else dump_text(d, "null"); /* an empty reference */
    dump_text(d, "\n");
    vizc_print_str(&d->out);
    vizc_str_release(&d->out);
    HeapFree(GetProcessHeap(), 0, d);
}
