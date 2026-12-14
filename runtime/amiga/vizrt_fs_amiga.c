/*
 * vizrt filesystem functions, AmigaOS version (dos.library, Kickstart 1.3 and later). vizrt.c includes this file.
 *
 * A path is AmigaDOS's ("DF0:pictures/a.iff"), and "." and ".." work in it too. Names are passed on as they are, so a
 * UTF-8 name that isn't plain ASCII has other characters on an Amiga, which uses Latin-1.
 * A file or dir is the address of an fs_open. AmigaOS closes nothing when a program ends, so they're in a list.
 */

enum { FS_SUCCESS = 0, FS_UNKNOWN_PATH = 1, FS_FAILURE = 2 }; /* file_error_code */
enum { FS_OPEN_READ = 0, FS_OPEN_CREATE = 1, FS_OPEN_APPEND = 2 }; /* file_open_mode */
enum { FS_ENTRY_FILE = 0, FS_ENTRY_FOLDER = 1 };                    /* dir_entry_type */

enum { FS_FILE = 0, FS_DIR = 1, FS_PIPE = 2, FS_PIPES = 3 }; /* fs_open.kind */

typedef struct fs_open {
    struct fs_open *prev, *next;
    i32 kind;
    BPTR handle;                 /* a file, a folder's lock, a pipe's rt_end or the names of the pipes there are */
    i32 at;                      /* FS_PIPES: the next name */
    struct FileInfoBlock info;   /* a folder's last entry; not allocated for a file */
} fs_open;
static fs_open* fs_all;

static fs_open* fs_add(BPTR handle, i32 kind) { /* HeapAlloc's blocks are on 4 bytes, which dos.library needs */
    fs_open* f = (fs_open*)HeapAlloc(GetProcessHeap(), 8, kind == FS_DIR ? sizeof(fs_open) : sizeof(fs_open) - sizeof(struct FileInfoBlock));
    if (!f) return 0;
    f->kind = kind;
    f->handle = handle;
    Forbid();
    f->next = fs_all;
    if (fs_all) fs_all->prev = f;
    fs_all = f;
    Permit();
    return f;
}

struct rt_end;
static void pipe_close(struct rt_end* e);

static i32 fs_remove(fs_open* f) {
    i32 ok = 1;
    if (f->kind == FS_DIR) UnLock(f->handle);
    else if (f->kind == FS_PIPE) pipe_close((struct rt_end*)f->handle);
    else if (f->kind == FS_PIPES) HeapFree(GetProcessHeap(), 0, (void*)f->handle);
    else ok = Close(f->handle) != 0; /* before Kickstart 2.0 Close returned nothing to go by */
    Forbid();
    if (f->prev) f->prev->next = f->next;
    else fs_all = f->next;
    if (f->next) f->next->prev = f->prev;
    Permit();
    HeapFree(GetProcessHeap(), 0, f);
    return ok || DOSBase->dl_lib.lib_Version < 36;
}

static i32 fs_error(void) {
    switch (IoErr()) {
    case ERROR_DIR_NOT_FOUND:
    case ERROR_OBJECT_NOT_FOUND:
    case ERROR_INVALID_COMPONENT_NAME:
    case ERROR_OBJECT_WRONG_TYPE:
    case ERROR_DEVICE_NOT_MOUNTED: return FS_UNKNOWN_PATH;
    default: return FS_FAILURE;
    }
}

/* A 0-terminated copy of path in AmigaDOS's form, where an empty name between slashes is the parent: "./a" is "a",
   "../a" is "/a" and "a/../b" is "a//b". Null if path is empty. Free it with rt_free. */
static char* fs_path(const vizc_str* path) {
    if (path->size <= 0) return 0;
    char *out = (char*)rt_alloc((u64)path->size + 2), *o = out;
    const char *p = path->data, *end = p + path->size;
    while (p < end) {
        const char* from = p;
        while (p < end && *p != '/' && *p != ':') ++p;
        i32 n = (i32)(p - from), sep = p < end ? *p++ : 0;
        if (n == 1 && from[0] == '.' && sep != ':') continue;
        if (n == 2 && from[0] == '.' && from[1] == '.' && sep != ':') { *o++ = '/'; continue; }
        while (n--) *o++ = *from++;
        if (sep) *o++ = (char)sep;
    }
    *o = 0;
    return out;
}

/* ------------------------------------------------------------------- files */

