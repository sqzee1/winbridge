/* comctl32.c - common controls, window subclassing (phase 9a).
 *
 * SetWindowSubclass chains callbacks in front of a window's procedure.
 * The chain lives in a window property; the window's procedure is
 * replaced once by subclass_proc, which calls the newest callback, and
 * DefSubclassProc moves one link down until the original procedure.
 * After WM_NCDESTROY the chain is freed and the original restored.
 * InitCommonControls(Ex) succeed; no control classes are registered yet.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

typedef LONG_PTR LRESULT_;
typedef LRESULT_ (__stdcall *WNDPROC_)(HWND, UINT, WPARAM, LPARAM);
typedef LRESULT_ (__stdcall *SUBCLASSPROC)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

IMPORT HANDLE   GetPropW(HWND, LPCWSTR);
IMPORT BOOL     SetPropW(HWND, LPCWSTR, HANDLE);
IMPORT HANDLE   RemovePropW(HWND, LPCWSTR);
IMPORT LONG_PTR SetWindowLongPtrW(HWND, int, LONG_PTR);
IMPORT LONG_PTR GetWindowLongPtrW(HWND, int);
IMPORT LRESULT_ CallWindowProcW(WNDPROC_, HWND, UINT, WPARAM, LPARAM);

#define GWLP_WNDPROC (-4)
#define WM_NCDESTROY 0x0082

typedef struct link {
    struct link *next;            /* older */
    SUBCLASSPROC proc;
    UINT_PTR     id;
    DWORD_PTR    ref;
} link;

typedef struct {
    WNDPROC_ orig;
    link    *head;                /* newest first */
    link    *running;             /* the link whose callback is active */
    int      depth;
} chain;

static const WCHAR prop_name[] = u"WbSubclassChain";

static chain *chain_of(HWND hwnd) { return (chain *)GetPropW(hwnd, prop_name); }

static LRESULT_ call_from(chain *c, link *l, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    link *saved = c->running;
    LRESULT_ r;
    c->running = l;
    c->depth++;
    if (l) r = l->proc(hwnd, msg, wp, lp, l->id, l->ref);
    else r = CallWindowProcW(c->orig, hwnd, msg, wp, lp);
    c->depth--;
    c->running = saved;
    return r;
}

static void chain_free(HWND hwnd, chain *c)
{
    if ((WNDPROC_)GetWindowLongPtrW(hwnd, GWLP_WNDPROC) != c->orig)
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)c->orig);
    RemovePropW(hwnd, prop_name);
    for (link *l = c->head, *n; l; l = n) { n = l->next; heap_free(l); }
    heap_free(c);
}

static LRESULT_ __stdcall subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    chain *c = chain_of(hwnd);
    if (!c) return 0;
    LRESULT_ r = call_from(c, c->head, hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY && !c->depth) chain_free(hwnd, c);
    return r;
}

EXPORT BOOL SetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR ref)
{
    if (!hwnd || !proc) return FALSE;
    chain *c = chain_of(hwnd);
    if (!c) {
        c = heap_zalloc(sizeof *c);
        if (!c) return FALSE;
        if (!SetPropW(hwnd, prop_name, c)) { heap_free(c); return FALSE; }
        c->orig = (WNDPROC_)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)subclass_proc);
        if (!c->orig) { RemovePropW(hwnd, prop_name); heap_free(c); return FALSE; }
    }
    for (link *l = c->head; l; l = l->next)
        if (l->proc == proc && l->id == id) { l->ref = ref; return TRUE; }
    link *l = heap_alloc(sizeof *l);
    if (!l) return FALSE;
    l->proc = proc;
    l->id = id;
    l->ref = ref;
    l->next = c->head;
    c->head = l;
    return TRUE;
}

EXPORT BOOL GetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR *ref)
{
    chain *c = hwnd ? chain_of(hwnd) : NULL;
    for (link *l = c ? c->head : NULL; l; l = l->next)
        if (l->proc == proc && l->id == id) { if (ref) *ref = l->ref; return TRUE; }
    if (ref) *ref = 0;
    return FALSE;
}

EXPORT BOOL RemoveWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id)
{
    chain *c = hwnd ? chain_of(hwnd) : NULL;
    if (!c) return FALSE;
    for (link **pp = &c->head; *pp; pp = &(*pp)->next) {
        link *l = *pp;
        if (l->proc != proc || l->id != id) continue;
        *pp = l->next;
        if (c->running == l) c->running = l->next;      /* removed from inside its own callback */
        heap_free(l);
        if (!c->head && !c->depth) chain_free(hwnd, c);
        return TRUE;
    }
    return FALSE;
}

EXPORT LRESULT_ DefSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    chain *c = chain_of(hwnd);
    if (!c) return 0;
    link *next = c->running ? c->running->next : NULL;
    return call_from(c, next, hwnd, msg, wp, lp);
}

/* ---------------- initialization ---------------- */

typedef struct { DWORD dwSize, dwICC; } INITCOMMONCONTROLSEX;

EXPORT void InitCommonControls(void) {}

EXPORT BOOL InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc)
{
    return icc && icc->dwSize == sizeof *icc;
}
