/* appid.c - shell32 functions Electron delay-loads (phase 10): the
 * process AppUserModelID, recent documents and change notifications,
 * SHGetSpecialFolderPathW and drag-and-drop file lists.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/minidll.h"

IMPORT LPVOID CoTaskMemAlloc(SIZE_T);

HRESULT SHGetFolderPathW(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR path);

static WCHAR app_id[130];
static int   app_id_set;

EXPORT HRESULT SetCurrentProcessExplicitAppUserModelID(LPCWSTR id)
{
    if (!id) return E_INVALIDARG;
    int n = 0;
    while (id[n] && n < 128) { app_id[n] = id[n]; n++; }
    if (id[n]) return E_INVALIDARG;
    app_id[n] = 0;
    app_id_set = 1;
    return S_OK;
}

EXPORT HRESULT GetCurrentProcessExplicitAppUserModelID(LPWSTR *id)
{
    if (!id) return E_INVALIDARG;
    *id = NULL;
    if (!app_id_set) return E_FAIL;
    int n = 0;
    while (app_id[n]) n++;
    WCHAR *p = CoTaskMemAlloc((n + 1) * sizeof(WCHAR));
    if (!p) return E_OUTOFMEMORY;
    for (int i = 0; i <= n; i++) p[i] = app_id[i];
    *id = p;
    return S_OK;
}

EXPORT void SHAddToRecentDocs(UINT flags, const void *pv) { (void)flags; (void)pv; }
EXPORT void SHChangeNotify(LONG event, UINT flags, const void *a, const void *b) { (void)event; (void)flags; (void)a; (void)b; }

EXPORT BOOL SHGetSpecialFolderPathW(HWND hwnd, LPWSTR path, int csidl, BOOL create)
{
    return SHGetFolderPathW(hwnd, csidl | (create ? 0x8000 : 0), NULL, 0, path) == S_OK;
}

/* no drag and drop from the host yet: an HDROP never has files */
EXPORT UINT DragQueryFileW(HANDLE drop, UINT index, LPWSTR buf, UINT cap)
{
    (void)drop; (void)index;
    if (buf && cap) buf[0] = 0;
    return 0;
}

EXPORT ULONG_PTR SHAppBarMessage(DWORD msg, void *data) { (void)msg; (void)data; return 0; }
