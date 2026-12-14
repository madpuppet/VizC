/*
 * Named pipes for --target amiga, between the threads of a program or between VizC programs. vizrt_fs_amiga.c includes this
 * file. AmigaOS has no such thing that's there on every Amiga, but programs share their memory, so a pipe is two buffers
 * and the list of threads waiting for them. A server end is a public message port, for others to find it by: nothing is
 * ever sent to it.
 *
 * Everything here that programs share is used between Forbid and Permit. Memory isn't in the program's own list, as the end
 * that's closed last frees it.
 */
#define PIPE_SIZE 4096
#define PIPE_MAGIC 0x565a5031 /* VZP1: to change with rt_pipe, so that programs built before that aren't connected */
typedef struct rt_queue { i32 at, size; u8 data[PIPE_SIZE]; } rt_queue;
typedef struct rt_pipe {
    i32 users;           /* the ends that are open, and the threads waiting in it */
    i32 connected;       /* a client has been here */
    i32 open[2];         /* 0: the server's end, 1: the client's */
    rt_waiter* waiters;  /* of either program */
    rt_queue to[2];      /* 0: to the server, 1: to the client */
} rt_pipe;
typedef struct rt_server {
    struct MsgPort port; /* in exec's list */
    u32 magic;
    rt_pipe* pipe;       /* 0 after pipe_disconnect, until pipe_accept */
    char name[1];        /* the port's: PIPE_PREFIX, then the pipe's */
} rt_server;
typedef struct rt_end { /* what fs_open.handle is for FS_PIPE */
    i32 client;
    rt_pipe* pipe;       /* a client's */
    rt_server* server;   /* a server's */
    u32 server_size;
} rt_end;
#define PIPE_PREFIX "VizC pipe "
#define PIPE_PREFIX_SIZE (sizeof PIPE_PREFIX - 1)

static unsigned long rt_strlen(const char* s); /* vizrt_debug.c */

