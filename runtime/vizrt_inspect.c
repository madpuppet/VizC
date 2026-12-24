/*
 * The live inspector's side inside a VIZC program (vizrt.c includes this file).
 *
 * inspect(x) and uninspect(x) keep a list of watched values in every build. A program built with
 * vizcomp --profile also starts an inspector thread before main, which serves a named pipe,
 * \\.\pipe\vizc-<pid>-<program>, to up to INSP_CLIENTS clients at once, each on a thread of its own, one request at a
 * time (examples/inspector has two, written in VIZC). Requests are single lines; every reply is lines ending with a line
 * holding only ".". Fields are separated by tabs.
 *
 *   status          "key value" lines: program, pid, frame, paused, threads, heap, heat, profile, calls, edges, tps, probe (what
 *                   timing a call adds to it, in ns)
 *   threads         index  os_id  state  name          (state: running, finished, sleep, mutex ..., paused)
 *   funcs           id  name                           (every function and method with a heat_map/profile_map id)
 *   structs         struct name  file  line
 *   static_edges    caller id  callee id               (resolved direct calls from all input files)
 *   edge_heat       two hex digits per observed pair, in edges order
 *   edges           caller id  callee id               (distinct direct calls since startup)
 *   heat            one line: two hex digits per function, heat_map by id
 *   profile         one line: profile_map by id, in ticks, separated by spaces
 *   calls           one line: call_map by id (calls in the last frame), separated by spaces
 *   spikes          one line: spike_map by id (the longest frame so far), in ticks, separated by spaces
 *   clear_spikes    ok                             (starts spike_map again at 0)
 *   heap            count  bytes  type                 (live new objects, grouped by type)
 *   values [depth]  depth  kind  name  type  value     (the value tree: sections globals, watched and heap; kind is
 *                                                       c for a node whose children follow, - for a leaf)
 *   value depth path      one value and what's in it, by its path, as values gives it: globals/game/party/[2]/name
 *   set path <tab> value  the value's new line          (a number, bool or enum entry, written while the program runs)
 *   pause, resume, step   ok                           (a pause holds the program in its next vizc_frame() call;
 *                                                       step lets one frame run; closing the last pipe resumes)
 *
 * A recording adds up whole frames, with nothing missed between requests (see rt_recorder in vizrt.c):
 *   record frames   ok                                (starts one of that many frames, in place of any other)
 *   record_stop     ok                                (ends it with the frames it has)
 *   record_status   state (none, armed, on, done)  frames so far  frames wanted
 *   record_frames   one line: the ticks each frame took, separated by spaces
 *   record_funcs    id  ticks  self  calls  allocations  bytes  longest frame   (totals; self leaves out what it called)
 *   record_edges    caller id (-1 for none: a thread's first)  callee id  calls  ticks
 *   mute times      id  calls a frame                  (stops timing the functions that, in the last recording, were called
 *                   100 times a frame or more and took less than this many times what timing a call costs, and gives
 *                   them: their time is their callers' from then on. 0 times everything again, as does closing the last pipe)
 *   record_worst    frame  its number in the recording  ticks, then that frame's functions as id  ticks  self  calls
 *                   allocations  bytes; for each of the slowest frames, slowest first
 *
 * Values are read through reflection while the program runs, so a value that's changing can be read torn; pause
 * for a steady view. The program's threads change the values while they're read, so nothing is read in place:
 * insp_read copies it first (ReadProcessMemory, which fails where a plain read would crash), and sizes and pointers
 * are only used from that copy. What can't be read shows as <unreadable>. The inspector thread uses no VIZC thread
 * context and doesn't count in heapAllocations().
 */

/* (CreateNamedPipeW and the other pipe functions are declared in vizrt_fs_win32.c.) */
__declspec(dllimport) u32 __stdcall GetCurrentProcessId(void);
__declspec(dllimport) u32 __stdcall GetModuleFileNameW(void* module, u16* name, u32 size);
__declspec(dllimport) int __stdcall ReadProcessMemory(HANDLE process, const void* from, void* to, usize size, usize* got);

/* ------------------------------------------------------------------ inspect(x) */

#define INSP_WATCH_MAX 256
#define INSP_NAME_MAX 64

typedef struct insp_watch {
    const void* addr;
    const vizc_reflect_type* type;
    char name[INSP_NAME_MAX];
} insp_watch;

static insp_watch insp_watches[INSP_WATCH_MAX];
static i32 insp_watch_count;
static void* insp_watch_lock; /* an SRWLOCK */

/* inspect(x) or inspect(x, name): adds x (or renames it, if it's already there) to the watched values. label is
   x as written (a variable or field chain), used when there's no name. A full list ignores more. */
void vizc_inspect_add(const void* addr, const vizc_reflect_type* t, const char* label, const vizc_str* name) {
    if (!addr || !t) return;
    AcquireSRWLockExclusive(&insp_watch_lock);
    i32 at = insp_watch_count;
    for (i32 i = 0; i < insp_watch_count; ++i)
        if (insp_watches[i].addr == addr && insp_watches[i].type == t) at = i;
    if (at < INSP_WATCH_MAX) {
        insp_watch* w = &insp_watches[at];
        w->addr = addr;
        w->type = t;
        i32 n = 0;
        if (name && name->size > 0)
            for (; n < name->size && n < INSP_NAME_MAX - 1; ++n) w->name[n] = name->data[n];
        else if (label)
            for (; label[n] && n < INSP_NAME_MAX - 1; ++n) w->name[n] = label[n];
        else
            for (; t->name.size > n && n < INSP_NAME_MAX - 1; ++n) w->name[n] = t->name.data[n];
        w->name[n] = 0;
        if (at == insp_watch_count) ++insp_watch_count;
    }
    ReleaseSRWLockExclusive(&insp_watch_lock);
}

/* uninspect(x): x is no longer watched (do this before a watched local goes out of scope). */
void vizc_inspect_remove(const void* addr, const vizc_reflect_type* t) {
    AcquireSRWLockExclusive(&insp_watch_lock);
    for (i32 i = 0; i < insp_watch_count; ++i)
        if (insp_watches[i].addr == addr && insp_watches[i].type == t) {
            for (i32 j = i + 1; j < insp_watch_count; ++j) insp_watches[j - 1] = insp_watches[j];
            --insp_watch_count;
            break;
        }
    ReleaseSRWLockExclusive(&insp_watch_lock);
}

/* ------------------------------------------------------------------ the server's state */

typedef struct vizc_reflect_method { /* reflect_method: name, heat_map id, return type, returnsRef, params, file, line */
    vizc_str name;
    i32 id;
    const void* returnType;
    u8 returnsRef;
    vizc_arr_view params;
    vizc_str file;
    i32 line;
} vizc_reflect_method;

typedef struct vizc_reflect_param { /* reflect_param: name, type, isRef */
    vizc_str name;
    const vizc_reflect_type* type;
    u8 isRef;
} vizc_reflect_param;

#define INSP_OUT_CAP (4 << 20)       /* a client's reply buffer, never grown */
#define INSP_OUT_STOP (INSP_OUT_CAP - 65536) /* no new value node starts past this */
#define INSP_ITEMS 64                /* array and hashtable items shown */
#define INSP_HEAP_TYPES 128          /* distinct types counted in the heap view */
#define INSP_HEAP_SHOWN 32           /* objects of each type shown in the value tree */
#define INSP_TEXT 200                /* bytes of a string shown */

static const u8* insp_globals;                  /* the implicit globals struct: a reference to each global */
static const vizc_reflect_type* insp_globals_type;
static const vizc_arr_view* insp_types;         /* reflect_types() */
static rt_dump* insp_d;                         /* the asking client's: its out is the reply; its seen list finds repeats */
static i32 insp_truncated;
static i32 insp_steps;                          /* frames to let through while paused */
static char insp_program[256];
static u16 insp_pipe[320];

