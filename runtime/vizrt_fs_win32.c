/*
 * vizrt filesystem functions, Windows version. vizrt.c includes this file; another operating system gets its
 * own vizrt_fs_<os>.c with the same functions, chosen there.
 *
 * Paths and names are UTF-8 VIZC strings, converted to and from UTF-16 for the Win32 "W" functions.
 * A file handle is the Win32 HANDLE; a directory handle is the address of a heap block (see vizc_dir).
 * A handle of 0 is never valid. Every function returns a file_error_code:
 */

enum { FS_SUCCESS = 0, FS_UNKNOWN_PATH = 1, FS_FAILURE = 2 }; /* file_error_code */
enum { FS_OPEN_READ = 0, FS_OPEN_CREATE = 1, FS_OPEN_APPEND = 2 }; /* file_open_mode */
enum { FS_ENTRY_FILE = 0, FS_ENTRY_FOLDER = 1 };                    /* dir_entry_type */


typedef struct fs_filetime { u32 low, high; } fs_filetime;

typedef struct fs_attribute_data { /* WIN32_FILE_ATTRIBUTE_DATA */
    u32 attributes;
    fs_filetime created, accessed, written;
    u32 sizeHigh, sizeLow;
} fs_attribute_data;

typedef struct fs_find_data { /* WIN32_FIND_DATAW */
    u32 attributes;
    fs_filetime created, accessed, written;
    u32 sizeHigh, sizeLow;
    u32 reserved0, reserved1;
    u16 name[260];
    u16 alternateName[14];
} fs_find_data;

__declspec(dllimport) HANDLE __stdcall CreateFileW(const u16* name, u32 access, u32 share, void* security, u32 disposition,
                                                   u32 flags, HANDLE templateFile);
__declspec(dllimport) int __stdcall ReadFile(HANDLE h, void* buf, u32 len, u32* read, void* overlapped);
__declspec(dllimport) int __stdcall SetFilePointerEx(HANDLE h, i64 distance, i64* newPosition, u32 method);
__declspec(dllimport) int __stdcall GetFileSizeEx(HANDLE h, i64* size);
__declspec(dllimport) int __stdcall CloseHandle(HANDLE h);
__declspec(dllimport) int __stdcall DeleteFileW(const u16* name);
__declspec(dllimport) int __stdcall GetFileAttributesExW(const u16* name, int infoLevel, void* info);
__declspec(dllimport) HANDLE __stdcall FindFirstFileW(const u16* pattern, fs_find_data* data);
__declspec(dllimport) int __stdcall FindNextFileW(HANDLE h, fs_find_data* data);
__declspec(dllimport) int __stdcall FindClose(HANDLE h);
__declspec(dllimport) u32 __stdcall GetLastError(void);
__declspec(dllimport) int __stdcall MultiByteToWideChar(u32 codePage, u32 flags, const char* text, int bytes, u16* wide,
                                                        int wideChars);
__declspec(dllimport) int __stdcall WideCharToMultiByte(u32 codePage, u32 flags, const u16* wide, int wideChars, char* text,
                                                        int bytes, const char* defaultChar, int* usedDefault);

#define FS_INVALID_HANDLE ((HANDLE)(i64)-1)
#define FS_CP_UTF8 65001u
#define FS_GENERIC_READ 0x80000000u
#define FS_GENERIC_WRITE 0x40000000u
#define FS_SHARE_ALL 7u /* read, write and delete */
#define FS_CREATE_ALWAYS 2u
#define FS_OPEN_EXISTING 3u
#define FS_OPEN_ALWAYS 4u
#define FS_ATTRIBUTE_NORMAL 0x80u
#define FS_ATTRIBUTE_DIRECTORY 0x10u
#define FS_ERROR_NO_MORE_FILES 18u

