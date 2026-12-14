/* MinGW's thread library calls GetTickCount64, which Windows XP does not have,
   and a program importing it will not start there. Defining the import symbol
   here makes the linker use this instead. 32-bit MinGW only. */
#include <windows.h>

static ULONGLONG WINAPI tickCount64(void) {
    static volatile LONG wraps = 0, last = 0;
    typedef ULONGLONG(WINAPI * Real)(void);
    const Real real = (Real)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount64");
    if (real) return real();
    /* The 32-bit counter wraps every 49.7 days; count the wraps. */
    const DWORD now = GetTickCount();
    const DWORD before = (DWORD)InterlockedExchange(&last, (LONG)now);
    if (now < before && before - now > 0x80000000u) InterlockedIncrement(&wraps);
    return ((ULONGLONG)(DWORD)wraps << 32) | now;
}

void* xpTickCount64 __asm__("__imp__GetTickCount64@0") = (void*)tickCount64;