static void out_text(const char* s) { dump_text(insp_d, s); }
static void out_bytes(const char* s, i32 n) { str_add(&insp_d->out, s, (usize)n); }
static void out_int(i64 v) { dump_int(insp_d, v); }
static void out_str(const vizc_str* s) { str_add(&insp_d->out, s->data, (usize)s->size); }
static void out_tab(void) { str_add(&insp_d->out, "\t", 1); }
static void out_nl(void) { str_add(&insp_d->out, "\n", 1); }

/* Copies of pages of the program's memory, each kept until the request is answered: most values are small and near the
   last one, and a ReadProcessMemory for each would make a reply several times slower (some of it holding rt_new_lock).
   Memory is readable or not a whole page at a time, so this can't fail where reading just the value would work. */
#define INSP_PAGE 4096
#define INSP_PAGES 256
typedef struct insp_pages {
    u64 at[INSP_PAGES]; /* the address each copy is of, 0 for none */
    u8 copy[INSP_PAGES][INSP_PAGE];
} insp_pages;
static insp_pages* insp_cache;

static void insp_forget_pages(void) { memset(insp_cache->at, 0, sizeof insp_cache->at); }

/* Copies n bytes of the program's live memory. 0 if they can't all be read (freed, or never an address). */
static i32 insp_read(void* to, const void* from, u64 n) {
    u64 at = (u64)from;
    u8* out = (u8*)to;
    while (n > 0) {
        u64 page = at & ~(u64)(INSP_PAGE - 1);
        u64 start = at - page;
        u64 part = INSP_PAGE - start < n ? INSP_PAGE - start : n;
        u32 slot = (u32)(page / INSP_PAGE % INSP_PAGES);
        if (page == 0) return 0; /* never mapped: null, or near it */
        if (insp_cache->at[slot] != page) {
            usize got = 0;
            insp_cache->at[slot] = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (const void*)page, insp_cache->copy[slot], INSP_PAGE, &got) ||
                got != INSP_PAGE)
                return 0;
            insp_cache->at[slot] = page;
        }
        memcpy(out, insp_cache->copy[slot] + start, (usize)part);
        out += part;
        at += part;
        n -= part;
    }
    return 1;
}

/* Whether n bytes look readable: the first and the last are. Only to show one <unreadable> for a whole value; it
   can change straight after, so what's in them is still read with insp_read. */
static i32 insp_readable(const void* p, u64 n) {
    u8 b;
    return insp_read(&b, p, 1) && (n < 2 || insp_read(&b, (const u8*)p + n - 1, 1));
}

/* Whether t, read from the program's memory, is one of its reflect_types (they're all in one table), rather than
   whatever was left in a pointer that was changing or freed. */
static i32 insp_is_type(const void* t) {
    if (!insp_types || !t) return 0;
    u64 at = (u64)t - (u64)insp_types->data;
    return at < (u64)insp_types->size * sizeof(vizc_reflect_type) && at % sizeof(vizc_reflect_type) == 0;
}

/* Text with tabs, newlines and other control bytes shown as spaces, so a field never breaks a line. */
static void out_safe(const char* s, i32 n) {
    for (i32 i = 0; i < n; ++i) {
        char c = s[i];
        if ((u8)c < 32 || c == 127) c = ' ';
        str_add(&insp_d->out, &c, 1);
    }
}

/* The text of a string in live memory, whose size and data are in s (a copy), cut to INSP_TEXT bytes: how many it
   put in text, or -1 if it can't be read. */
static i32 insp_text(char* text, const vizc_str* s) {
    i32 n = s->size < INSP_TEXT ? s->size : INSP_TEXT;
    if (n <= 0) return 0;
    return insp_read(text, s->data, (u64)n) ? n : -1;
}

/* A thread's name, which the thread can change. */
static void out_thread_name(const vizc_thread_ctx* c) {
    vizc_str s;
    char text[INSP_TEXT];
    if (insp_read(&s, &c->name, sizeof s)) out_safe(text, insp_text(text, &s));
}

/* A string value, quoted and escaped like dump(), cut to INSP_TEXT bytes. s is a copy of the string's size and data. */
static void out_string_value(const vizc_str* s) {
    static const char hex[] = "0123456789abcdef";
    char text[INSP_TEXT];
    i32 n = insp_text(text, s);
    if (n < 0) {
        out_text("<unreadable>");
        return;
    }
    out_text("\"");
    for (i32 i = 0; i < n; ++i) {
        u8 c = (u8)text[i];
        if (c == '"' || c == '\\') {
            char e[2] = {'\\', (char)c};
            out_bytes(e, 2);
        } else if (c == '\n') out_text("\\n");
        else if (c == '\t') out_text("\\t");
        else if (c == '\r') out_text("\\r");
        else if (c < 32 || c == 127) {
            char e[4] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
            out_bytes(e, 4);
        } else out_bytes((const char*)&c, 1);
    }
    out_text("\"");
    if (n < s->size) {
        out_text(" (");
        out_int(s->size);
        out_text(" bytes)");
    }
}

/* ------------------------------------------------------------------ the value tree */

static void insp_node(i32 depth, i32 maxDepth, const char* name, i32 nameLen, const u8* p, const vizc_reflect_type* t,
                      i32 isRef);

/* The start of a node's line: depth, kind, name, type ("&T" for a reference). */
static void node_head(i32 depth, char kind, const char* name, i32 nameLen, const vizc_reflect_type* t, i32 isRef) {
    out_int(depth);
    out_tab();
    out_bytes(&kind, 1);
    out_tab();
    out_safe(name, nameLen);
    out_tab();
    if (isRef) out_text("&");
    if (t) {
        if (t->type == RK_UNION) out_text("union ");
        out_str(&t->name);
    }
    out_tab();
}

/* "[i]" as a child's name. */
static i32 item_name(char* buf, i32 i) {
    char digits[12];
    i32 d = 0, n = 0;
    u32 v = (u32)i;
    do digits[d++] = (char)('0' + v % 10); while ((v /= 10) != 0);
    buf[n++] = '[';
    while (d) buf[n++] = digits[--d];
    buf[n++] = ']';
    return n;
}

static void insp_items(i32 depth, i32 maxDepth, const u8* p, i32 n, const vizc_reflect_type* item) {
    if (!item || n <= 0) return;
    i32 shown = n < INSP_ITEMS ? n : INSP_ITEMS;
    if (!insp_readable(p, (u64)shown * (u64)item->size)) return;
    for (i32 i = 0; i < shown; ++i) {
        char name[16];
        insp_node(depth, maxDepth, name, item_name(name, i), p + (u64)i * (u64)item->size, item, 0);
    }
    if (shown < n) {
        out_int(depth);
        out_text("\t-\t...\t\t");
        out_int(n - shown);
        out_text(" more\n");
    }
}

/* A thread variable's value, as dump() shows it. */
static void out_thread_value(const vizc_thread_rec* at) {
    vizc_thread_rec r;
    if (!at) {
        out_text("thread (not started)");
        return;
    }
    if (!insp_read(&r, at, sizeof r)) {
        out_text("<unreadable>");
        return;
    }
    out_text("thread ");
    out_string_value(&r.ctx.name);
    out_text(" (index ");
    out_int(r.ctx.index);
    out_text(r.done ? ", finished)" : ", running)");
}

/* A value shown on one line (dump_is_inline). */
static void out_inline_value(const u8* p, const vizc_reflect_type* t) {
    u64 copy[8] = {0}; /* the largest is a function value, 32 bytes */
    if (t->size < 0 || (u64)t->size > sizeof copy || (t->size > 0 && !insp_read(copy, p, (u64)t->size))) {
        out_text("<unreadable>");
        return;
    }
    if (t->type == RK_STRING) out_string_value((const vizc_str*)copy);
    else if (t->type == RK_FUNCTION) {
        const vizc_fn* f = (const vizc_fn*)copy;
        out_text(!f->action || f->action == (void*)vizc_fn_empty ? "(empty)" : "(set)");
    } else if (t->type == RK_THREAD) out_thread_value(*(const vizc_thread_rec* const*)copy);
    else dump_value(insp_d, (const u8*)copy, t, 0); /* numbers and the like: nothing to follow */
}