/* A failed call's error: a path that doesn't exist or can't be a path is UnknownPath, anything else Failure. */
static i32 fs_error(void) {
    switch (GetLastError()) {
    case 2:   /* ERROR_FILE_NOT_FOUND */
    case 3:   /* ERROR_PATH_NOT_FOUND */
    case 15:  /* ERROR_INVALID_DRIVE */
    case 53:  /* ERROR_BAD_NETPATH */
    case 67:  /* ERROR_BAD_NET_NAME */
    case 123: /* ERROR_INVALID_NAME */
    case 161: /* ERROR_BAD_PATHNAME */
    case 267: /* ERROR_DIRECTORY */
        return FS_UNKNOWN_PATH;
    default: return FS_FAILURE;
    }
}

/* A UTF-16 copy of path with `suffix` (ASCII) added, or null if path is empty or not valid UTF-8.
   Free it with rt_free. */
static u16* fs_wide_path(const vizc_str* path, const char* suffix) {
    if (path->size <= 0) return 0;
    int n = MultiByteToWideChar(FS_CP_UTF8, 8 /* MB_ERR_INVALID_CHARS */, path->data, (int)path->size, 0, 0);
    if (n <= 0) return 0;
    int extra = 0;
    while (suffix[extra]) ++extra;
    u16* wide = (u16*)rt_alloc((u64)(n + extra + 1) * 2);
    MultiByteToWideChar(FS_CP_UTF8, 8, path->data, (int)path->size, wide, n);
    for (int i = 0; i < extra; ++i) wide[n + i] = (u16)suffix[i];
    wide[n + extra] = 0;
    return wide;
}

/* name = the UTF-8 form of a 0-terminated UTF-16 name. */
static void fs_set_name(vizc_str* name, const u16* wide) {
    vizc_str_release(name);
    int bytes = WideCharToMultiByte(FS_CP_UTF8, 0, wide, -1, 0, 0, 0, 0); /* includes the terminator */
    if (bytes <= 1) return;
    name->data = (char*)rt_alloc((u64)bytes);
    WideCharToMultiByte(FS_CP_UTF8, 0, wide, -1, name->data, bytes, 0, 0);
    name->size = bytes - 1; /* without the terminator */
    name->capacity = bytes;
}

/* A VIZC file or dir is 8 bytes holding the native handle (a HANDLE, or a vizc_dir* for a folder
   listing), 0 when it isn't open. The functions take it by reference (file&), as an i64*. */
static HANDLE fs_handle(i64 handle) { return (HANDLE)handle; }

/* ------------------------------------------------------------------- files */

/* Read: an existing file, for reading. Create: a new or emptied file, for reading and writing.
   Append: an existing or new file, for reading and writing, positioned at its end. */
i32 file_open(const vizc_str* path, i32 mode, i64* handle) {
    *handle = 0;
    if (mode < FS_OPEN_READ || mode > FS_OPEN_APPEND) return FS_FAILURE;
    u16* wide = fs_wide_path(path, "");
    if (!wide) return FS_UNKNOWN_PATH;
    u32 access = mode == FS_OPEN_READ ? FS_GENERIC_READ : FS_GENERIC_READ | FS_GENERIC_WRITE;
    u32 disposition = mode == FS_OPEN_READ ? FS_OPEN_EXISTING : mode == FS_OPEN_CREATE ? FS_CREATE_ALWAYS : FS_OPEN_ALWAYS;
    HANDLE h = CreateFileW(wide, access, FS_SHARE_ALL, 0, disposition, FS_ATTRIBUTE_NORMAL, 0);
    i32 result = h == FS_INVALID_HANDLE ? fs_error() : FS_SUCCESS;
    rt_free(wide);
    if (result != FS_SUCCESS) return result;
    if (mode == FS_OPEN_APPEND && !SetFilePointerEx(h, 0, 0, 2 /* FILE_END */)) {
        CloseHandle(h);
        return FS_FAILURE;
    }
    *handle = (i64)h;
    return FS_SUCCESS;
}

i32 file_size(i64* file, i64* size) {
    i64 handle = *file;
    *size = 0;
    if (!handle || !GetFileSizeEx(fs_handle(handle), size)) return FS_FAILURE;
    return FS_SUCCESS;
}

/* Moves the read/write position to offset bytes from the start, the current position or the end. */
i32 file_seek(i64* file, i32 mode, i64 offset) {
    i64 handle = *file;
    if (!handle || mode < 0 || mode > 2) return FS_FAILURE;
    return SetFilePointerEx(fs_handle(handle), offset, 0, (u32)mode) ? FS_SUCCESS : FS_FAILURE;
}

