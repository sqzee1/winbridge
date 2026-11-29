/* hello.c - smallest useful Windows console program.
 * No CRT: entry is `start`, only kernel32 imports.
 * Build: x86_64-w64-mingw32-gcc -O2 -nostdlib -ffreestanding -e start hello.c -lkernel32 -o hello.exe */
#include <windows.h>

static const char msg[] = "Hello from a Windows PE running on WinBridge!\n";

/* absolute pointer stored in data: forces an IMAGE_REL_BASED_DIR64 entry,
 * so a relocated load only prints correctly if relocations are applied */
static const char *volatile msg_ptr = msg;

int start(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    if (!WriteFile(out, msg_ptr, sizeof msg - 1, &written, NULL) || written != sizeof msg - 1)
        ExitProcess(1);

    /* error path round-trips through the TEB (gs:[0x68]) */
    SetLastError(1234);
    if (GetLastError() != 1234)
        ExitProcess(2);

    ExitProcess(0);
}