#define INSP_SLOTS 2048 /* bytes of a hashtable's slots read at a time */

/* Where a slot's item is, and the slot's size, as dump() reads them. */
static u32 insp_slot_layout(const vizc_reflect_type* t, u32* slotSize) {
    u32 size = t->itemIsRef ? 8 : (u32)t->itemType->size;
    u32 align = t->itemIsRef ? 8 : rt_align_of(t->itemType);
    u32 itemOffset = (9 + align - 1) / align * align;
    u32 slotAlign = align > 8 ? align : 8;
    *slotSize = (itemOffset + size + slotAlign - 1) / slotAlign * slotAlign;
    return itemOffset;
}

/* What a pointer or interface value at p refers to, and its type in *to. 0 if it's empty. */
static const u8* insp_target(const u8* p, const vizc_reflect_type* t, const vizc_reflect_type** to) {
    vizc_pointer v = {0}; /* { object, type }, or { object, vtable }: the vtable starts with the object's type */
    const void* type = 0;
    insp_read(&v, p, sizeof v);
    if (t->type == RK_POINTER) type = v.type;
    else if (v.object) insp_read(&type, v.type, sizeof type);
    if (!v.object || !insp_is_type(type)) return 0;
    *to = (const vizc_reflect_type*)type;
    return (const u8*)v.object;
}

/* The items of a hashtable, whose size, capacity and data are in h (a copy). */
static void insp_table(i32 depth, i32 maxDepth, const vizc_ht* h, const vizc_reflect_type* t) {
    u64 chunk[INSP_SLOTS / 8];
    u32 slotSize, itemOffset = insp_slot_layout(t, &slotSize);
    i32 perChunk = slotSize <= INSP_SLOTS ? (i32)(INSP_SLOTS / slotSize) : 1; /* of a huge slot, only its start */
    i32 shown = 0;
    for (i32 i = 0; i < h->capacity && shown < INSP_ITEMS; ++i) {
        i32 in = i % perChunk;
        if (in == 0) {
            i32 n = h->capacity - i < perChunk ? h->capacity - i : perChunk;
            u64 bytes = slotSize <= INSP_SLOTS ? (u64)n * slotSize : 16;
            if (!insp_read(chunk, h->data + (u64)i * slotSize, bytes)) return;
        }
        const u8* slot = (const u8*)chunk + (u64)in * slotSize;
        if (!slot[8]) continue;
        vizc_fmtspec hexSpec = rt_plain;
        hexSpec.type = 'x';
        hexSpec.alt = '#';
        char buf[24];
        vizc_str tmp = {0, (i32)sizeof buf, buf}; /* formatted into a stack buffer: no heap block */
        vizc_fmt_int(&tmp, *(const u64*)slot, 0, &hexSpec);
        const u8* item = h->data + (u64)i * slotSize + itemOffset; /* where it is, not the copy */
        if (t->itemIsRef) item = *(const u8* const*)(slot + itemOffset);
        insp_node(depth, maxDepth, tmp.data, tmp.size, item, t->itemType, t->itemIsRef);
        ++shown;
    }
}

static void insp_node(i32 depth, i32 maxDepth, const char* name, i32 nameLen, const u8* p, const vizc_reflect_type* t,
                      i32 isRef) {
    if (insp_d->out.size > INSP_OUT_STOP) {
        insp_truncated = 1;
        return;
    }
    if (!p || !t) {
        node_head(depth, '-', name, nameLen, t, isRef);
        out_text(p ? "?" : "null");
        out_nl();
        return;
    }
    if (!dump_is_inline(t) && !insp_readable(p, (u64)t->size)) {
        node_head(depth, '-', name, nameLen, t, isRef);
        out_text("<unreadable>");
        out_nl();
        return;
    }
    if (dump_is_inline(t)) {
        node_head(depth, '-', name, nameLen, t, isRef);
        out_inline_value(p, t);
        out_nl();
        return;
    }
    /* Something reached through a reference or pointer for the second time: shown once. */
    if (isRef) {
        for (i32 i = 0; i < insp_d->count; ++i)
            if (insp_d->seen[i] == p && insp_d->seenType[i] == t) {
                node_head(depth, '-', name, nameLen, t, isRef);
                out_text("<shown above>\n");
                return;
            }
        if (insp_d->count < DUMP_SEEN) {
            insp_d->seen[insp_d->count] = p;
            insp_d->seenType[insp_d->count] = t;
            ++insp_d->count;
        }
    }
    i32 deeper = depth + 1 < maxDepth;
    node_head(depth, deeper ? 'c' : '-', name, nameLen, t, isRef);
    switch (t->type) {
    case RK_STRUCT:
    case RK_UNION: {
        out_text(deeper ? "" : "{...}");
        out_nl();
        if (!deeper) return;
        const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data;
        for (i32 i = 0; i < t->members.size; ++i) {
            const u8* f = p + m[i].offset;
            if (m[i].isRef && !insp_read(&f, f, sizeof f)) f = 0;
            insp_node(depth + 1, maxDepth, m[i].name.data, m[i].name.size, f, m[i].type, m[i].isRef);
        }
        return;
    }
    case RK_ARRAY:
        out_text("[");
        out_int(t->count);
        out_text("]\n");
        if (deeper) insp_items(depth + 1, maxDepth, p, t->count, t->itemType);
        return;
    case RK_DYNARRAY: {
        vizc_arr a = {0};
        insp_read(&a, p, sizeof a);
        out_text("[");
        out_int(a.size);
        out_text("]\n");
        if (deeper) insp_items(depth + 1, maxDepth, (const u8*)a.data, a.size, t->itemType);
        return;
    }
    case RK_HASHTABLE: {
        vizc_ht h = {0};
        insp_read(&h, p, sizeof h);
        out_text("{");
        out_int(h.size);
        out_text("}\n");
        if (deeper && h.size > 0 && t->itemType) insp_table(depth + 1, maxDepth, &h, t);
        return;
    }
    case RK_POINTER:
    case RK_INTERFACE: {
        const vizc_reflect_type* pt = 0;
        const u8* object = insp_target(p, t, &pt);
        if (!object) {
            out_text("(empty)\n");
            return;
        }
        out_text("-> ");
        out_str(&pt->name);
        out_nl();
        if (deeper) insp_node(depth + 1, maxDepth, "*", 1, object, pt, 1);
        return;
    }
    default: out_nl(); return;
    }
}

/* ------------------------------------------------------------------ the requests */

// Compile-time metadata lives in the profiled executable. Older compilers leave these null.
static const char *insp_catalog, *insp_structs, *insp_static_edges;
void vizc_graph_init(const char* catalog, const char* structs, const char* edges) {
    insp_catalog = catalog;
    insp_structs = structs;
    insp_static_edges = edges;
}

static void insp_status(void) {
    out_text("program ");
    out_text(insp_program);
    out_text("\npid ");
    out_int(GetCurrentProcessId());
    out_text("\nframe ");
    out_int((i64)__atomic_load_n(&vizc_frames, __ATOMIC_RELAXED));
    out_text("\npaused ");
    out_int(__atomic_load_n(&vizc_inspect_pause, __ATOMIC_RELAXED));
    i32 threads = 0;
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx* c = rt_ctx_list; c; c = c->nextCtx) ++threads;
    ReleaseSRWLockExclusive(&rt_ctx_lock);
    out_text("\nthreads ");
    out_int(threads);
    i32 objects = 0;
    AcquireSRWLockExclusive(&rt_new_lock);
    for (vizc_new_hdr* h = rt_new_live; h; h = h->next) ++objects;
    ReleaseSRWLockExclusive(&rt_new_lock);
    out_text("\nheap ");
    out_int(objects);
    out_text("\nheat ");
    out_int(vizc_heat_map.size);
    out_text("\nprofile ");
    out_int(vizc_profile_map.size);
    out_text("\ncalls ");
    out_int(vizc_call_map.size);
    if (insp_catalog) out_text("\ngraph 2");
    out_text("\nedges ");
    out_int(rt_edges && !__atomic_load_n(&rt_edge_failed, __ATOMIC_RELAXED)
                ? __atomic_load_n(&rt_edge_count, __ATOMIC_ACQUIRE) : -2);
    out_text("\ntps ");
    out_int(timer_ticks_per_second());
    out_text("\nprobe ");
    out_int(rt_probe_ns);
    out_nl();
}