/* Reads up to length bytes into memory, which ends up holding exactly the bytes read (fewer at the end of
   the file, none after it). */
i32 file_read(i64* file, i64 length, vizc_arr* memory, i64* bytesRead) {
    i64 handle = *file;
    *bytesRead = 0;
    if (!handle || length < 0 || length > 0x7fffffff) return FS_FAILURE;
    vizc_arr_setsize(memory, (i32)length, 1, 0);
    i64 total = 0;
    i32 result = FS_SUCCESS;
    while (total < length) {
        u32 got = 0;
        u32 want = (u32)((length - total) > 0x40000000 ? 0x40000000 : (length - total));
        if (!ReadFile(fs_handle(handle), (u8*)memory->data + total, want, &got, 0)) {
            result = FS_FAILURE;
            break;
        }
        if (got == 0) break; /* the end of the file */
        total += got;
    }
    vizc_arr_setsize(memory, (i32)total, 1, 0);
    *bytesRead = total;
    return result;
}

/* Writes all of memory at the current position. */
i32 file_write(i64* file, const vizc_arr* memory) {
    i64 handle = *file;
    if (!handle) return FS_FAILURE;
    i64 total = 0, length = memory->size;
    while (total < length) {
        u32 put = 0;
        u32 want = (u32)((length - total) > 0x40000000 ? 0x40000000 : (length - total));
        if (!WriteFile(fs_handle(handle), (const u8*)memory->data + total, want, &put, 0) || put == 0) return FS_FAILURE;
        total += put;
    }
    return FS_SUCCESS;
}

i32 file_close(i64* file) {
    i64 handle = *file;
    if (!handle) return FS_FAILURE;
    *file = 0; /* closed: f.is_open() is false */
    return CloseHandle(fs_handle(handle)) ? FS_SUCCESS : FS_FAILURE;
}

/* Deletes a file. */
i32 file_erase(const vizc_str* path) {
    u16* wide = fs_wide_path(path, "");
    if (!wide) return FS_UNKNOWN_PATH;
    i32 result = DeleteFileW(wide) ? FS_SUCCESS : fs_error();
    rt_free(wide);
    return result;
}

/* Whether something is at path, its size (0 for a folder) and whether it's a file or a folder. Nothing
   there is Success with exists false; only a path that can't be a path is UnknownPath. */
i32 file_exists(const vizc_str* path, _Bool* exists, i64* size, i32* type) {
    *exists = 0;
    *size = 0;
    *type = FS_ENTRY_FILE;
    u16* wide = fs_wide_path(path, "");
    if (!wide) return FS_UNKNOWN_PATH;
    fs_attribute_data info;
    i32 result = FS_SUCCESS;
    if (GetFileAttributesExW(wide, 0 /* GetFileExInfoStandard */, &info)) {
        *exists = 1;
        if (info.attributes & FS_ATTRIBUTE_DIRECTORY) *type = FS_ENTRY_FOLDER;
        else *size = (i64)(((u64)info.sizeHigh << 32) | info.sizeLow);
    } else {
        u32 err = GetLastError();
        if (err != 2 && err != 3) result = (err == 123 || err == 161) ? FS_UNKNOWN_PATH : FS_FAILURE;
    }
    rt_free(wide);
    return result;
}

/* ------------------------------------------------------------- directories */

typedef struct vizc_dir {
    HANDLE find;
    i32 pending; /* data holds an entry not yet returned (FindFirstFileW's) */
    fs_find_data data;
} vizc_dir;

/* Starts listing the entries of the folder at path. */
i32 dir_open(const vizc_str* path, i64* handle) {
    *handle = 0;
    char last = path->size > 0 ? path->data[path->size - 1] : 0;
    u16* wide = fs_wide_path(path, last == '\\' || last == '/' ? "*" : "\\*");
    if (!wide) return FS_UNKNOWN_PATH;
    vizc_dir* d = (vizc_dir*)rt_alloc(sizeof(vizc_dir));
    d->find = FindFirstFileW(wide, &d->data);
    i32 result = FS_SUCCESS;
    if (d->find == FS_INVALID_HANDLE) {
        result = fs_error();
        if (GetLastError() == 2) result = FS_SUCCESS; /* a folder with no entries at all */
    }
    rt_free(wide);
    if (result != FS_SUCCESS) {
        rt_free(d);
        return result;
    }
    d->pending = d->find != FS_INVALID_HANDLE;
    *handle = (i64)d;
    return FS_SUCCESS;
}

