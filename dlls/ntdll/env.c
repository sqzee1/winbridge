/* env.c - the process environment block (UTF-16 "NAME=value\0...\0\0").
 * Lives in RTL_USER_PROCESS_PARAMETERS.Environment; kept sorted by name
 * (case-insensitive) as Windows does. Protected by the PEB lock.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "ntdll.h"

#define STATUS_VARIABLE_NOT_FOUND ((NTSTATUS)0xC0000100)
#define PARAMS_ENVIRONMENT_SIZE   0x3F0

void RtlAcquirePebLock(void);
void RtlReleasePebLock(void);

static WCHAR **env_slot(void) { return (WCHAR **)(nt_params() + PARAMS_ENVIRONMENT); }
static WCHAR *owned_block;                    /* blocks we allocated (the first one is the host's) */

static size_t block_chars(const WCHAR *b)
{
    const WCHAR *p = b;
    while (*p) p += wcslen(p) + 1;
    return (size_t)(p - b) + 1;
}

static WCHAR up(WCHAR c) { return (c >= 'a' && c <= 'z') ? (WCHAR)(c - 32) : c; }

/* compare variable name `n` (len chars) with entry e ("NAME=value"),
 * ignoring case by upper-casing (Windows' order); a leading '=' belongs to
 * the name ("=C:=C:\dir") */
static int name_cmp(const WCHAR *n, size_t len, const WCHAR *e)
{
    size_t i = 0;
    for (; i < len; i++) {
        WCHAR a = up(n[i]), b = e[i] == '=' && i ? 0 : up(e[i]);
        if (!b) return 1;
        if (a != b) return a < b ? -1 : 1;
    }
    return e[i] == '=' && (i || e[0] != '=') ? 0 : -1;
}

static const WCHAR *find(const WCHAR *blk, const WCHAR *name, size_t len)
{
    for (const WCHAR *p = blk; *p; p += wcslen(p) + 1)
        if (!name_cmp(name, len, p)) return p;
    return NULL;
}

NTSTATUS RtlQueryEnvironmentVariable_U(PVOID env, const UNICODE_STRING *name, PUNICODE_STRING value)
{
    int cur = !env;
    if (cur) RtlAcquirePebLock();
    const WCHAR *blk = cur ? *env_slot() : env;
    NTSTATUS st = STATUS_VARIABLE_NOT_FOUND;
    const WCHAR *e = blk ? find(blk, name->Buffer, name->Length / 2) : NULL;
    if (e) {
        const WCHAR *v = e + name->Length / 2 + 1;
        size_t n = wcslen(v);
        value->Length = (USHORT)(n * 2);
        if ((n + 1) * 2 <= value->MaximumLength) {
            memcpy(value->Buffer, v, (n + 1) * 2);
            st = STATUS_SUCCESS;
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
    }
    if (cur) RtlReleasePebLock();
    return st;
}

NTSTATUS RtlSetEnvironmentVariable(PVOID *env, const UNICODE_STRING *name, const UNICODE_STRING *value)
{
    if (!name || !name->Length) return STATUS_INVALID_PARAMETER;
    for (size_t i = 1; i < name->Length / 2; i++) if (name->Buffer[i] == '=') return STATUS_INVALID_PARAMETER;

    int cur = !env;
    if (cur) RtlAcquirePebLock();
    WCHAR *old = cur ? *env_slot() : *env;
    size_t old_chars = old ? block_chars(old) : 1;
    size_t nlen = name->Length / 2, vlen = value ? value->Length / 2 : 0;
    WCHAR *blk = RtlAllocateHeap(nt_process_heap(), 0, (old_chars + nlen + vlen + 2) * 2);
    if (!blk) { if (cur) RtlReleasePebLock(); return STATUS_NO_MEMORY; }

    size_t o = 0;
    int inserted = !value;
    for (const WCHAR *p = old; p && *p; p += wcslen(p) + 1) {
        int c = name_cmp(name->Buffer, nlen, p);
        if (c == 0) continue;                         /* replaced or deleted */
        if (c < 0 && !inserted) {                     /* sorted insert */
            memcpy(blk + o, name->Buffer, nlen * 2); o += nlen;
            blk[o++] = '=';
            memcpy(blk + o, value->Buffer, vlen * 2); o += vlen;
            blk[o++] = 0;
            inserted = 1;
        }
        size_t l = wcslen(p) + 1;
        memcpy(blk + o, p, l * 2);
        o += l;
    }
    if (!inserted) {
        memcpy(blk + o, name->Buffer, nlen * 2); o += nlen;
        blk[o++] = '=';
        memcpy(blk + o, value->Buffer, vlen * 2); o += vlen;
        blk[o++] = 0;
    }
    blk[o++] = 0;

    if (cur) {
        *env_slot() = blk;
        *(SIZE_T *)(nt_params() + PARAMS_ENVIRONMENT_SIZE) = o * 2;
        if (owned_block) RtlFreeHeap(nt_process_heap(), 0, owned_block);
        owned_block = blk;
        RtlReleasePebLock();
    } else {
        RtlFreeHeap(nt_process_heap(), 0, *env);
        *env = blk;
    }
    return STATUS_SUCCESS;
}

/* %NAME% expansion; unknown variables stay as written. len = chars needed incl. NUL */
NTSTATUS RtlExpandEnvironmentStrings_U(PVOID env, const UNICODE_STRING *src, PUNICODE_STRING dst, PULONG len)
{
    int cur = !env;
    if (cur) RtlAcquirePebLock();
    const WCHAR *blk = cur ? *env_slot() : env;
    const WCHAR *s = src->Buffer, *end = s + src->Length / 2;
    ULONG cap = dst ? dst->MaximumLength / 2 : 0, o = 0;

#define EMIT(c) do { if (o < cap) dst->Buffer[o] = (c); o++; } while (0)
    while (s < end) {
        if (*s == '%') {
            const WCHAR *q = s + 1;
            while (q < end && *q != '%') q++;
            if (q < end && q > s + 1) {
                const WCHAR *e = blk ? find(blk, s + 1, (size_t)(q - s - 1)) : NULL;
                if (e) {
                    for (const WCHAR *v = e + (q - s - 1) + 1; *v; v++) EMIT(*v);
                    s = q + 1;
                    continue;
                }
            }
        }
        EMIT(*s);
        s++;
    }
    EMIT(0);
#undef EMIT
    if (cur) RtlReleasePebLock();
    if (len) *len = o * 2;
    if (o > cap) { if (dst) dst->Length = 0; return STATUS_BUFFER_TOO_SMALL; }
    dst->Length = (USHORT)((o - 1) * 2);
    return STATUS_SUCCESS;
}

/* Windows 7+ form, with plain buffers and lengths in characters */
NTSTATUS RtlQueryEnvironmentVariable(PVOID env, const WCHAR *name, SIZE_T name_len, WCHAR *value,
                                     SIZE_T value_len, PSIZE_T ret_len)
{
    UNICODE_STRING n = { (USHORT)(name_len * 2), (USHORT)(name_len * 2), (WCHAR *)name };
    UNICODE_STRING v = { 0, (USHORT)(value_len * 2 > 0xFFFE ? 0xFFFE : value_len * 2), value };
    NTSTATUS st = RtlQueryEnvironmentVariable_U(env, &n, &v);
    if (ret_len) *ret_len = v.Length / 2;
    return st;
}