static void insp_threads(void) {
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx* c = rt_ctx_list; c; c = c->nextCtx) {
        out_int(c->index);
        out_tab();
        out_int(c->os_id);
        out_tab();
        const char* wait = __atomic_load_n(&c->wait, __ATOMIC_ACQUIRE);
        if (c->finished) out_text("finished");
        else if (!wait) out_text("running");
        else {
            out_text(wait);
            if (wait[0] == 'm' && wait[1] == 'u') { /* "mutex": who holds it */
                vizc_mutex m; /* it can be gone by now, like a joined thread's record */
                if (insp_read(&m, c->waitOn, sizeof m) && m.owner) {
                    out_text(" held by thread ");
                    out_int(m.owner - 1);
                }
            } else if (wait[0] == 'j') { /* "join": which thread */
                const vizc_thread_rec* r = (const vizc_thread_rec*)c->waitOn;
                i32 index;
                if (r && insp_read(&index, &r->ctx.index, sizeof index)) {
                    out_text(" thread ");
                    out_int(index);
                }
            }
        }
        out_tab();
        out_thread_name(c);
        out_nl();
    }
    ReleaseSRWLockExclusive(&rt_ctx_lock);
}

static void insp_edges(int heat) {
    static const char hex[] = "0123456789abcdef";
    if (!rt_edges) return;
    u64 now = __atomic_load_n(&vizc_frames, __ATOMIC_RELAXED);
    for (i32 i = 0; i < vizc_profile_map.size; ++i) {
        for (rt_call_edge* e = __atomic_load_n(&rt_edges[i], __ATOMIC_ACQUIRE); e; e = e->next) {
            if (heat) {
                u64 last = __atomic_load_n(&e->last_frame, __ATOMIC_RELAXED);
                u64 age = now > last ? now - last : 0;
                unsigned h = age >= 255 ? 0 : 255 - (unsigned)age;
                char two[2] = {hex[h >> 4], hex[h & 15]};
                out_bytes(two, 2);
            } else {
                out_int(i);
                out_tab();
                out_int(e->callee);
                out_nl();
            }
        }
    }
    if (heat) out_nl();
}

static void insp_funcs(void) {
    if (insp_catalog) { out_text(insp_catalog); return; }
    if (!insp_types) return;
    const vizc_reflect_type* types = (const vizc_reflect_type*)insp_types->data;
    for (i32 i = 0; i < insp_types->size; ++i) {
        const vizc_reflect_type* t = &types[i];
        if (t->type != RK_STRUCT) continue;
        const vizc_reflect_method* m = (const vizc_reflect_method*)t->methods.data;
        for (i32 j = 0; j < t->methods.size; ++j) {
            if (m[j].id < 0) continue;
            out_int(m[j].id);
            out_tab();
            if (t != insp_globals_type) {
                out_str(&t->name);
                out_text(".");
            }
            out_str(&m[j].name);
            out_tab();
            out_str(&m[j].file);
            out_tab();
            out_int(m[j].line);
            out_nl();
        }
    }
}

static void insp_heat(void) {
    static const char hex[] = "0123456789abcdef";
    const u8* h = (const u8*)vizc_heat_map.data;
    for (i32 i = 0; i < vizc_heat_map.size; ++i) {
        char two[2] = {hex[h[i] >> 4], hex[h[i] & 15]};
        out_bytes(two, 2);
    }
    out_nl();
}

static void insp_calls(void) {
    const u32* c = (const u32*)vizc_call_map.data;
    for (i32 i = 0; i < vizc_call_map.size; ++i) {
        if (i) out_text(" ");
        out_int(c[i]);
    }
    out_nl();
}

/* profile_map or spike_map */
static void insp_ticks(const vizc_arr* map) {
    const i64* p = (const i64*)map->data;
    for (i32 i = 0; i < map->size; ++i) {
        if (i) out_text(" ");
        out_int(p[i]);
    }
    out_nl();
}

typedef struct insp_group {
    const vizc_reflect_type* type;
    i32 count;
    u64 bytes;
} insp_group;

/* The live new objects by type, in the order first met. Called holding rt_new_lock. */
static i32 insp_heap_groups(insp_group* g) {
    i32 n = 0;
    for (vizc_new_hdr* h = rt_new_live; h; h = h->next) {
        const vizc_reflect_type* t = (const vizc_reflect_type*)h->type;
        i32 at = 0;
        while (at < n && g[at].type != t) ++at;
        if (at == n) {
            if (n == INSP_HEAP_TYPES) continue;
            g[n].type = t;
            g[n].count = 0;
            g[n].bytes = 0;
            ++n;
        }
        ++g[at].count;
        g[at].bytes += h->size;
    }
    return n;
}

static void insp_heap(void) {
    static insp_group groups[INSP_HEAP_TYPES];
    AcquireSRWLockExclusive(&rt_new_lock);
    i32 n = insp_heap_groups(groups);
    ReleaseSRWLockExclusive(&rt_new_lock);
    for (i32 i = 0; i < n; ++i) {
        out_int(groups[i].count);
        out_tab();
        out_int((i64)groups[i].bytes);
        out_tab();
        if (groups[i].type) out_str(&groups[i].type->name);
        else out_text("?");
        out_nl();
    }
}

static void insp_section(const char* name, const char* value) {
    out_text("0\tc\t");
    out_text(name);
    out_text("\t\t");
    out_text(value);
    out_nl();
}

/* The function or method with that heat_map id, and the type it's in (the globals' type for a function). */
static const vizc_reflect_method* insp_method(i32 id, const vizc_reflect_type** owner) {
    if (!insp_types) return 0;
    const vizc_reflect_type* types = (const vizc_reflect_type*)insp_types->data;
    for (i32 i = 0; i < insp_types->size; ++i) {
        const vizc_reflect_type* t = &types[i];
        if (t->type != RK_STRUCT) continue;
        const vizc_reflect_method* m = (const vizc_reflect_method*)t->methods.data;
        for (i32 j = 0; j < t->methods.size; ++j)
            if (m[j].id == id) {
                *owner = t;
                return &m[j];
            }
    }
    return 0;
}

/* locals: per thread stopped at a breakpoint, a section (its index and name, then where it stopped), and in it the
   function's this (for a method) and parameters, as the value tree. */
static void insp_locals(i32 maxDepth) {
    insp_truncated = 0;
    if (maxDepth < 1) maxDepth = 1;
    if (maxDepth > 32) maxDepth = 32;
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx* c = rt_ctx_list; c; c = c->nextCtx) {
        if (!__atomic_load_n(&c->halted, __ATOMIC_ACQUIRE)) continue;
        const vizc_reflect_type* owner = 0;
        const vizc_reflect_method* m = insp_method(c->breakId, &owner);
        insp_d->count = 0;
        out_text("0\tc\t#");
        out_int(c->index);
        if (c->name.size) out_text(" ");
        out_thread_name(c);
        out_text("\t\t");
        if (m && owner != insp_globals_type) {
            out_str(&owner->name);
            out_text(".");
        }
        if (m) out_str(&m->name);
        out_nl();
        if (!m || !c->frame) continue;
        i32 k = 0;
        if (owner != insp_globals_type && k < c->frameCount) insp_node(1, maxDepth, "this", 4, (const u8*)c->frame[k++], owner, 1);
        const vizc_reflect_param* ps = (const vizc_reflect_param*)m->params.data;
        for (i32 j = 0; j < m->params.size && k < c->frameCount; ++j) {
            const u8* p = (const u8*)c->frame[k++];
            if (ps[j].isRef && !insp_read(&p, p, sizeof p)) p = 0;
            insp_node(1, maxDepth, ps[j].name.data, ps[j].name.size, p, ps[j].type, ps[j].isRef);
        }
    }
    ReleaseSRWLockExclusive(&rt_ctx_lock);
    if (insp_truncated) out_text("0\t-\t...\t\t(cut short: too much to send)\n");
}

