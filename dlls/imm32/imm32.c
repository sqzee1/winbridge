/* imm32.c - input method manager. WinBridge has no IME yet: every window
 * has no input context, so applications fall back to plain WM_CHAR input.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef HANDLE HIMC;

EXPORT HIMC ImmGetContext(HWND hwnd) { (void)hwnd; return NULL; }
EXPORT BOOL ImmReleaseContext(HWND hwnd, HIMC imc) { (void)hwnd; (void)imc; return TRUE; }
EXPORT HIMC ImmAssociateContext(HWND hwnd, HIMC imc) { (void)hwnd; (void)imc; return NULL; }
EXPORT BOOL ImmAssociateContextEx(HWND hwnd, HIMC imc, DWORD flags) { (void)hwnd; (void)imc; (void)flags; return TRUE; }
EXPORT LONG ImmGetCompositionStringW(HIMC imc, DWORD idx, LPVOID buf, DWORD len) { (void)imc; (void)idx; (void)buf; (void)len; return 0; }
EXPORT HWND ImmGetDefaultIMEWnd(HWND hwnd) { (void)hwnd; return NULL; }
EXPORT BOOL ImmGetOpenStatus(HIMC imc) { (void)imc; return FALSE; }
EXPORT BOOL ImmSetOpenStatus(HIMC imc, BOOL open) { (void)imc; (void)open; return FALSE; }
EXPORT UINT ImmGetVirtualKey(HWND hwnd) { (void)hwnd; return 0; }
EXPORT BOOL ImmNotifyIME(HIMC imc, DWORD action, DWORD idx, DWORD value) { (void)imc; (void)action; (void)idx; (void)value; return FALSE; }
EXPORT BOOL ImmSetCandidateWindow(HIMC imc, LPVOID cand) { (void)imc; (void)cand; return FALSE; }
EXPORT BOOL ImmSetCompositionWindow(HIMC imc, LPVOID comp) { (void)imc; (void)comp; return FALSE; }
EXPORT BOOL ImmIsIME(HANDLE hkl) { (void)hkl; return FALSE; }