static fs_open* fs_file(fs_open** file) { return *file; }
static fs_open* fs_plain(fs_open** file) { /* not a pipe */
    fs_open* f = fs_file(file);
    return f && f->kind == FS_FILE ? f : 0;
}
#include "vizrt_pipes_amiga.c"

i32 file_open(const vizc_str* path, i32 mode, fs_open** handle) {
    RT_HOLD;
    *handle = 0;
    if (mode < FS_OPEN_READ || mode > FS_OPEN_APPEND) return FS_FAILURE;
    char* name = fs_path(path);
    if (!name) return FS_UNKNOWN_PATH;
    BPTR h = Open(name, mode == FS_OPEN_CREATE ? MODE_NEWFILE : MODE_OLDFILE);
    if (!h && mode == FS_OPEN_APPEND && IoErr() == ERROR_OBJECT_NOT_FOUND) h = Open(name, MODE_NEWFILE);
    i32 result = h ? FS_SUCCESS : fs_error();
    rt_free(name);
    if (!h) return result;
    if (mode == FS_OPEN_APPEND) Seek(h, 0, OFFSET_END);
    fs_open* f = fs_add(h, 0);
    if (!f) {
        Close(h);
        return FS_FAILURE;
    }
    *handle = f;
    return FS_SUCCESS;
}

/* Seek returns the position before it. */
i32 file_size(fs_open** file, i64* size) {
    RT_HOLD;
    fs_open* f = fs_plain(file);
    *size = 0;
    if (!f) return FS_FAILURE;
    LONG at = Seek(f->handle, 0, OFFSET_END);
    if (at < 0) return FS_FAILURE;
    LONG end = Seek(f->handle, at, OFFSET_BEGINNING);
    if (end < 0) return FS_FAILURE;
    *size = end;
    return FS_SUCCESS;
}

/* AmigaDOS can't move past the end of a file, as Windows can: that's Failure. */
i32 file_seek(fs_open** file, i32 mode, i64 offset) {
    RT_HOLD;
    fs_open* f = fs_plain(file);
    if (!f || mode < 0 || mode > 2 || offset != (i32)offset) return FS_FAILURE;
    rt_set_ioerr(0);
    LONG was = Seek(f->handle, (LONG)offset, mode == 0 ? OFFSET_BEGINNING : mode == 1 ? OFFSET_CURRENT : OFFSET_END);
    return was < 0 || IoErr() != 0 ? FS_FAILURE : FS_SUCCESS; /* 1.3's disks give the position and an error */
}

i32 file_read(fs_open** file, i64 length, vizc_arr* memory, i64* bytesRead) {
    RT_HOLD;
    fs_open* f = fs_file(file);
    *bytesRead = 0;
    if (!f || length < 0 || length > 0x7fffffff) return FS_FAILURE;
    vizc_arr_setsize(memory, (i32)length, 1, 0);
    LONG total = 0, got = 0;
    while (total < (LONG)length && 
           (got = f->kind == FS_PIPE ? pipe_move((rt_end*)f->handle, (u8*)memory->data + total, (LONG)length - total, 0)
                                     : Read(f->handle, (u8*)memory->data + total, (LONG)length - total)) > 0) total += got;
    vizc_arr_setsize(memory, total, 1, 0);
    *bytesRead = total;
    return got < 0 ? FS_FAILURE : FS_SUCCESS;
}

i32 file_write(fs_open** file, const vizc_arr* memory) {
    RT_HOLD;
    fs_open* f = fs_file(file);
    if (!f) return FS_FAILURE;
    if (f->kind == FS_PIPE) return pipe_write((rt_end*)f->handle, memory);
    return memory->size == 0 || Write(f->handle, (APTR)memory->data, memory->size) == memory->size ? FS_SUCCESS : FS_FAILURE;
}

static i32 fs_close(fs_open** file, i32 is_dir) {
    RT_HOLD;
    fs_open* f = fs_file(file);
    *file = 0; /* closed: f.is_open() is false */
    return f && (f->kind & 1) == is_dir && fs_remove(f) ? FS_SUCCESS : FS_FAILURE;
}
i32 file_close(fs_open** file) { return fs_close(file, 0); }

static i32 fs_examine(const char* name, struct FileInfoBlock* info) { /* 0 if it isn't there */
    BPTR lock = Lock((char*)name, ACCESS_READ);
    if (!lock) return 0;
    LONG ok = Examine(lock, info), error = IoErr();
    UnLock(lock);
    if (!ok) rt_set_ioerr(error);
    return ok != 0;
}