static void insp_values(i32 maxDepth) {
    insp_truncated = 0;
    if (maxDepth < 1) maxDepth = 1;
    if (maxDepth > 32) maxDepth = 32;
    /* globals: the globals struct's members are references to the globals */
    insp_d->count = 0;
    insp_section("globals", "");
    if (insp_globals && insp_globals_type) {
        const vizc_reflect_member* m = (const vizc_reflect_member*)insp_globals_type->members.data;
        for (i32 i = 0; i < insp_globals_type->members.size; ++i)
            insp_node(1, maxDepth, m[i].name.data, m[i].name.size, *(const u8* const*)(insp_globals + m[i].offset),
                      m[i].type, 0);
    }
    /* watched: inspect(x) */
    insp_d->count = 0;
    insp_section("watched", "");
    AcquireSRWLockExclusive(&insp_watch_lock);
    for (i32 i = 0; i < insp_watch_count; ++i) {
        i32 n = 0;
        while (insp_watches[i].name[n]) ++n;
        insp_node(1, maxDepth, insp_watches[i].name, n, (const u8*)insp_watches[i].addr, insp_watches[i].type, 0);
    }
    ReleaseSRWLockExclusive(&insp_watch_lock);
    /* heap: new objects by type, the first few of each */
    static insp_group groups[INSP_HEAP_TYPES];
    insp_d->count = 0;
    AcquireSRWLockExclusive(&rt_new_lock);
    i32 n = insp_heap_groups(groups);
    insp_section("heap", "");
    for (i32 g = 0; g < n && insp_d->out.size <= INSP_OUT_STOP; ++g) {
        const vizc_reflect_type* t = groups[g].type;
        out_text("1\tc\t");
        if (t) out_str(&t->name);
        else out_text("?");
        out_text("\t\t");
        out_int(groups[g].count);
        out_text(groups[g].count == 1 ? " object\n" : " objects\n");
        i32 shown = 0;
        for (vizc_new_hdr* h = rt_new_live; h && shown < INSP_HEAP_SHOWN; h = h->next) {
            if (h->type != t) continue;
            char name[16];
            i32 len = item_name(name, shown);
            name[0] = '#';
            --len; /* "#k" */
            insp_node(2, maxDepth, name, len, (const u8*)(h + 1), t, 0);
            ++shown;
        }
        if (shown < groups[g].count) {
            out_text("2\t-\t...\t\t");
            out_int(groups[g].count - shown);
            out_text(" more\n");
        }
    }
    ReleaseSRWLockExclusive(&rt_new_lock);
    if (insp_truncated) out_text("0\t-\t...\t\t(cut short: too much to send)\n");
}

/* ------------------------------------------------------------------ one value, by its path */

static i32 name_is(const vizc_str* name, const char* s, i32 n) {
    return name->size == n && memcmp(name->data, s, (usize)n) == 0;
}

/* The number in s (decimal, or hex after 0x), or -1 if it isn't all one. */
static i64 insp_number(const char* s, i32 n) {
    u64 v = 0;
    i32 hex = n > 2 && s[0] == '0' && s[1] == 'x';
    if (n <= 0) return -1;
    for (i32 i = hex ? 2 : 0; i < n; ++i) {
        char c = s[i];
        u32 digit = c >= '0' && c <= '9' ? (u32)(c - '0') : hex && c >= 'a' && c <= 'f' ? (u32)(c - 'a') + 10 : 99;
        if (digit == 99) return -1;
        v = v * (hex ? 16 : 10) + digit;
    }
    return (i64)v;
}

/* The k in "[k]" or "#k", or -1. */
static i64 insp_index(const char* s, i32 n) {
    if (n > 2 && s[0] == '[' && s[n - 1] == ']') return insp_number(s + 1, n - 2);
    return n > 1 && s[0] == '#' ? insp_number(s + 1, n - 1) : -1;
}

typedef struct insp_place { /* a value: *p of type t, reached through a reference or not. No p: there isn't one */
    const u8* p;
    const vizc_reflect_type* t;
    i32 isRef;
} insp_place;

static insp_place insp_member(insp_place at, const char* s, i32 n) {
    insp_place none = {0}, to = {0};
    const vizc_reflect_type* t = at.t;
    switch (t->type) {
    case RK_STRUCT:
    case RK_UNION: {
        const vizc_reflect_member* m = (const vizc_reflect_member*)t->members.data;
        for (i32 i = 0; i < t->members.size; ++i) {
            if (!name_is(&m[i].name, s, n)) continue;
            to.p = at.p + m[i].offset;
            to.t = m[i].type;
            to.isRef = m[i].isRef;
            if (to.isRef && !insp_read(&to.p, to.p, sizeof to.p)) return none;
            return to;
        }
        return none;
    }
    case RK_ARRAY:
    case RK_DYNARRAY: {
        vizc_arr a = {0};
        i64 i = insp_index(s, n);
        if (t->type == RK_ARRAY) a.size = t->count, a.data = (void*)at.p;
        else insp_read(&a, at.p, sizeof a);
        if (i < 0 || i >= a.size || !t->itemType) return none;
        to.p = (const u8*)a.data + i * t->itemType->size;
        to.t = t->itemType;
        return to;
    }
    case RK_HASHTABLE: {
        vizc_ht h = {0};
        if (n < 3 || s[0] != '0' || s[1] != 'x' || !t->itemType || !insp_read(&h, at.p, sizeof h)) return none;
        i64 hash = insp_number(s, n);
        u32 slotSize, itemOffset = insp_slot_layout(t, &slotSize);
        for (i32 i = 0; i < h.capacity; ++i) {
            u64 slot[2];
            const u8* where = h.data + (u64)i * slotSize;
            if (!insp_read(slot, where, sizeof slot)) return none;
            if (!*((const u8*)slot + 8) || (i64)slot[0] != hash) continue;
            to.p = where + itemOffset;
            to.t = t->itemType;
            to.isRef = t->itemIsRef;
            if (to.isRef && !insp_read(&to.p, to.p, sizeof to.p)) return none;
            return to;
        }
        return none;
    }
    case RK_POINTER:
    case RK_INTERFACE:
        if (n != 1 || s[0] != '*') return none;
        to.p = insp_target(at.p, t, &to.t);
        to.isRef = 1;
        return to;
    default: return none;
    }
}

/* The value at a path: the names that values gives from the root down, with / between them. It starts at globals/name,
   watched/name or heap/type/#k. *last is where the last name starts. */