static int fs_is_dot(const u16* n) { return n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)); }

/* The next entry's name and type, skipping "." and "..". After the last one it returns Failure with an
   empty name. */
i32 dir_getnext(i64* folder, vizc_str* name, i32* type) {
    i64 handle = *folder;
    vizc_dir* d = (vizc_dir*)handle;
    *type = FS_ENTRY_FILE;
    if (!d) {
        vizc_str_release(name);
        return FS_FAILURE;
    }
    for (;;) {
        if (!d->pending) {
            if (d->find == FS_INVALID_HANDLE || !FindNextFileW(d->find, &d->data)) {
                vizc_str_release(name);
                return FS_FAILURE; /* no more entries (or an error) */
            }
        }
        d->pending = 0;
        if (fs_is_dot(d->data.name)) continue;
        fs_set_name(name, d->data.name);
        *type = (d->data.attributes & FS_ATTRIBUTE_DIRECTORY) ? FS_ENTRY_FOLDER : FS_ENTRY_FILE;
        return FS_SUCCESS;
    }
}

i32 dir_close(i64* folder) {
    i64 handle = *folder;
    *folder = 0; /* closed: dir_open again to reuse it */
    vizc_dir* d = (vizc_dir*)handle;
    if (!d) return FS_FAILURE;
    if (d->find != FS_INVALID_HANDLE) FindClose(d->find);
    rt_free(d);
    return FS_SUCCESS;
}

/* ------------------------------------------------------------- named pipes */
/*
 * A pipe is a file handle too: file_write, fprint and file_close work on it. A name without a leading \\ is put
 * under \\.\pipe\, so "my-app" is \\.\pipe\my-app. Pipes carry bytes (not messages), and only between programs on
 * this machine. dir_open("\\\\.\\pipe\\") lists the pipes that exist.
 */

__declspec(dllimport) HANDLE __stdcall CreateNamedPipeW(const u16* name, u32 openMode, u32 pipeMode, u32 maxInstances,
                                                        u32 outSize, u32 inSize, u32 timeout, void* security);
__declspec(dllimport) int __stdcall ConnectNamedPipe(HANDLE h, void* overlapped);
__declspec(dllimport) int __stdcall DisconnectNamedPipe(HANDLE h);
__declspec(dllimport) int __stdcall WaitNamedPipeW(const u16* name, u32 ms);
__declspec(dllimport) int __stdcall PeekNamedPipe(HANDLE h, void* buf, u32 size, u32* read, u32* available, u32* left);

#define FS_ERROR_BROKEN_PIPE 109u
#define FS_ERROR_PIPE_BUSY 231u
#define FS_ERROR_PIPE_CONNECTED 535u

static u16* fs_pipe_path(const vizc_str* name) {
    if (name->size >= 2 && name->data[0] == '\\' && name->data[1] == '\\') return fs_wide_path(name, "");
    static const char prefix[] = "\\\\.\\pipe\\";
    vizc_str full = {0};
    vizc_str_append(&full, prefix, sizeof prefix - 1);
    vizc_str_append(&full, name->data, (u64)name->size);
    u16* wide = name->size > 0 ? fs_wide_path(&full, "") : 0;
    vizc_str_release(&full);
    return wide;
}

/* A server end of the pipe called name, for pipe_accept. Each server end takes one client at a time; make more
   with the same name to serve several clients at once. */
