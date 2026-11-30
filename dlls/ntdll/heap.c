/* heap.c - RtlCreateHeap / RtlAllocateHeap & friends.
 *
 * Phase 3 allocator: segregated free lists.
 *   - small (<= 64 KiB): 76 size classes, carved from 1 MiB committed
 *     segments; freed chunks go back to their class list (no coalescing)
 *   - large (> 64 KiB): one NtAllocateVirtualMemory region each
 * Every block has a 16-byte header, payloads are 16-byte aligned (the
 * Windows x64 guarantee). Requested sizes are remembered so HeapSize is
 * exact, like on Windows.
 *
 * Later: coalescing / low-fragmentation heap, per-thread caches, heap
 * validation and debug fill patterns.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"

#define HEAP_SIG     0x50414548u   /* "HEAP" */
#define BLOCK_SIG    0xB10Cu
#define SEGMENT_SIZE (1u << 20)
#define LARGE_MIN    (64u * 1024 + 1)
#define NBINS        76

typedef struct block {
    uint64_t requested;    /* bytes asked for */
    uint16_t sig;
    uint16_t bin;          /* class index, or 0xFFFF for large */
    uint32_t heap_low;     /* low bits of owning heap, sanity check */
} block;                   /* 16 bytes */

typedef struct freeblk { struct freeblk *next; } freeblk;

typedef struct large {
    struct large *prev, *next;
    SIZE_T        region;  /* bytes reserved */
    uint64_t      _pad;
} large;                   /* 32 bytes, keeps payload 16-aligned */

typedef struct segment { struct segment *next; uint64_t _pad; } segment;

typedef struct heap {
    uint32_t             sig;
    ULONG                flags;
    RTL_CRITICAL_SECTION lock;
    freeblk             *bins[NBINS];
    uint8_t             *cur, *end;   /* carving area of the newest segment */
    segment             *segments;
    large               *larges;
} heap;

_Static_assert(sizeof(block) == 16, "block header");
_Static_assert(sizeof(large) == 32, "large header");

/* class sizes: 16..1024 step 16 (64), then 12 bigger classes up to 64 KiB */
static const uint32_t big_classes[12] = { 1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152, 65536 };

static uint32_t bin_size(unsigned bin) { return bin < 64 ? (bin + 1) * 16 : big_classes[bin - 64]; }

static unsigned bin_for(SIZE_T n)
{
    if (n <= 1024) return n ? (unsigned)((n + 15) / 16 - 1) : 0;
    for (unsigned i = 0; i < 12; i++) if (n <= big_classes[i]) return 64 + i;
    return 0xFFFF;
}

static void *vm_alloc(SIZE_T size)
{
    PVOID p = NULL;
    SIZE_T s = size;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &p, 0, &s, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
        return NULL;
    return p;
}

static void vm_free(void *p)
{
    PVOID b = p;
    SIZE_T s = 0;
    NtFreeVirtualMemory(NtCurrentProcess(), &b, &s, MEM_RELEASE);
}

static int lock(heap *h, ULONG flags)
{
    if ((h->flags | flags) & HEAP_NO_SERIALIZE) return 0;
    RtlEnterCriticalSection(&h->lock);
    return 1;
}
static void unlock(heap *h, int locked) { if (locked) RtlLeaveCriticalSection(&h->lock); }

HANDLE RtlCreateHeap(ULONG Flags, PVOID Base, SIZE_T Reserve, SIZE_T Commit, PVOID Lock, PVOID Params)
{
    (void)Reserve; (void)Commit; (void)Lock; (void)Params;
    if (Base) return NULL;                    /* caller-provided memory: not supported */
    heap *h = vm_alloc(sizeof(heap));
    if (!h) return NULL;
    h->sig = HEAP_SIG;
    h->flags = Flags;
    RtlInitializeCriticalSection(&h->lock);
    return h;
}

HANDLE RtlDestroyHeap(HANDLE Heap)
{
    heap *h = Heap;
    if (!h || h->sig != HEAP_SIG) return Heap;
    if (h == nt_process_heap()) return Heap;  /* the process heap cannot be destroyed */
    for (large *l = h->larges; l;) { large *n = l->next; vm_free(l); l = n; }
    for (segment *s = h->segments; s;) { segment *n = s->next; vm_free(s); s = n; }
    RtlDeleteCriticalSection(&h->lock);
    h->sig = 0;
    vm_free(h);
    return NULL;
}

static block *carve(heap *h, unsigned bin)
{
    SIZE_T need = sizeof(block) + bin_size(bin);
    if (!h->cur || (SIZE_T)(h->end - h->cur) < need) {
        segment *s = vm_alloc(SEGMENT_SIZE);
        if (!s) return NULL;
        s->next = h->segments;
        h->segments = s;
        h->cur = (uint8_t *)s + sizeof(segment);
        h->end = (uint8_t *)s + SEGMENT_SIZE;
    }
    block *b = (block *)h->cur;
    h->cur += need;
    return b;
}