static insp_place insp_find(const char* path, i32 n, i32* last) {
    insp_place at = {0};
    i32 part[3] = {0, 0, 0}, parts = 0, i = 0;
    for (; i <= n && parts < 3; ++i) /* the ends of the first three names */
        if (i == n || path[i] == '/') part[parts++] = i;
    if (parts < 2) return at;
    const char* name = path + part[0] + 1;
    i32 len = part[1] - part[0] - 1, from = part[1];
    *last = part[0] + 1;
    vizc_str root = {part[0], 0, (char*)path};
    if (name_is(&root, "globals", 7) && insp_globals && insp_globals_type) {
        const vizc_reflect_member* m = (const vizc_reflect_member*)insp_globals_type->members.data;
        for (i32 k = 0; k < insp_globals_type->members.size; ++k)
            if (name_is(&m[k].name, name, len)) {
                at.p = *(const u8* const*)(insp_globals + m[k].offset);
                at.t = m[k].type;
            }
    } else if (name_is(&root, "watched", 7)) {
        AcquireSRWLockExclusive(&insp_watch_lock);
        for (i32 k = 0; k < insp_watch_count; ++k) {
            vizc_str watch = {0, 0, insp_watches[k].name};
            while (watch.data[watch.size]) ++watch.size;
            if (name_is(&watch, name, len)) {
                at.p = (const u8*)insp_watches[k].addr;
                at.t = insp_watches[k].type;
            }
        }
        ReleaseSRWLockExclusive(&insp_watch_lock);
    } else if (name_is(&root, "heap", 4) && parts == 3) {
        i64 k = insp_index(path + part[1] + 1, part[2] - part[1] - 1);
        AcquireSRWLockExclusive(&rt_new_lock);
        for (vizc_new_hdr* h = rt_new_live; h && k >= 0 && !at.p; h = h->next) {
            const vizc_reflect_type* t = (const vizc_reflect_type*)h->type;
            if (!t || !name_is(&t->name, name, len) || k-- > 0) continue;
            at.p = (const u8*)(h + 1);
            at.t = t;
        }
        ReleaseSRWLockExclusive(&rt_new_lock);
        *last = part[1] + 1;
        from = part[2];
    }
    while (from < n && at.p && at.t) {
        i32 end = from + 1;
        while (end < n && path[end] != '/') ++end;
        *last = from + 1;
        at = insp_member(at, path + from + 1, end - from - 1);
        from = end;
    }
    if (from < n) at.t = 0; /* something on the way was null */
    return at;
}

static void insp_no_value(const char* path, i32 n) {
    out_text("error there's no value at '");
    out_safe(path, n);
    out_text("'\n");
}

/* "value <depth> <path>" */
static void insp_value(const char* line, i32 n) {
    i32 at = 6, depth = 0, last = 0;
    while (at < n && line[at] >= '0' && line[at] <= '9' && depth < 100) depth = depth * 10 + (line[at++] - '0');
    while (at < n && line[at] == ' ') ++at;
    insp_place v = insp_find(line + at, n - at, &last);
    if (!v.t) { /* a null reference has a type, and is shown as null */
        insp_no_value(line + at, n - at);
        return;
    }
    insp_truncated = 0;
    insp_d->count = 0;
    insp_node(0, depth < 1 ? 1 : depth > 32 ? 32 : depth, line + at + last, n - at - last, v.p, v.t, v.isRef);
    if (insp_truncated) out_text("0\t-\t...\t\t(cut short: too much to send)\n");
}

__declspec(dllimport) int __stdcall WriteProcessMemory(HANDLE process, void* to, const void* from, usize size, usize* put);

/* "set <path><tab><value>": changes a number, bool, enum or atomic of one. */
static void insp_set(const char* line, i32 n) {
    i32 at = 4, tab = 4, last = 0;
    while (tab < n && line[tab] != '\t') ++tab;
    insp_place v = insp_find(line + at, tab - at, &last);
    if (!v.p || !v.t) {
        insp_no_value(line + at, tab - at);
        return;
    }
    const vizc_reflect_type* t = v.t;
    if (t->type == RK_ATOMIC && t->itemType) t = t->itemType;
    vizc_str text = {tab < n ? n - tab - 1 : 0, 0, (char*)line + (tab < n ? tab + 1 : n)};
    i32 ok = 0, number = text.size > 0, whole = 1;
    for (i32 i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '.' || c == 'e' || c == 'E' || (c == '+' && i)) whole = 0;
        else if ((c < '0' || c > '9') && c != '-') number = 0;
    }
    union { i64 i; double d; float f; u8 b[8]; } to = {0};
    u64 bits = (u64)t->size * 8;
    switch (t->type) {
    case RK_I8: case RK_I16: case RK_I32: case RK_I64: {
        i64 high = (i64)(~0ull >> (65 - bits));
        to.i = str_to_int(&text, -high - 1, high);
        ok = number && whole;
        break;
    }
    case RK_U8: case RK_U16: case RK_U32:
        to.i = str_to_int(&text, 0, (i64)(~0ull >> (64 - bits)));
        ok = number && whole && text.data[0] != '-';
        break;
    case RK_U64:
        to.i = insp_number(text.data, text.size);
        ok = number && whole && text.data[0] != '-';
        break;
    case RK_F32: to.f = vizc_str_to_f32(&text); ok = number; break;
    case RK_F64: to.d = vizc_str_to_f64(&text); ok = number; break;
    case RK_BOOL:
        to.b[0] = name_is(&text, "true", 4) || name_is(&text, "1", 1);
        ok = to.b[0] || name_is(&text, "false", 5) || name_is(&text, "0", 1);
        break;
    case RK_ENUM: ok = vizc_enum_from_str(&text, t, &to); break;
    default:
        out_text("error only numbers, bools and enums can be set, and this is a ");
        out_str(&v.t->name);
        out_nl();
        return;
    }
    if (!ok) {
        out_text("error '");
        out_safe(text.data, text.size);
        out_text("' isn't a value of type ");
        out_str(&t->name);
        out_nl();
        return;
    }
    usize put = 0;
    if (!WriteProcessMemory(GetCurrentProcess(), (void*)v.p, &to, (usize)t->size, &put)) {
        out_text("error it can't be written\n");
        return;
    }
    insp_forget_pages();
    insp_d->count = 0;
    insp_node(0, 1, line + at + last, tab - at - last, v.p, v.t, v.isRef);
}

/* ------------------------------------------------------------------ recordings */

/* "record <frames>". The buffers are made the first time, and kept. */
static void insp_record(const char* line, i32 n) {
    rt_recorder* r = &rt_rec;
    usize count = (usize)vizc_profile_map.size;
    i64 want = insp_number(line + 7, n - 7);
    if (want < 1 || want > REC_FRAMES) {
        out_text("error record takes 1 to 36000 frames\n");
        return;
    }
    if (!r->frameTicks) {
        i64* totals = (i64*)HeapAlloc(GetProcessHeap(), 0, count * (1 + REC_KINDS * (2 + REC_WORST)) * 8);
        i64* frames = (i64*)HeapAlloc(GetProcessHeap(), 0, REC_FRAMES * 8);
        if (!totals || !frames || !count) {
            out_text("error not enough memory\n");
            return;
        }
        r->totals = totals;
        r->now = totals + count * REC_KINDS;
        for (i32 i = 0; i < REC_WORST; ++i) r->worstData[i] = totals + count * REC_KINDS * (usize)(2 + i);
        r->most = totals + count * REC_KINDS * (2 + REC_WORST);
        r->frameTicks = frames;
    }
    AcquireSRWLockExclusive(&rt_rec_lock);
    memset(r->totals, 0, count * REC_KINDS * 8);
    memset(r->most, 0, count * 8);
    r->frames = r->worst = 0;
    r->want = (i32)want;
    __atomic_store_n(&r->state, REC_ARMED, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&rt_rec_lock);
    out_text("ok\n");
}

static void insp_record_stop(void) {
    AcquireSRWLockExclusive(&rt_rec_lock);
    if (rt_rec.state == REC_ON) rt_rec_edges(1);
    if (rt_rec.state == REC_ON || rt_rec.state == REC_ARMED) rt_rec.state = rt_rec.frames > 0 ? REC_DONE : REC_NONE;
    ReleaseSRWLockExclusive(&rt_rec_lock);
    out_text("ok\n");
}

static void insp_record_status(void) {
    static const char* const names[] = {"none", "armed", "on", "done"};
    AcquireSRWLockExclusive(&rt_rec_lock);
    out_text(names[rt_rec.state]);
    out_tab();
    out_int(rt_rec.frames);
    out_tab();
    out_int(rt_rec.want);
    out_nl();
    ReleaseSRWLockExclusive(&rt_rec_lock);
}