i32 pipe_create(const vizc_str* name, i64* handle) {
    *handle = 0;
    u16* wide = fs_pipe_path(name);
    if (!wide) return FS_UNKNOWN_PATH;
    HANDLE h = CreateNamedPipeW(wide, 3 /* PIPE_ACCESS_DUPLEX */,
                                8 /* PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS */,
                                255 /* PIPE_UNLIMITED_INSTANCES */, 65536, 65536, 0, 0);
    i32 result = h == FS_INVALID_HANDLE ? fs_error() : FS_SUCCESS;
    rt_free(wide);
    if (result == FS_SUCCESS) *handle = (i64)h;
    return result;
}

/* Waits for a client to connect to a pipe from pipe_create (at once if one already has). */
i32 pipe_accept(i64* pipe) {
    i64 handle = *pipe;
    if (!handle) return FS_FAILURE;
    if (ConnectNamedPipe(fs_handle(handle), 0) || GetLastError() == FS_ERROR_PIPE_CONNECTED) return FS_SUCCESS;
    return FS_FAILURE;
}

/* Server end: drops the client, so pipe_accept can take the next one. */
i32 pipe_disconnect(i64* pipe) {
    i64 handle = *pipe;
    if (!handle) return FS_FAILURE;
    return DisconnectNamedPipe(fs_handle(handle)) ? FS_SUCCESS : FS_FAILURE;
}

/* The client end: connects to the pipe called name. UnknownPath if there's no such pipe; if every server end is
   taken it waits up to ms milliseconds for one (ms < 0: for ever), then gives Failure. */
i32 pipe_connect(const vizc_str* name, i32 ms, i64* handle) {
    *handle = 0;
    u16* wide = fs_pipe_path(name);
    if (!wide) return FS_UNKNOWN_PATH;
    u64 start = GetTickCount64();
    i32 result;
    for (;;) {
        HANDLE h = CreateFileW(wide, FS_GENERIC_READ | FS_GENERIC_WRITE, 0, 0, FS_OPEN_EXISTING, 0, 0);
        if (h != FS_INVALID_HANDLE) {
            *handle = (i64)h;
            result = FS_SUCCESS;
            break;
        }
        if (GetLastError() != FS_ERROR_PIPE_BUSY) {
            result = fs_error();
            break;
        }
        u64 gone = GetTickCount64() - start;
        if (ms >= 0 && gone >= (u64)ms) {
            result = FS_FAILURE;
            break;
        }
        WaitNamedPipeW(wide, ms < 0 ? INFINITE : (u32)((u64)ms - gone));
    }
    rt_free(wide);
    return result;
}

/* How many bytes are waiting to be read, without waiting. Failure once the other end has closed and nothing's
   left to read. */
i32 pipe_available(i64* pipe, i64* bytes) {
    i64 handle = *pipe;
    *bytes = 0;
    u32 available = 0;
    if (!handle || !PeekNamedPipe(fs_handle(handle), 0, 0, 0, &available, 0)) return FS_FAILURE;
    *bytes = available;
    return FS_SUCCESS;
}

/* Reads what has arrived, up to length bytes, waiting until there's at least one; memory ends up holding exactly
   the bytes read. Failure (and no bytes) once the other end has closed. */
i32 pipe_read(i64* pipe, i64 length, vizc_arr* memory, i64* bytesRead) {
    i64 handle = *pipe;
    *bytesRead = 0;
    if (!handle || length <= 0 || length > 0x7fffffff) {
        vizc_arr_setsize(memory, 0, 1, 0);
        return FS_FAILURE;
    }
    vizc_arr_setsize(memory, (i32)length, 1, 0);
    u32 got = 0;
    i32 ok = ReadFile(fs_handle(handle), memory->data, (u32)length, &got, 0);
    vizc_arr_setsize(memory, ok ? (i32)got : 0, 1, 0);
    *bytesRead = ok ? got : 0;
    return ok && got > 0 ? FS_SUCCESS : FS_FAILURE;
}

/* fprint(f, s): writes a string's bytes to an open file. */
i32 vizc_fprint_str(i64* file, const vizc_str* s) { return file_write(file, (const vizc_arr*)s); }

/* fprint(f, fmt, args...): writes the built text, then frees it. */
i32 vizc_fmt_fprint(i64* file, vizc_str* s) {
    i32 r = vizc_fprint_str(file, s);
    vizc_str_release(s);
    return r;
}