PVOID RtlAllocateHeap(HANDLE Heap, ULONG Flags, SIZE_T Size)
{
    heap *h = Heap;
    if (!h || h->sig != HEAP_SIG || Size > ((SIZE_T)1 << 47)) return NULL;
    unsigned bin = bin_for(Size);
    block *b;

    if (bin == 0xFFFF) {
        SIZE_T region = (sizeof(large) + sizeof(block) + Size + 0xFFF) & ~(SIZE_T)0xFFF;
        large *l = vm_alloc(region);          /* fresh pages are already zero */
        if (!l) return NULL;
        l->region = region;
        int lk = lock(h, Flags);
        l->prev = NULL;
        l->next = h->larges;
        if (h->larges) h->larges->prev = l;
        h->larges = l;
        unlock(h, lk);
        b = (block *)(l + 1);
    } else {
        int lk = lock(h, Flags);
        freeblk *f = h->bins[bin];
        if (f) {
            h->bins[bin] = f->next;
            b = (block *)f - 1;
        } else {
            b = carve(h, bin);
        }
        unlock(h, lk);
        if (!b) return NULL;
        if ((Flags | h->flags) & HEAP_ZERO_MEMORY) memset(b + 1, 0, Size);
    }
    b->requested = Size;
    b->sig = BLOCK_SIG;
    b->bin = (uint16_t)bin;
    b->heap_low = (uint32_t)(uintptr_t)h;
    return b + 1;
}

static block *valid_block(heap *h, const void *p)
{
    if (!p || ((uintptr_t)p & 15)) return NULL;
    block *b = (block *)p - 1;
    if (b->sig != BLOCK_SIG || b->heap_low != (uint32_t)(uintptr_t)h) return NULL;
    return b;
}

BOOLEAN RtlFreeHeap(HANDLE Heap, ULONG Flags, PVOID Ptr)
{
    heap *h = Heap;
    if (!Ptr) return 1;
    if (!h || h->sig != HEAP_SIG) return 0;
    block *b = valid_block(h, Ptr);
    if (!b) { RtlSetLastWin32Error(87); return 0; }
    b->sig = 0;                               /* catches double free */

    int lk = lock(h, Flags);
    if (b->bin == 0xFFFF) {
        large *l = (large *)b - 1;
        if (l->prev) l->prev->next = l->next; else h->larges = l->next;
        if (l->next) l->next->prev = l->prev;
        unlock(h, lk);
        vm_free(l);
        return 1;
    }
    freeblk *f = (freeblk *)Ptr;
    f->next = h->bins[b->bin];
    h->bins[b->bin] = f;
    unlock(h, lk);
    return 1;
}

SIZE_T RtlSizeHeap(HANDLE Heap, ULONG Flags, const void *Ptr)
{
    (void)Flags;
    block *b = valid_block(Heap, Ptr);
    return b ? b->requested : (SIZE_T)-1;
}

PVOID RtlReAllocateHeap(HANDLE Heap, ULONG Flags, PVOID Ptr, SIZE_T Size)
{
    heap *h = Heap;
    if (!Ptr) return NULL;                    /* Windows: realloc of NULL fails */
    block *b = valid_block(h, Ptr);
    if (!b) return NULL;

    SIZE_T old = b->requested;
    SIZE_T cap = b->bin == 0xFFFF
        ? ((large *)b - 1)->region - sizeof(large) - sizeof(block)
        : bin_size(b->bin);

    if (Size <= cap) {                        /* fits in place */
        if (Size > old && ((Flags | h->flags) & HEAP_ZERO_MEMORY)) memset((uint8_t *)Ptr + old, 0, Size - old);
        b->requested = Size;
        return Ptr;
    }
    if (Flags & HEAP_REALLOC_IN_PLACE_ONLY) return NULL;

    void *n = RtlAllocateHeap(Heap, Flags & ~HEAP_ZERO_MEMORY, Size);
    if (!n) return NULL;
    memcpy(n, Ptr, old);
    if ((Flags | h->flags) & HEAP_ZERO_MEMORY) memset((uint8_t *)n + old, 0, Size - old);
    RtlFreeHeap(Heap, Flags, Ptr);
    return n;
}

/* internal helpers on the process heap */
void *wb_alloc(SIZE_T n) { return RtlAllocateHeap(nt_process_heap(), HEAP_ZERO_MEMORY, n); }
void  wb_free(void *p)   { RtlFreeHeap(nt_process_heap(), 0, p); }

/* one heap per process for now: the process heap */
ULONG RtlGetProcessHeaps(ULONG count, HANDLE *heaps)
{
    if (count >= 1) heaps[0] = nt_process_heap();
    return 1;
}