/* A line for each function that did anything: its counts, and its longest frame if most isn't 0. */
static void insp_record_rows(const i64* data, const i64* most) {
    i32 n = vizc_profile_map.size;
    for (i32 i = 0; i < n; ++i) {
        i32 any = 0;
        for (i32 k = 0; k < REC_KINDS; ++k) any |= data[i + (usize)n * k] != 0;
        if (!any) continue;
        out_int(i);
        for (i32 k = 0; k < REC_KINDS; ++k) {
            out_tab();
            out_int(data[i + (usize)n * k]);
        }
        if (most) {
            out_tab();
            out_int(most[i]);
        }
        out_nl();
    }
}

/* "mute <times>" */
static void insp_mute(i64 times) {
    i32 n = vizc_profile_map.size;
    if (!rt_muted) return;
    if (times <= 0) {
        for (i32 i = 0; i < n; ++i) __atomic_store_n(&rt_muted[i], 0, __ATOMIC_RELAXED);
        out_text("ok\n");
        return;
    }
    const rt_recorder* r = &rt_rec;
    if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != REC_DONE) {
        out_text("error there's no finished recording\n");
        return;
    }
    i64 tps = timer_ticks_per_second();
    for (i32 i = 0; i < n; ++i) {
        i64 calls = r->totals[i + (usize)n * REC_CALLS], self = r->totals[i + (usize)n * REC_SELF];
        if (calls / r->frames < 100 || self * (1000000000 / tps) >= calls * rt_probe_ns * times) continue;
        __atomic_store_n(&rt_muted[i], 1, __ATOMIC_RELAXED);
        out_int(i);
        out_tab();
        out_int(calls / r->frames);
        out_nl();
    }
}

/* The parts of a finished recording: 'r' frames, 'u' funcs, 'd' edges, 'o' worst (the second letters). vizc_frame()
   leaves one that's done alone. */
static void insp_record_get(char part) {
    rt_recorder* r = &rt_rec;
    if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != REC_DONE) {
        out_text("error there's no finished recording\n");
        return;
    }
    if (part == 'r') {
        for (i32 i = 0; i < r->frames; ++i) {
            if (i) out_text(" ");
            out_int(r->frameTicks[i]);
        }
        out_nl();
    } else if (part == 'u') insp_record_rows(r->totals, r->most);
    else if (part == 'o') {
        for (i32 i = 0; i < r->worst; ++i) {
            out_text("frame\t");
            out_int(r->worstFrame[i]);
            out_tab();
            out_int(r->frameTicks[r->worstFrame[i]]);
            out_nl();
            insp_record_rows(r->worstData[i], 0);
        }
    } else if (rt_edges) {
        i32 n = vizc_profile_map.size;
        for (i32 i = 0; i <= n; ++i)
            for (rt_call_edge* e = __atomic_load_n(&rt_edges[i], __ATOMIC_ACQUIRE); e; e = e->next) {
                if (e->toCalls <= e->fromCalls && e->toTicks <= e->fromTicks) continue;
                out_int(i < n ? i : -1);
                out_tab();
                out_int(e->callee);
                out_tab();
                out_int(e->toCalls - e->fromCalls);
                out_tab();
                out_int(e->toTicks - e->fromTicks);
                out_nl();
            }
    }
}

