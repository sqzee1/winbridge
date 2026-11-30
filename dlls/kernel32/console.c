/* console.c - console API on top of the std streams.
 * There is no console object yet: a std handle that is a character device
 * (a terminal) counts as a console; colors become ANSI escape sequences.
 * Redirected handles behave like on Windows: GetConsoleMode fails.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

static int is_console(HANDLE h) { return GetFileType(h) == 2; }   /* FILE_TYPE_CHAR */

K32 BOOL GetConsoleMode(HANDLE h, LPDWORD mode)
{
    if (!is_console(h)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    *mode = h == GetStdHandle(STD_INPUT_HANDLE) ? 0x1F7 : 0x7;   /* default input / output modes */
    return TRUE;
}

K32 BOOL SetConsoleMode(HANDLE h, DWORD mode)
{
    (void)mode;
    if (!is_console(h)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    return TRUE;
}

K32 UINT GetConsoleCP(void)          { return CP_UTF8; }
K32 UINT GetConsoleOutputCP(void)    { return CP_UTF8; }
K32 BOOL SetConsoleCP(UINT cp)       { (void)cp; return TRUE; }
K32 BOOL SetConsoleOutputCP(UINT cp) { (void)cp; return TRUE; }
K32 BOOL SetConsoleCtrlHandler(PVOID handler, BOOL add) { (void)handler; (void)add; return TRUE; }
K32 HANDLE GetConsoleWindow(void)    { return NULL; }
K32 BOOL SetConsoleTitleW(LPCWSTR t) { (void)t; return TRUE; }
K32 BOOL SetConsoleTitleA(LPCSTR t)  { (void)t; return TRUE; }
K32 BOOL AllocConsole(void)          { return TRUE; }
K32 BOOL FreeConsole(void)           { return TRUE; }
K32 BOOL AttachConsole(DWORD pid)    { (void)pid; SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
K32 BOOL FlushConsoleInputBuffer(HANDLE h) { (void)h; return TRUE; }
K32 BOOL GetNumberOfConsoleInputEvents(HANDLE h, LPDWORD n) { (void)h; *n = 0; return TRUE; }

typedef struct { int16_t X, Y; } COORD;
typedef struct { int16_t Left, Top, Right, Bottom; } SMALL_RECT;
typedef struct {
    COORD      dwSize, dwCursorPosition;
    WORD       wAttributes;
    SMALL_RECT srWindow;
    COORD      dwMaximumWindowSize;
} CONSOLE_SCREEN_BUFFER_INFO;

static WORD cur_attr = 7;

K32 BOOL GetConsoleScreenBufferInfo(HANDLE h, CONSOLE_SCREEN_BUFFER_INFO *info)
{
    if (!is_console(h)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    memset(info, 0, sizeof *info);
    info->dwSize.X = 120; info->dwSize.Y = 9001;
    info->wAttributes = cur_attr;
    info->srWindow.Right = 119; info->srWindow.Bottom = 29;
    info->dwMaximumWindowSize.X = 120; info->dwMaximumWindowSize.Y = 30;
    return TRUE;
}

/* FOREGROUND_BLUE 1, GREEN 2, RED 4, INTENSITY 8; background << 4 */
K32 BOOL SetConsoleTextAttribute(HANDLE h, WORD attr)
{
    if (!is_console(h)) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    static const int ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };   /* Windows BGR -> ANSI RGB order */
    char seq[32];
    int fg = ansi[attr & 7], bg = ansi[(attr >> 4) & 7];
    int n = 0;
    seq[n++] = 0x1B; seq[n++] = '[';
    seq[n++] = (attr & 8) ? '9' : '3'; seq[n++] = (char)('0' + fg); seq[n++] = ';';
    if (attr & 0x80) { seq[n++] = '1'; seq[n++] = '0'; seq[n++] = (char)('0' + bg); }
    else { seq[n++] = '4'; seq[n++] = (char)('0' + bg); }
    seq[n++] = 'm';
    cur_attr = attr;
    return WriteFile(h, seq, (DWORD)n, NULL, NULL);
}

K32 BOOL ReadConsoleW(HANDLE h, LPVOID buf, DWORD chars, LPDWORD read, LPVOID ctl)
{
    (void)ctl;
    char tmp[1024];
    DWORD got = 0;
    if (!ReadFile(h, tmp, chars < sizeof tmp ? chars : sizeof tmp, &got, NULL)) return FALSE;
    int n = MultiByteToWideChar(CP_UTF8, 0, tmp, (int)got, buf, (int)chars);
    if (read) *read = (DWORD)n;
    return TRUE;
}

K32 BOOL ReadConsoleA(HANDLE h, LPVOID buf, DWORD chars, LPDWORD read, LPVOID ctl)
{
    (void)ctl;
    return ReadFile(h, buf, chars, read, NULL);
}
