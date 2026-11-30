/* locale_dump.c - reference data for kernel32's locale table.
 *
 * Runs on real Windows (build with x86_64-w64-mingw32-gcc, run there):
 *   locale_dump.exe > tools/winref/locale-en-US.txt
 *   python3 tools/gen_locale_table.py tools/winref/locale-en-US.txt > dlls/kernel32/locale_table.h
 * Prints every LCTYPE GetLocaleInfoEx answers for en-US, ignoring user
 * overrides, one "0xTYPE<TAB>value" line each (non-ASCII as \uXXXX).
 */
#include <windows.h>
#include <stdio.h>
static void put(unsigned t, const wchar_t *v, int n)
{
    printf("0x%04x\t", t);
    for (int i = 0; i < n - 1; i++) {
        if (v[i] >= 32 && v[i] < 127 && v[i] != 92) putchar(v[i]);
        else printf("%cu%04x", 92, v[i]);
    }
    putchar('\n');
}
int main(void)
{
    wchar_t buf[512];
    for (unsigned t = 0; t < 0x2000; t++) {
        if (t == 0x1000) continue;
        if (t > 0x80 && t < 0x1000) continue;
        if (t > 0x1020) break;
        int n = GetLocaleInfoEx(L"en-US", t | LOCALE_NOUSEROVERRIDE, buf, 512);
        if (n > 0) put(t, buf, n);
    }
    return 0;
}