/* Deletes a file, and not an empty folder, which DeleteFile would. */
i32 file_erase(const vizc_str* path) {
    RT_HOLD;
    char* name = fs_path(path);
    if (!name) return FS_UNKNOWN_PATH;
    struct FileInfoBlock* info = (struct FileInfoBlock*)rt_alloc(sizeof *info);
    i32 result = !fs_examine(name, info) ? fs_error() : info->fib_DirEntryType >= 0 ? FS_FAILURE : DeleteFile(name) ? FS_SUCCESS : fs_error();
    rt_free(info);
    rt_free(name);
    return result;
}

i32 file_exists(const vizc_str* path, _Bool* exists, i64* size, i32* type) {
    RT_HOLD;
    *exists = 0;
    *size = 0;
    *type = FS_ENTRY_FILE;
    char* name = fs_path(path);
    if (!name) return FS_UNKNOWN_PATH;
    struct FileInfoBlock* info = (struct FileInfoBlock*)rt_alloc(sizeof *info);
    i32 result = FS_SUCCESS;
    if (fs_examine(name, info)) {
        *exists = 1;
        if (info->fib_DirEntryType >= 0) *type = FS_ENTRY_FOLDER;
        else *size = info->fib_Size;
    } else {
        LONG error = IoErr();
        if (error == ERROR_INVALID_COMPONENT_NAME) result = FS_UNKNOWN_PATH;
        else if (error != ERROR_OBJECT_NOT_FOUND && error != ERROR_DIR_NOT_FOUND && error != ERROR_OBJECT_WRONG_TYPE &&
                 error != ERROR_DEVICE_NOT_MOUNTED) result = FS_FAILURE;
    }
    rt_free(info);
    rt_free(name);
    return result;
}

/* ------------------------------------------------------------- directories */

i32 dir_open(const vizc_str* path, fs_open** handle) {
    RT_HOLD;
    *handle = 0;
    if (pipe_folder(path->data, path->size) == path->size && path->size) return (*handle = pipe_list()) ? FS_SUCCESS : FS_FAILURE;
    char* name = fs_path(path);
    if (!name) return FS_UNKNOWN_PATH;
    BPTR lock = Lock(name, ACCESS_READ);
    i32 result = lock ? FS_SUCCESS : fs_error();
    rt_free(name);
    if (!lock) return result;
    fs_open* d = fs_add(lock, 1);
    if (!d) {
        UnLock(lock);
        return FS_FAILURE;
    }
    if (!Examine(lock, &d->info) || d->info.fib_DirEntryType < 0) {
        fs_remove(d);
        return FS_UNKNOWN_PATH; /* a file */
    }
    *handle = d;
    return FS_SUCCESS;
}

/* The next entry's name and type. After the last one it returns Failure with an empty name. */
i32 dir_getnext(fs_open** folder, vizc_str* name, i32* type) {
    RT_HOLD;
    fs_open* d = fs_file(folder);
    *type = FS_ENTRY_FILE;
    vizc_str_release(name);
    if (d && d->kind == FS_PIPES) {
        const char* next = (const char*)d->handle + d->at;
        u32 size = rt_strlen(next);
        if (!size) return FS_FAILURE;
        vizc_str_set(name, next, size);
        d->at += size + 1;
        return FS_SUCCESS;
    }
    if (!d || !ExNext(d->handle, &d->info)) return FS_FAILURE;
    u64 n = 0;
    while (d->info.fib_FileName[n]) ++n;
    vizc_str_set(name, (const char*)d->info.fib_FileName, n);
    *type = d->info.fib_DirEntryType >= 0 ? FS_ENTRY_FOLDER : FS_ENTRY_FILE;
    return FS_SUCCESS;
}

i32 dir_close(fs_open** folder) { return fs_close(folder, 1); }

/* fprint(f, s): writes a string's bytes to an open file. */
i32 vizc_fprint_str(fs_open** file, const vizc_str* s) { return file_write(file, (const vizc_arr*)s); }

/* fprint(f, fmt, args...): writes the built text, then frees it. */
i32 vizc_fmt_fprint(fs_open** file, vizc_str* s) {
    i32 r = vizc_fprint_str(file, s);
    vizc_str_release(s);
    return r;
}
