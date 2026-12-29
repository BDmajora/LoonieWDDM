#include <windows.h>
#include <stdio.h>
static HANDLE never;
static void NTAPI cb(PVOID m, DWORD r, PVOID x) { if (r == DLL_PROCESS_DETACH) WaitForSingleObject(never, INFINITE); }
#pragma section(".CRT$XLB", read)
__attribute__((section(".CRT$XLB"), used)) PIMAGE_TLS_CALLBACK tlscb = cb;
int main(void) { never = CreateEventA(0, 1, 0, 0); puts("leaving"); fflush(stdout); return 0; }