/* Pausing: vizc_frame() calls this while vizc_inspect_pause is set, on the thread that called it. */
static void rt_inspect_paused(void) {
    rt_wait_mark("paused", 0);
    while (__atomic_load_n(&vizc_inspect_pause, __ATOMIC_ACQUIRE)) {
        i32 s = __atomic_load_n(&insp_steps, __ATOMIC_ACQUIRE);
        if (s > 0 && __atomic_compare_exchange_n(&insp_steps, &s, s - 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
        Sleep(2);
    }
    rt_wait_mark(0, 0);
}

/* A thread reached a function with a breakpoint: it waits there until the inspector says to continue. */
static void rt_break_hit(vizc_thread_ctx* c, i32 id) {
    c->breakId = id;
    __atomic_store_n(&c->halted, 1, __ATOMIC_RELEASE);
    rt_wait_mark("breakpoint", 0);
    while (__atomic_load_n(&c->halted, __ATOMIC_ACQUIRE)) Sleep(2);
    rt_wait_mark(0, 0);
}

/* Every thread stopped at a breakpoint goes on. */
static void insp_continue(void) {
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx* c = rt_ctx_list; c; c = c->nextCtx) __atomic_store_n(&c->halted, 0, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&rt_ctx_lock);
}

/* The threads stopped at a breakpoint, one line each: index, the function's id, its call stack's ids (outermost
   first, space-separated, then " ..." if it was deeper than VIZC_STACK_MAX), name. */
static void insp_halted(void) {
    AcquireSRWLockExclusive(&rt_ctx_lock);
    for (vizc_thread_ctx* c = rt_ctx_list; c; c = c->nextCtx) {
        if (!__atomic_load_n(&c->halted, __ATOMIC_ACQUIRE)) continue;
        out_int(c->index);
        out_tab();
        out_int(c->breakId);
        out_tab();
        i32 depth = c->depth < VIZC_STACK_MAX ? c->depth : VIZC_STACK_MAX;
        for (i32 i = 0; i < depth; ++i) {
            if (i) out_text(" ");
            out_int(c->stack[i]);
        }
        if (c->depth > VIZC_STACK_MAX) out_text(" ...");
        out_tab();
        out_thread_name(c);
        out_nl();
    }
    ReleaseSRWLockExclusive(&rt_ctx_lock);
}

/* "break <id>" or "unbreak <id>": sets or clears a breakpoint. */
static void insp_break(const char* line, i32 n, i32 from, u8 on) {
    i32 id = 0;
    for (i32 i = from; i < n; ++i)
        if (line[i] >= '0' && line[i] <= '9') id = id * 10 + (line[i] - '0');
    if (!vizc_break_map || id >= vizc_profile_map.size) {
        out_text("error build with --profile for breakpoints\n");
        return;
    }
    __atomic_store_n(&vizc_break_map[id], on, __ATOMIC_RELEASE);
    out_text("ok\n");
}

/* The inspector went: no breakpoints, and nothing stopped at one. */
static void insp_clear_breaks(void) {
    if (vizc_break_map)
        for (i32 i = 0; i < vizc_profile_map.size; ++i) __atomic_store_n(&vizc_break_map[i], 0, __ATOMIC_RELEASE);
    insp_continue();
}

static i32 word_is(const char* line, i32 n, const char* word) {
    i32 i = 0;
    for (; word[i]; ++i)
        if (i >= n || line[i] != word[i]) return 0;
    return i == n || line[i] == ' ';
}

static void insp_request(const char* line, i32 n) {
    insp_d->out.size = 0;
    insp_forget_pages();
    if (word_is(line, n, "status")) insp_status();
    else if (word_is(line, n, "threads")) insp_threads();
    else if (word_is(line, n, "funcs")) insp_funcs();
    else if (word_is(line, n, "edges")) insp_edges(0);
    else if (word_is(line, n, "edge_heat")) insp_edges(1);
    else if (word_is(line, n, "structs") && insp_structs) out_text(insp_structs);
    else if (word_is(line, n, "static_edges") && insp_static_edges) out_text(insp_static_edges);
    else if (word_is(line, n, "heat")) insp_heat();
    else if (word_is(line, n, "profile")) insp_ticks(&vizc_profile_map);
    else if (word_is(line, n, "spikes")) insp_ticks(&vizc_spike_map);
    else if (word_is(line, n, "clear_spikes")) {
        clear_spikes();
        out_text("ok\n");
    }
    else if (word_is(line, n, "calls")) insp_calls();
    else if (word_is(line, n, "halted")) insp_halted();
    else if (word_is(line, n, "locals")) {
        i32 depth = 0;
        for (i32 i = 6; i < n; ++i)
            if (line[i] >= '0' && line[i] <= '9') depth = depth * 10 + (line[i] - '0');
        insp_locals(depth ? depth : 8);
    }
    else if (word_is(line, n, "break")) insp_break(line, n, 6, 1);
    else if (word_is(line, n, "unbreak")) insp_break(line, n, 8, 0);
    else if (word_is(line, n, "continue")) {
        insp_continue();
        out_text("ok\n");
    }
    else if (word_is(line, n, "heap")) insp_heap();
    else if (word_is(line, n, "value")) insp_value(line, n);
    else if (word_is(line, n, "set")) insp_set(line, n);
    else if (word_is(line, n, "record")) insp_record(line, n);
    else if (word_is(line, n, "mute")) insp_mute(insp_number(line + 5, n - 5));
    else if (word_is(line, n, "record_stop")) insp_record_stop();
    else if (word_is(line, n, "record_status")) insp_record_status();
    else if (word_is(line, n, "record_frames")) insp_record_get('r');
    else if (word_is(line, n, "record_funcs")) insp_record_get('u');
    else if (word_is(line, n, "record_edges")) insp_record_get('d');
    else if (word_is(line, n, "record_worst")) insp_record_get('o');
    else if (word_is(line, n, "values")) {
        i32 depth = 0;
        for (i32 i = 6; i < n; ++i)
            if (line[i] >= '0' && line[i] <= '9') depth = depth * 10 + (line[i] - '0');
        insp_values(depth ? depth : 8);
    } else if (word_is(line, n, "pause")) {
        __atomic_store_n(&insp_steps, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&vizc_inspect_pause, 1, __ATOMIC_RELEASE);
        out_text("ok\n");
    } else if (word_is(line, n, "resume")) {
        __atomic_store_n(&vizc_inspect_pause, 0, __ATOMIC_RELEASE);
        out_text("ok\n");
    } else if (word_is(line, n, "step")) {
        __atomic_fetch_add(&insp_steps, 1, __ATOMIC_ACQ_REL);
        out_text("ok\n");
    } else {
        out_text("error unknown request '");
        out_safe(line, n);
        out_text("'\n");
    }
    out_text(".\n");
}

/* A client. Each has its own reply buffer, so one that's slow to read its reply doesn't hold up another. */
#define INSP_CLIENTS 4
typedef struct insp_client {
    HANDLE pipe;
    rt_dump d;
    insp_pages pages;
} insp_client;
static void* insp_request_lock; /* an SRWLOCK: one request at a time, with insp_d and insp_cache the asking client's */
static i32 insp_clients;

static i32 insp_send(insp_client* c) {
    i32 total = 0, size = c->d.out.size;
    while (total < size) {
        u32 put = 0;
        if (!WriteFile(c->pipe, c->d.out.data + total, (u32)(size - total), &put, 0) || put == 0) return 0;
        total += (i32)put;
    }
    return 1;
}

/* One client: requests until it goes. */
static void insp_serve(insp_client* client) {
    char line[1024];
    i32 used = 0;
    for (;;) {
        char buf[512];
        u32 got = 0;
        if (!ReadFile(client->pipe, buf, sizeof buf, &got, 0) || got == 0) return;
        for (u32 i = 0; i < got; ++i) {
            char c = buf[i];
            if (c == '\n') {
                if (used > 0 && line[used - 1] == '\r') --used;
                AcquireSRWLockExclusive(&insp_request_lock);
                insp_d = &client->d;
                insp_cache = &client->pages;
                insp_request(line, used);
                ReleaseSRWLockExclusive(&insp_request_lock);
                if (!insp_send(client)) return;
                used = 0;
            } else if (used < (i32)sizeof line) line[used++] = c;
        }
    }
}

static u32 __stdcall insp_client_main(void* p) {
    insp_client* client = (insp_client*)p;
    insp_serve(client);
    DisconnectNamedPipe(client->pipe);
    CloseHandle(client->pipe);
    AcquireSRWLockExclusive(&insp_request_lock);
    if (--insp_clients == 0) { /* the last inspector went: don't stay paused */
        __atomic_store_n(&vizc_inspect_pause, 0, __ATOMIC_RELEASE);
        insp_clear_breaks();
        if (rt_muted) memset(rt_muted, 0, (usize)vizc_profile_map.size);
    }
    ReleaseSRWLockExclusive(&insp_request_lock);
    HeapFree(GetProcessHeap(), 0, client->d.out.data);
    HeapFree(GetProcessHeap(), 0, client);
    return 0;
}

static insp_client* insp_new_client(HANDLE pipe) {
    insp_client* c = (insp_client*)HeapAlloc(GetProcessHeap(), 8 /* HEAP_ZERO_MEMORY */, sizeof *c);
    if (!c) return 0;
    /* The reply buffer: one block, never grown, and not counted by heapAllocations(). */
    c->d.out.data = (char*)HeapAlloc(GetProcessHeap(), 0, INSP_OUT_CAP);
    if (!c->d.out.data) {
        HeapFree(GetProcessHeap(), 0, c);
        return 0;
    }
    c->d.out.capacity = INSP_OUT_CAP;
    c->pipe = pipe;
    return c;
}

static u32 __stdcall insp_main(void* unused) {
    (void)unused;
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(insp_pipe, 3 /* PIPE_ACCESS_DUPLEX */,
                                       8 /* PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS */,
                                       INSP_CLIENTS, 65536, 65536, 0, 0);
        if (pipe == FS_INVALID_HANDLE) {
            if (GetLastError() != FS_ERROR_PIPE_BUSY) return 0;
            Sleep(50); /* that's all the clients there can be, until one goes */
            continue;
        }
        if (ConnectNamedPipe(pipe, 0) || GetLastError() == FS_ERROR_PIPE_CONNECTED) {
            insp_client* c = insp_new_client(pipe);
            if (c) {
                AcquireSRWLockExclusive(&insp_request_lock);
                ++insp_clients;
                ReleaseSRWLockExclusive(&insp_request_lock);
                u32 id = 0;
                HANDLE t = CreateThread(0, 0, insp_client_main, c, 0, &id);
                if (t) CloseHandle(t);
                else insp_client_main(c); /* on this thread, then */
                continue;
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

static void insp_add_wide(i32* n, const char* s) {
    while (*s && *n < 300) insp_pipe[(*n)++] = (u16)*s++;
}

/* Before main, with --profile: remembers the reflection data and starts the inspector thread. */
void vizc_inspect_start(const void* globals, const vizc_reflect_type* globalsType, const vizc_arr_view* types) {
    vizc_threads_init(); /* the main thread's context, for the thread list */
    insp_globals = (const u8*)globals;
    insp_globals_type = globalsType;
    insp_types = types;
    /* The program's name, from its exe: "C:\x\bouncing_quad.exe" -> "bouncing_quad". */
    u16 path[260];
    u32 len = GetModuleFileNameW(0, path, 260);
    u32 start = 0, end = len;
    for (u32 i = 0; i < len; ++i)
        if (path[i] == '\\' || path[i] == '/') start = i + 1;
    if (end >= start + 4 && path[end - 4] == '.') end -= 4;
    i32 bytes = WideCharToMultiByte(FS_CP_UTF8, 0, path + start, (int)(end - start), insp_program,
                                    (int)sizeof insp_program - 1, 0, 0);
    insp_program[bytes > 0 ? bytes : 0] = 0;
    /* \\.\pipe\vizc-<pid>-<program> */
    i32 n = 0;
    insp_add_wide(&n, "\\\\.\\pipe\\vizc-");
    char digits[12];
    i32 d = 0;
    u32 pid = GetCurrentProcessId();
    do digits[d++] = (char)('0' + pid % 10); while ((pid /= 10) != 0);
    while (d) insp_pipe[n++] = (u16)digits[--d];
    insp_pipe[n++] = '-';
    for (u32 i = start; i < end && n < 310; ++i) insp_pipe[n++] = path[i];
    insp_pipe[n] = 0;
    u32 id = 0;
    HANDLE t = CreateThread(0, 0, insp_main, 0, 0, &id);
    if (t) CloseHandle(t);
}