static i32 pipe_folder(const char* name, i32 size) { /* it starts with \\.\pipe\ */
    static const char folder[] = "\\\\.\\pipe\\";
    if (size < (i32)sizeof folder - 1) return 0;
    for (u32 i = 0; i < sizeof folder - 1; ++i)
        if (name[i] != folder[i] && (name[i] | 32) != folder[i]) return 0;
    return sizeof folder - 1;
}
static i32 pipe_same(const char* a, const char* b) { /* upper and lower case are the same, as on Windows */
    for (;; ++a, ++b) {
        char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static rt_pipe* pipe_new(void) {
    rt_pipe* p = AllocMem(sizeof *p, MEMF_PUBLIC);
    if (!p) return 0;
    memset(p, 0, sizeof *p - sizeof p->to);
    p->users = p->open[0] = 1;
    p->to[0].at = p->to[0].size = p->to[1].at = p->to[1].size = 0;
    return p;
}
static void pipe_leave(rt_pipe* p) { /* Forbid first */
    if (--p->users) rt_wake(&p->waiters, p, 1);
    else FreeMem(p, sizeof *p);
}
static void pipe_release(rt_pipe* p, i32 client) {
    if (!p) return;
    p->open[client] = 0;
    pipe_leave(p);
}
static rt_server* pipe_server(struct Node* n) { /* the server end a public port is, or 0 */
    if (!n->ln_Name || memcmp(n->ln_Name, PIPE_PREFIX, PIPE_PREFIX_SIZE) != 0) return 0;
    rt_server* s = (rt_server*)n;
    return s->name == n->ln_Name && s->magic == PIPE_MAGIC ? s : 0;
}

static void pipe_close(rt_end* e) {
    Forbid();
    if (e->client) pipe_release(e->pipe, 1);
    else {
        RemPort(&e->server->port);
        pipe_release(e->server->pipe, 0);
        FreeMem(e->server, e->server_size);
    }
    Permit();
    HeapFree(0, 0, e);
}
static rt_end* pipe_end(fs_open** file) {
    fs_open* f = fs_file(file);
    return f && f->kind == FS_PIPE ? (rt_end*)f->handle : 0;
}
static i32 pipe_opened(rt_end* e, fs_open** handle) {
    fs_open* f = fs_add((BPTR)e, FS_PIPE);
    if (f) *handle = f;
    else pipe_close(e);
    return f ? FS_SUCCESS : FS_FAILURE;
}

/* A server end of the pipe called name, for pipe_accept. */
i32 pipe_create(const vizc_str* name, fs_open** handle) {
    RT_HOLD;
    *handle = 0;
    i32 skip = pipe_folder(name->data, name->size), size = name->size - skip;
    if (size <= 0) return FS_UNKNOWN_PATH;
    u32 bytes = sizeof(rt_server) + PIPE_PREFIX_SIZE + size;
    rt_end* e = HeapAlloc(0, 8, sizeof *e);
    rt_server* s = AllocMem(bytes, MEMF_PUBLIC | MEMF_CLEAR);
    rt_pipe* p = pipe_new();
    if (!e || !s || !p) {
        if (e) HeapFree(0, 0, e);
        if (s) FreeMem(s, bytes);
        if (p) FreeMem(p, sizeof *p);
        return FS_FAILURE;
    }
    memcpy(s->name, PIPE_PREFIX, PIPE_PREFIX_SIZE);
    memcpy(s->name + PIPE_PREFIX_SIZE, name->data + skip, size);
    s->magic = PIPE_MAGIC;
    s->pipe = p;
    s->port.mp_Node.ln_Name = s->name;
    s->port.mp_Flags = PA_IGNORE;
    e->server = s;
    e->server_size = bytes;
    AddPort(&s->port);
    return pipe_opened(e, handle);
}

/* Waits for a client to connect (at once if one already has). */
i32 pipe_accept(fs_open** pipe) {
    RT_HOLD;
    rt_end* e = pipe_end(pipe);
    if (!e || e->client) return FS_FAILURE;
    Forbid();
    rt_server* s = e->server;
    if (!s->pipe) s->pipe = pipe_new();
    rt_pipe* p = s->pipe;
    i32 ok = 0;
    if (p) {
        ++p->users;
        while (p->open[0] && !p->connected && rt_wait(&p->waiters, p, INFINITE)) {}
        ok = p->open[0] && p->connected;
        pipe_leave(p);
    }
    Permit();
    return ok ? FS_SUCCESS : FS_FAILURE;
}

/* Server end: drops the client and what it hasn't read, so pipe_accept can take the next one. */
i32 pipe_disconnect(fs_open** pipe) {
    RT_HOLD;
    rt_end* e = pipe_end(pipe);
    if (!e || e->client) return FS_FAILURE;
    Forbid();
    rt_pipe* p = e->server->pipe;
    e->server->pipe = 0;
    if (p) p->to[0].size = p->to[1].size = 0;
    pipe_release(p, 0);
    Permit();
    return p ? FS_SUCCESS : FS_FAILURE;
}

/* The client end. UnknownPath if there's no such pipe; if every server end is taken it waits up to ms milliseconds for
   one (ms < 0: for ever), then gives Failure. */
i32 pipe_connect(const vizc_str* name, i32 ms, fs_open** handle) {
    RT_HOLD;
    *handle = 0;
    i32 skip = pipe_folder(name->data, name->size), size = name->size - skip;
    if (size <= 0) return FS_UNKNOWN_PATH;
    vizc_str text = {0};
    vizc_str_append(&text, name->data + skip, size);
    vizc_str_append(&text, "", 1);
    rt_end* e = HeapAlloc(0, 8, sizeof *e);
    i32 found = 0;
    while (e && !rt_exiting) {
        found = 0;
        Forbid();
        for (struct Node* n = SysBase->PortList.lh_Head; n->ln_Succ && !e->pipe; n = n->ln_Succ) {
            rt_server* s = pipe_server(n);
            if (!s || !pipe_same(s->name + PIPE_PREFIX_SIZE, text.data)) continue;
            found = 1;
            rt_pipe* p = s->pipe;
            if (!p || p->connected) continue;
            p->connected = 1;
            p->open[1] = 1;
            ++p->users;
            rt_wake(&p->waiters, p, 1);
            e->client = 1;
            e->pipe = p;
        }
        Permit();
        if (!found || e->pipe || !ms) break;
        u32 wait = ms < 0 || ms > 20 ? 20 : ms; /* they're all taken: look again later */
        Sleep(wait);
        if (ms > 0) ms -= wait;
    }
    vizc_str_release(&text);
    if (e && e->pipe) return pipe_opened(e, handle);
    if (e) HeapFree(0, 0, e);
    return found ? FS_FAILURE : FS_UNKNOWN_PATH;
}

/* Moves what there's room for, or what has arrived, and gives how much. It waits until there's some. -1: the other
   end has closed. */
static i32 pipe_move(rt_end* e, u8* data, i32 size, i32 write) {
    i32 n = -1;
    Forbid();
    rt_pipe* p = e->client ? e->pipe : e->server->pipe;
    if (p && p->connected) {
        ++p->users;
        rt_queue* q = &p->to[e->client ^ write];
        for (;;) {
            i32 open = p->open[!e->client];
            n = !write ? q->size : open ? PIPE_SIZE - q->size : -1;
            if (n || !size) break;
            n = -1;
            if (!open || !rt_wait(&p->waiters, p, INFINITE) || !p->open[e->client]) break;
        }
        if (n > size) n = size;
        for (i32 done = 0, part; done < n; done += part) { /* it wraps at the end */
            i32 at = write ? q->at + q->size : q->at;
            if (at >= PIPE_SIZE) at -= PIPE_SIZE;
            part = PIPE_SIZE - at < n - done ? PIPE_SIZE - at : n - done;
            if (write) {
                memcpy(q->data + at, data + done, part);
                q->size += part;
            } else {
                memcpy(data + done, q->data + at, part);
                q->at = at + part == PIPE_SIZE ? 0 : at + part;
                q->size -= part;
            }
        }
        pipe_leave(p); /* which wakes the other end */
    }
    Permit();
    return n;
}
static i32 pipe_write(rt_end* e, const vizc_arr* memory) {
    for (i32 done = 0; done < memory->size;) {
        i32 n = pipe_move(e, (u8*)memory->data + done, memory->size - done, 1);
        if (n < 0) return FS_FAILURE;
        done += n;
    }
    return FS_SUCCESS;
}

/* How many bytes are waiting to be read, without waiting. Failure once the other end has closed and nothing's left. */
i32 pipe_available(fs_open** pipe, i64* bytes) {
    RT_HOLD;
    rt_end* e = pipe_end(pipe);
    *bytes = 0;
    if (!e) return FS_FAILURE;
    Forbid();
    rt_pipe* p = e->client ? e->pipe : e->server->pipe;
    i32 ok = p && p->connected && (p->open[!e->client] || p->to[e->client].size);
    if (ok) *bytes = p->to[e->client].size;
    Permit();
    return ok ? FS_SUCCESS : FS_FAILURE;
}

/* Reads what has arrived, up to length bytes, waiting until there's at least one; memory ends up holding exactly the bytes
   read. Failure (and no bytes) once the other end has closed. */
i32 pipe_read(fs_open** pipe, i64 length, vizc_arr* memory, i64* bytesRead) {
    RT_HOLD;
    rt_end* e = pipe_end(pipe);
    *bytesRead = 0;
    i32 n = -1;
    if (e && length > 0 && length <= 0x7fffffff) {
        i32 most = length > PIPE_SIZE ? PIPE_SIZE : (i32)length; /* there's never more than that */
        vizc_arr_setsize(memory, most, 1, 0);
        n = pipe_move(e, (u8*)memory->data, most, 0);
    }
    vizc_arr_setsize(memory, n > 0 ? n : 0, 1, 0);
    *bytesRead = n > 0 ? n : 0;
    return n > 0 ? FS_SUCCESS : FS_FAILURE;
}

/* dir_open of the pipes' folder: an fs_open with their names after it, each 0-terminated. */
static fs_open* pipe_list(void) {
    u32 bytes = 1;
    Forbid();
    for (struct Node* n = SysBase->PortList.lh_Head; n->ln_Succ; n = n->ln_Succ)
        if (pipe_server(n)) bytes += rt_strlen(n->ln_Name) + 1;
    char* names = HeapAlloc(0, 8, bytes);
    u32 at = 0;
    if (names)
        for (struct Node* n = SysBase->PortList.lh_Head; n->ln_Succ; n = n->ln_Succ)
            if (pipe_server(n)) {
                u32 size = rt_strlen(n->ln_Name) + 1 - PIPE_PREFIX_SIZE;
                memcpy(names + at, n->ln_Name + PIPE_PREFIX_SIZE, size);
                at += size;
            }
    Permit();
    fs_open* f = names ? fs_add((BPTR)names, FS_PIPES) : 0;
    if (!f && names) HeapFree(0, 0, names);
    return f;
}
