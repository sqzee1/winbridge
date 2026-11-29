/* heap.c - malloc family on the process heap (like msvcrt on Windows 8+).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

CRT void *malloc(size_t n)
{
    void *p = RtlAllocateHeap(GetProcessHeap(), 0, n ? n : 1);
    if (!p) crt_set_errno(ENOMEM);
    return p;
}

CRT void *calloc(size_t n, size_t m)
{
    if (m && n > (size_t)-1 / m) { crt_set_errno(ENOMEM); return NULL; }
    size_t total = n * m;
    void *p = RtlAllocateHeap(GetProcessHeap(), HEAP_ZERO_MEMORY, total ? total : 1);
    if (!p) crt_set_errno(ENOMEM);
    return p;
}

CRT void free(void *p)
{
    if (p) RtlFreeHeap(GetProcessHeap(), 0, p);
}

CRT void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return NULL; }
    void *q = RtlReAllocateHeap(GetProcessHeap(), 0, p, n);
    if (!q) crt_set_errno(ENOMEM);
    return q;
}

CRT size_t _msize(void *p) { return RtlSizeHeap(GetProcessHeap(), 0, p); }

CRT void *_recalloc(void *p, size_t n, size_t m)
{
    size_t old = p ? _msize(p) : 0, sz = n * m;
    void *q = realloc(p, sz);
    if (q && sz > old) memset((char *)q + old, 0, sz - old);
    return q;
}

/* aligned: store the original pointer just below the aligned block */
CRT void *_aligned_malloc(size_t n, size_t align)
{
    if (!align || (align & (align - 1))) { crt_set_errno(EINVAL); return NULL; }
    if (align < sizeof(void *)) align = sizeof(void *);
    uint8_t *raw = malloc(n + align + sizeof(void *));
    if (!raw) return NULL;
    uintptr_t a = ((uintptr_t)raw + sizeof(void *) + align - 1) & ~(uintptr_t)(align - 1);
    ((void **)a)[-1] = raw;
    return (void *)a;
}

CRT void _aligned_free(void *p)
{
    if (p) free(((void **)p)[-1]);
}

CRT void *_aligned_realloc(void *p, size_t n, size_t align)
{
    if (!p) return _aligned_malloc(n, align);
    if (!n) { _aligned_free(p); return NULL; }
    void *q = _aligned_malloc(n, align);
    if (!q) return NULL;
    size_t old = _msize(((void **)p)[-1]) - (size_t)((uint8_t *)p - (uint8_t *)((void **)p)[-1]);
    memcpy(q, p, old < n ? old : n);
    _aligned_free(p);
    return q;
}
