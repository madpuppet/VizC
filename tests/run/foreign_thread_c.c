// C side of foreign_thread.vc: runs a VIZC function on a thread that C starts (like a library callback thread).
typedef void* HANDLE;
__declspec(dllimport) HANDLE __stdcall CreateThread(void* attrs, unsigned long long stack,
                                                    unsigned long(__stdcall* start)(void*), void* param,
                                                    unsigned long flags, unsigned long* id);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(HANDLE h, unsigned long ms);
__declspec(dllimport) int __stdcall CloseHandle(HANDLE h);

int on_c_thread(void); // defined in foreign_thread.vc

static unsigned long __stdcall start(void* result) {
    *(int*)result = on_c_thread();
    return 0;
}

// Runs on_c_thread() on a new C thread and returns what it returned.
int run_on_c_thread(void) {
    int result = -1;
    HANDLE h = CreateThread(0, 0, start, &result, 0, 0);
    WaitForSingleObject(h, 0xFFFFFFFFu);
    CloseHandle(h);
    return result;
}
