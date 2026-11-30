/* reg.c - the Win32 registry API (Reg*) on top of the NT key services.
 * Return values are Win32 error codes (LSTATUS); the thread's last error
 * is not touched, as on Windows.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/reginfo.h"
#include "wb/wintypes.h"

#define ADV __attribute__((used))
typedef HANDLE HKEY, *PHKEY;
typedef LONG LSTATUS;

#define ERROR_FILE_NOT_FOUND  2
#define ERROR_MORE_DATA       234
#define ERROR_NO_MORE_ITEMS   259
#define ERROR_UNSUPPORTED_TYPE 1630

void  *memcpy(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
size_t wcslen(const WCHAR *s);

static HANDLE heap(void)
{
    uint8_t *t;
    __asm__ volatile("mov %%gs:0x30, %0" : "=r"(t));
    return *(HANDLE *)(*(uint8_t **)(t + 0x60) + PEB_PROCESS_HEAP_OFF);
}
static void *alloc(SIZE_T n) { return RtlAllocateHeap(heap(), 0, n); }
static void  release(void *p) { if (p) RtlFreeHeap(heap(), 0, p); }
static LSTATUS err(NTSTATUS st) { return NT_SUCCESS(st) ? ERROR_SUCCESS : (LSTATUS)RtlNtStatusToDosError(st); }

/* ---------------- predefined keys ---------------- */

static const char *const predef_path[8] = {
    "\\REGISTRY\\MACHINE\\SOFTWARE\\CLASSES",          /* HKEY_CLASSES_ROOT */
    WB_USER_KEY_PATH,                                    /* HKEY_CURRENT_USER */
    "\\REGISTRY\\MACHINE",                               /* HKEY_LOCAL_MACHINE */
    "\\REGISTRY\\USER",                                  /* HKEY_USERS */
    NULL,                                                /* HKEY_PERFORMANCE_DATA */
    "\\REGISTRY\\MACHINE\\SYSTEM\\CURRENTCONTROLSET\\HARDWARE PROFILES\\CURRENT",
    NULL, NULL,
};
static HANDLE predef[8];

static int predef_index(HKEY h)
{
    uint64_t v = (uint64_t)(uintptr_t)h;
    uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32);
    if ((hi == 0 || hi == 0xFFFFFFFF) && (lo & 0xFFFFFFF8) == 0x80000000) return (int)(lo & 7);
    return -1;
}

static NTSTATUS resolve(HKEY h, HANDLE *out)
{
    int i = predef_index(h);
    if (i < 0) { *out = h; return h ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
    if (predef[i]) { *out = predef[i]; return STATUS_SUCCESS; }
    if (!predef_path[i]) return STATUS_INVALID_HANDLE;
    WCHAR w[128];
    size_t n = 0;
    for (; predef_path[i][n]; n++) w[n] = (WCHAR)predef_path[i][n];
    w[n] = 0;
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, w);
    OBJECT_ATTRIBUTES oa = { sizeof oa, NULL, &us, OBJ_CASE_INSENSITIVE, NULL, NULL };
    HANDLE k;
    NTSTATUS st = NtOpenKey(&k, 0x2000000, &oa);
    if (!NT_SUCCESS(st)) return st;
    HANDLE expected = NULL;
    if (!__atomic_compare_exchange_n(&predef[i], &expected, k, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        NtClose(k);                                    /* another thread won */
        k = expected;
    }
    *out = k;
    return STATUS_SUCCESS;
}

static void init_name(UNICODE_STRING *us, const WCHAR *s)
{
    while (s && *s == '\\') s++;                       /* tolerate a leading backslash */
    RtlInitUnicodeString(us, s ? s : u"");
}

/* ---------------- open / create / close ---------------- */

ADV LSTATUS RegOpenKeyExW(HKEY key, LPCWSTR sub, DWORD options, ACCESS_MASK access, PHKEY out)
{
    (void)options;
    if (!out) return ERROR_INVALID_PARAMETER;
    HANDLE root;
    NTSTATUS st = resolve(key, &root);
    if (!NT_SUCCESS(st)) return err(st);
    UNICODE_STRING us;
    init_name(&us, sub);
    OBJECT_ATTRIBUTES oa = { sizeof oa, root, &us, OBJ_CASE_INSENSITIVE, NULL, NULL };
    return err(NtOpenKey(out, access, &oa));
}

ADV LSTATUS RegOpenKeyW(HKEY key, LPCWSTR sub, PHKEY out) { return RegOpenKeyExW(key, sub, 0, 0x2000000, out); }

ADV LSTATUS RegCreateKeyExW(HKEY key, LPCWSTR sub, DWORD reserved, LPWSTR cls, DWORD options, ACCESS_MASK access,
                            LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disposition)
{
    (void)reserved; (void)sa;
    if (!out) return ERROR_INVALID_PARAMETER;
    HANDLE cur;
    NTSTATUS st = resolve(key, &cur);
    if (!NT_SUCCESS(st)) return err(st);
    while (sub && *sub == '\\') sub++;
    HANDLE owned = NULL;
    ULONG disp = REG_OPENED_EXISTING_KEY;
    const WCHAR *p = sub ? sub : u"";
    UNICODE_STRING ucls;
    RtlInitUnicodeString(&ucls, cls);
    /* create every component, like Windows' advapi32 */
    do {
        const WCHAR *e = p;
        while (*e && *e != '\\') e++;
        UNICODE_STRING us = { (USHORT)((e - p) * 2), (USHORT)((e - p) * 2), (WCHAR *)p };
        OBJECT_ATTRIBUTES oa = { sizeof oa, cur, &us, OBJ_CASE_INSENSITIVE, NULL, NULL };
        HANDLE next;
        st = NtCreateKey(&next, access, &oa, 0, *e ? NULL : &ucls, options, &disp);
        if (owned) NtClose(owned);
        if (!NT_SUCCESS(st)) return err(st);
        owned = cur = next;
        p = *e ? e + 1 : e;
        while (*p == '\\') p++;
    } while (*p);
    *out = cur;
    if (disposition) *disposition = disp;
    return ERROR_SUCCESS;
}

ADV LSTATUS RegCreateKeyW(HKEY key, LPCWSTR sub, PHKEY out)
{
    return RegCreateKeyExW(key, sub, 0, NULL, 0, 0x2000000, NULL, out, NULL);
}

ADV LSTATUS RegCloseKey(HKEY key)
{
    if (predef_index(key) >= 0) return ERROR_SUCCESS;
    return err(NtClose(key));
}

ADV LSTATUS RegFlushKey(HKEY key)
{
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    return err(NT_SUCCESS(st) ? NtFlushKey(h) : st);
}

ADV LSTATUS RegOpenCurrentUser(ACCESS_MASK access, PHKEY out)
{
    return RegOpenKeyExW((HKEY)(uintptr_t)0x80000001, NULL, 0, access, out);
}

/* ---------------- values ---------------- */

ADV LSTATUS RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, BYTE *data, LPDWORD cb)
{
    (void)reserved;
    if (data && !cb) return ERROR_INVALID_PARAMETER;
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, name ? name : u"");
    ULONG want = 12 + (data ? *cb : 0), got = 0;
    uint8_t small[64];
    uint8_t *buf = want <= sizeof small ? small : alloc(want);
    if (!buf) return 8;
    st = NtQueryValueKey(h, &us, KeyValuePartialInformation, buf, want, &got);
    LSTATUS r;
    if (st == STATUS_SUCCESS || st == STATUS_BUFFER_OVERFLOW || st == STATUS_BUFFER_TOO_SMALL) {
        ULONG size = got - 12;
        if (type) *type = st == STATUS_BUFFER_TOO_SMALL ? 0 : ((ULONG *)buf)[1];
        if (st == STATUS_BUFFER_TOO_SMALL && type) {  /* need the type: ask again with a header-sized buffer */
            uint8_t hdr[12];
            NtQueryValueKey(h, &us, KeyValuePartialInformation, hdr, 12, &got);
            *type = ((ULONG *)hdr)[1];
        }
        if (data && size > *cb) r = ERROR_MORE_DATA;
        else {
            if (data) memcpy(data, buf + 12, size);
            r = ERROR_SUCCESS;
        }
        if (cb) *cb = size;
    } else {
        r = err(st);
    }
    if (buf != small) release(buf);
    return r;
}

ADV LSTATUS RegSetValueExW(HKEY key, LPCWSTR name, DWORD reserved, DWORD type, const BYTE *data, DWORD cb)
{
    (void)reserved;
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, name ? name : u"");
    return err(NtSetValueKey(h, &us, 0, type, (PVOID)data, cb));
}

ADV LSTATUS RegDeleteValueW(HKEY key, LPCWSTR name)
{
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    UNICODE_STRING us;
    RtlInitUnicodeString(&us, name ? name : u"");
    return err(NtDeleteValueKey(h, &us));
}

ADV LSTATUS RegSetKeyValueW(HKEY key, LPCWSTR sub, LPCWSTR name, DWORD type, LPCVOID data, DWORD cb)
{
    HKEY k = key;
    if (sub && *sub) { LSTATUS r = RegCreateKeyExW(key, sub, 0, NULL, 0, 0x2000000, NULL, &k, NULL); if (r) return r; }
    LSTATUS r = RegSetValueExW(k, name, 0, type, data, cb);
    if (k != key) RegCloseKey(k);
    return r;
}

/* RRF_RT_* type filter, REG_EXPAND_SZ expansion, NUL termination */
#define RRF_RT_REG_NONE     0x00000001
#define RRF_RT_REG_SZ       0x00000002
#define RRF_RT_REG_EXPAND_SZ 0x00000004
#define RRF_RT_REG_BINARY   0x00000008
#define RRF_RT_REG_DWORD    0x00000010
#define RRF_RT_REG_MULTI_SZ 0x00000020
#define RRF_RT_REG_QWORD    0x00000040
#define RRF_NOEXPAND        0x10000000
#define RRF_ZEROONFAILURE   0x20000000

ADV LSTATUS RegGetValueW(HKEY key, LPCWSTR sub, LPCWSTR name, DWORD flags, LPDWORD type_out, PVOID data, LPDWORD cb)
{
    HKEY k = key;
    if (sub && *sub) { LSTATUS r = RegOpenKeyExW(key, sub, 0, 0x20019, &k); if (r) return r; }
    DWORD type = 0, size = 0;
    LSTATUS r = RegQueryValueExW(k, name, NULL, &type, NULL, &size);
    if (!r) {
        static const DWORD rt[12] = { RRF_RT_REG_NONE, RRF_RT_REG_SZ, RRF_RT_REG_EXPAND_SZ, RRF_RT_REG_BINARY,
                                      RRF_RT_REG_DWORD, 0, 0, RRF_RT_REG_MULTI_SZ, 0, 0, 0, RRF_RT_REG_QWORD };
        DWORD allowed = type < 12 ? rt[type] : 0;
        int expand = type == REG_EXPAND_SZ && !(flags & RRF_NOEXPAND);
        if (expand) allowed = (flags & RRF_RT_REG_SZ) ? RRF_RT_REG_SZ : 0;   /* expanded = REG_SZ */
        if (!(flags & allowed)) r = ERROR_UNSUPPORTED_TYPE;
        else {
            int is_str = type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ;
            BYTE *raw = alloc(size + 4);
            DWORD rsz = size;
            r = raw ? RegQueryValueExW(k, name, NULL, &type, raw, &rsz) : 8;
            if (!r) {
                if (is_str && (rsz < 2 || ((WCHAR *)raw)[rsz / 2 - 1])) { ((WCHAR *)raw)[rsz / 2] = 0; rsz = (rsz & ~1u) + 2; }
                BYTE *src = raw;
                DWORD ssz = rsz;
                WCHAR *exp = NULL;
                if (expand) {
                    UNICODE_STRING in, outs;
                    RtlInitUnicodeString(&in, (WCHAR *)raw);
                    ULONG need = 0;
                    outs.Buffer = NULL; outs.Length = 0; outs.MaximumLength = 0;
                    RtlExpandEnvironmentStrings_U(NULL, &in, &outs, &need);
                    exp = alloc(need + 2);
                    outs.Buffer = exp; outs.MaximumLength = (USHORT)need;
                    if (exp && NT_SUCCESS(RtlExpandEnvironmentStrings_U(NULL, &in, &outs, &need))) { src = (BYTE *)exp; ssz = need; }
                    type = REG_SZ;
                }
                if (data && cb && ssz > *cb) r = ERROR_MORE_DATA;
                else if (data) memcpy(data, src, ssz);
                if (cb) *cb = ssz;
                release(exp);
            }
            release(raw);
        }
    }
    if (r && (flags & RRF_ZEROONFAILURE) && data && cb) memset(data, 0, *cb);
    if (type_out) *type_out = r == ERROR_SUCCESS || r == ERROR_MORE_DATA ? type : 0;
    if (k != key) RegCloseKey(k);
    return r;
}

/* ---------------- enumeration / information ---------------- */

ADV LSTATUS RegEnumKeyExW(HKEY key, DWORD index, LPWSTR name, LPDWORD cch, LPDWORD reserved, LPWSTR cls,
                          LPDWORD cch_cls, LARGE_INTEGER *last_write)
{
    (void)reserved;
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    uint8_t buf[24 + 512 + 512];
    ULONG got;
    st = NtEnumerateKey(h, index, KeyNodeInformation, buf, sizeof buf, &got);
    if (!NT_SUCCESS(st)) return err(st);
    ULONG nlen = ((ULONG *)(buf + 8))[3] / 2, clen = ((ULONG *)(buf + 8))[2] / 2, coff = ((ULONG *)(buf + 8))[1];
    if (*cch <= nlen) { *cch = nlen; return ERROR_MORE_DATA; }
    memcpy(name, buf + 24, nlen * 2);
    name[nlen] = 0;
    *cch = nlen;
    if (cls && cch_cls) {
        if (*cch_cls <= clen) { *cch_cls = clen; return ERROR_MORE_DATA; }
        if (clen) memcpy(cls, buf + coff, clen * 2);
        cls[clen] = 0;
        *cch_cls = clen;
    }
    if (last_write) memcpy(last_write, buf, 8);
    return ERROR_SUCCESS;
}

ADV LSTATUS RegEnumKeyW(HKEY key, DWORD index, LPWSTR name, DWORD cch)
{
    return RegEnumKeyExW(key, index, name, &cch, NULL, NULL, NULL, NULL);
}

ADV LSTATUS RegEnumValueW(HKEY key, DWORD index, LPWSTR name, LPDWORD cch, LPDWORD reserved, LPDWORD type,
                          BYTE *data, LPDWORD cb)
{
    (void)reserved;
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    ULONG got = 0;
    uint8_t probe[32];
    st = NtEnumerateValueKey(h, index, KeyValueFullInformation, probe, sizeof probe, &got);
    if (!NT_SUCCESS(st) && st != STATUS_BUFFER_OVERFLOW && st != STATUS_BUFFER_TOO_SMALL) return err(st);
    uint8_t *buf = alloc(got + 8);
    if (!buf) return 8;
    st = NtEnumerateValueKey(h, index, KeyValueFullInformation, buf, got + 8, &got);
    LSTATUS r = err(st);
    if (!r) {
        ULONG *f = (ULONG *)buf;                      /* TitleIndex, Type, DataOffset, DataLength, NameLength */
        ULONG nlen = f[4] / 2;
        if (*cch <= nlen) { *cch = nlen; r = ERROR_MORE_DATA; }
        else {
            memcpy(name, buf + 20, nlen * 2);
            name[nlen] = 0;
            *cch = nlen;
            if (type) *type = f[1];
            if (cb) {
                if (data && *cb < f[3]) r = ERROR_MORE_DATA;
                else if (data) memcpy(data, buf + f[2], f[3]);
                *cb = f[3];
            }
        }
    }
    release(buf);
    return r;
}

ADV LSTATUS RegQueryInfoKeyW(HKEY key, LPWSTR cls, LPDWORD cch_cls, LPDWORD reserved, LPDWORD subkeys,
                             LPDWORD max_sub, LPDWORD max_cls, LPDWORD values, LPDWORD max_vname, LPDWORD max_vdata,
                             LPDWORD sd, LARGE_INTEGER *last_write)
{
    (void)reserved;
    HANDLE h;
    NTSTATUS st = resolve(key, &h);
    if (!NT_SUCCESS(st)) return err(st);
    uint8_t buf[44 + 512];
    ULONG got;
    st = NtQueryKey(h, KeyFullInformation, buf, sizeof buf, &got);
    if (!NT_SUCCESS(st)) return err(st);
    ULONG *t = (ULONG *)(buf + 8);   /* TitleIndex, ClassOffset, ClassLength, SubKeys, MaxNameLen, MaxClassLen, Values, MaxValueNameLen, MaxValueDataLen */
    if (cls && cch_cls) {
        ULONG clen = t[2] / 2;
        if (*cch_cls <= clen) { *cch_cls = clen; return ERROR_MORE_DATA; }
        if (clen) memcpy(cls, buf + 44, clen * 2);
        cls[clen] = 0;
        *cch_cls = clen;
    } else if (cch_cls) *cch_cls = t[2] / 2;
    if (subkeys) *subkeys = t[3];
    if (max_sub) *max_sub = t[4] / 2;
    if (max_cls) *max_cls = t[5] / 2;
    if (values) *values = t[6];
    if (max_vname) *max_vname = t[7] / 2;
    if (max_vdata) *max_vdata = t[8];
    if (sd) *sd = 0;
    if (last_write) memcpy(last_write, buf, 8);
    return ERROR_SUCCESS;
}

/* ---------------- deletion ---------------- */

ADV LSTATUS RegDeleteKeyExW(HKEY key, LPCWSTR sub, ACCESS_MASK view, DWORD reserved)
{
    (void)view; (void)reserved;
    if (!sub) return ERROR_INVALID_PARAMETER;
    HKEY k;
    LSTATUS r = RegOpenKeyExW(key, sub, 0, 0x10000 /* DELETE */, &k);
    if (r) return r;
    r = err(NtDeleteKey(k));
    NtClose(k);
    return r;
}

ADV LSTATUS RegDeleteKeyW(HKEY key, LPCWSTR sub) { return RegDeleteKeyExW(key, sub, 0, 0); }

ADV LSTATUS RegDeleteTreeW(HKEY key, LPCWSTR sub)
{
    HKEY k = key;
    if (sub && *sub) { LSTATUS r = RegOpenKeyExW(key, sub, 0, 0xF003F, &k); if (r) return r; }
    WCHAR name[256];
    LSTATUS r = ERROR_SUCCESS;
    for (;;) {                                         /* always the first child: the list shrinks */
        DWORD n = 256;
        if (RegEnumKeyExW(k, 0, name, &n, NULL, NULL, NULL, NULL)) break;
        if ((r = RegDeleteTreeW(k, name))) break;
    }
    while (!r) {
        DWORD n = 256;
        if (RegEnumValueW(k, 0, name, &n, NULL, NULL, NULL, NULL)) break;
        r = RegDeleteValueW(k, name);
    }
    if (k != key) {
        if (!r) r = err(NtDeleteKey(k));
        NtClose(k);
    }
    return r;
}

/* ---------------- ANSI versions ---------------- */

static WCHAR *to_w(LPCSTR s)
{
    if (!s) return NULL;
    ULONG bytes = 0;
    ULONG len = 0;
    while (s[len]) len++;
    RtlUTF8ToUnicodeN(NULL, 0, &bytes, s, len + 1);
    WCHAR *w = alloc(bytes + 2);
    if (w) RtlUTF8ToUnicodeN(w, bytes, &bytes, s, len + 1);
    return w;
}

static int is_string_type(DWORD t) { return t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ; }

ADV LSTATUS RegOpenKeyExA(HKEY key, LPCSTR sub, DWORD options, ACCESS_MASK access, PHKEY out)
{
    WCHAR *w = to_w(sub);
    LSTATUS r = RegOpenKeyExW(key, w, options, access, out);
    release(w);
    return r;
}

ADV LSTATUS RegOpenKeyA(HKEY key, LPCSTR sub, PHKEY out) { return RegOpenKeyExA(key, sub, 0, 0x2000000, out); }

ADV LSTATUS RegCreateKeyExA(HKEY key, LPCSTR sub, DWORD reserved, LPSTR cls, DWORD options, ACCESS_MASK access,
                            LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disposition)
{
    WCHAR *w = to_w(sub), *wc = to_w(cls);
    LSTATUS r = RegCreateKeyExW(key, w, reserved, wc, options, access, sa, out, disposition);
    release(w);
    release(wc);
    return r;
}

ADV LSTATUS RegCreateKeyA(HKEY key, LPCSTR sub, PHKEY out) { return RegCreateKeyExA(key, sub, 0, NULL, 0, 0x2000000, NULL, out, NULL); }

ADV LSTATUS RegSetValueExA(HKEY key, LPCSTR name, DWORD reserved, DWORD type, const BYTE *data, DWORD cb)
{
    WCHAR *wn = to_w(name);
    LSTATUS r;
    if (is_string_type(type) && data) {                /* convert exactly cb bytes of UTF-8 */
        ULONG bytes = 0;
        RtlUTF8ToUnicodeN(NULL, 0, &bytes, (const char *)data, cb);
        WCHAR *w = alloc(bytes + 2);
        if (w) RtlUTF8ToUnicodeN(w, bytes, &bytes, (const char *)data, cb);
        r = w ? RegSetValueExW(key, wn, reserved, type, (BYTE *)w, bytes) : 8;
        release(w);
    } else {
        r = RegSetValueExW(key, wn, reserved, type, data, cb);
    }
    release(wn);
    return r;
}

ADV LSTATUS RegQueryValueExA(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, BYTE *data, LPDWORD cb)
{
    (void)reserved;
    WCHAR *wn = to_w(name);
    DWORD t = 0, size = 0;
    LSTATUS r = RegQueryValueExW(key, wn, NULL, &t, NULL, &size);
    if (!r) {
        BYTE *raw = alloc(size + 2);
        r = raw ? RegQueryValueExW(key, wn, NULL, &t, raw, &size) : 8;
        if (!r) {
            BYTE *src = raw;
            ULONG ssz = size;
            char *conv = NULL;
            if (is_string_type(t)) {
                ULONG bytes = 0;
                RtlUnicodeToUTF8N(NULL, 0, &bytes, (WCHAR *)raw, size);
                conv = alloc(bytes + 1);
                if (conv) RtlUnicodeToUTF8N(conv, bytes, &bytes, (WCHAR *)raw, size);
                src = (BYTE *)conv;
                ssz = bytes;
            }
            if (data && cb && ssz > *cb) r = ERROR_MORE_DATA;
            else if (data && src) memcpy(data, src, ssz);
            if (cb) *cb = ssz;
            release(conv);
        }
        release(raw);
    }
    if (type) *type = t;
    release(wn);
    return r;
}

ADV LSTATUS RegDeleteValueA(HKEY key, LPCSTR name)
{
    WCHAR *w = to_w(name);
    LSTATUS r = RegDeleteValueW(key, w);
    release(w);
    return r;
}

ADV LSTATUS RegDeleteKeyA(HKEY key, LPCSTR sub)
{
    WCHAR *w = to_w(sub);
    LSTATUS r = RegDeleteKeyW(key, w);
    release(w);
    return r;
}

ADV LSTATUS RegDeleteKeyExA(HKEY key, LPCSTR sub, ACCESS_MASK view, DWORD reserved)
{
    WCHAR *w = to_w(sub);
    LSTATUS r = RegDeleteKeyExW(key, w, view, reserved);
    release(w);
    return r;
}

ADV LSTATUS RegDeleteTreeA(HKEY key, LPCSTR sub)
{
    WCHAR *w = to_w(sub);
    LSTATUS r = RegDeleteTreeW(key, w);
    release(w);
    return r;
}

static LSTATUS name_to_a(const WCHAR *w, DWORD wlen, LPSTR out, LPDWORD cch)
{
    ULONG bytes = 0;
    RtlUnicodeToUTF8N(NULL, 0, &bytes, w, wlen * 2);
    if (*cch <= bytes) { *cch = bytes; return ERROR_MORE_DATA; }
    RtlUnicodeToUTF8N(out, *cch, &bytes, w, wlen * 2);
    out[bytes] = 0;
    *cch = bytes;
    return ERROR_SUCCESS;
}

ADV LSTATUS RegEnumKeyExA(HKEY key, DWORD index, LPSTR name, LPDWORD cch, LPDWORD reserved, LPSTR cls,
                          LPDWORD cch_cls, LARGE_INTEGER *last_write)
{
    (void)reserved; (void)cls;
    WCHAR w[256];
    DWORD n = 256;
    LSTATUS r = RegEnumKeyExW(key, index, w, &n, NULL, NULL, NULL, last_write);
    if (r) return r;
    if (cch_cls) *cch_cls = 0;
    return name_to_a(w, n, name, cch);
}

ADV LSTATUS RegEnumKeyA(HKEY key, DWORD index, LPSTR name, DWORD cch) { return RegEnumKeyExA(key, index, name, &cch, NULL, NULL, NULL, NULL); }

ADV LSTATUS RegEnumValueA(HKEY key, DWORD index, LPSTR name, LPDWORD cch, LPDWORD reserved, LPDWORD type,
                          BYTE *data, LPDWORD cb)
{
    (void)reserved;
    WCHAR *w = alloc(16384 * 2);                       /* heap: no ___chkstk_ms without a CRT */
    char *an = alloc(16384 * 3);
    if (!w || !an) { release(w); release(an); return 8; }
    DWORD n = 16384, t = 0;
    LSTATUS r = RegEnumValueW(key, index, w, &n, NULL, &t, NULL, NULL);
    if (!r) {
        if (type) *type = t;
        w[n] = 0;
        DWORD acch = 16384 * 3;
        if (name_to_a(w, n, an, &acch)) r = ERROR_MORE_DATA;
        else {
            r = RegQueryValueExA(key, an, NULL, NULL, data, cb);
            if (!r || r == ERROR_MORE_DATA) {
                LSTATUS rn = name_to_a(w, n, name, cch);
                if (rn) r = rn;
            }
        }
    }
    release(w);
    release(an);
    return r;
}

ADV LSTATUS RegQueryInfoKeyA(HKEY key, LPSTR cls, LPDWORD cch_cls, LPDWORD reserved, LPDWORD subkeys,
                             LPDWORD max_sub, LPDWORD max_cls, LPDWORD values, LPDWORD max_vname, LPDWORD max_vdata,
                             LPDWORD sd, LARGE_INTEGER *last_write)
{
    if (cls && cch_cls && *cch_cls) cls[0] = 0;
    if (cch_cls) *cch_cls = 0;
    return RegQueryInfoKeyW(key, NULL, NULL, reserved, subkeys, max_sub, max_cls, values, max_vname, max_vdata, sd, last_write);
}

ADV LSTATUS RegGetValueA(HKEY key, LPCSTR sub, LPCSTR name, DWORD flags, LPDWORD type, PVOID data, LPDWORD cb)
{
    WCHAR *ws = to_w(sub), *wn = to_w(name);
    DWORD t = 0, size = 0;
    LSTATUS r = RegGetValueW(key, ws, wn, flags, &t, NULL, &size);
    if (!r) {
        BYTE *raw = alloc(size + 2);
        r = raw ? RegGetValueW(key, ws, wn, flags, &t, raw, &size) : 8;
        if (!r) {
            if (is_string_type(t)) {
                ULONG bytes = 0;
                RtlUnicodeToUTF8N(NULL, 0, &bytes, (WCHAR *)raw, size);
                if (data && cb && bytes > *cb) r = ERROR_MORE_DATA;
                else if (data) RtlUnicodeToUTF8N(data, bytes, &bytes, (WCHAR *)raw, size);
                if (cb) *cb = bytes;
            } else {
                if (data && cb && size > *cb) r = ERROR_MORE_DATA;
                else if (data) memcpy(data, raw, size);
                if (cb) *cb = size;
            }
        }
        release(raw);
    }
    if (type) *type = t;
    release(ws);
    release(wn);
    return r;
}

/* change notification: accepted, never signaled (the registry has no
 * watchers yet; DXVK asks only to follow OpenVR's key) */
ADV LSTATUS RegNotifyChangeKeyValue(HKEY key, BOOL subtree, DWORD filter, HANDLE event, BOOL async)
{
    (void)subtree; (void)filter;
    if (!key) return ERROR_INVALID_HANDLE;
    if (async && !event) return ERROR_INVALID_PARAMETER;
    return async ? ERROR_SUCCESS : ERROR_CALL_NOT_IMPLEMENTED;
}

/* only the local registry exists: a NULL or empty machine name gives the key back */
ADV LSTATUS RegConnectRegistryW(LPCWSTR machine, HKEY key, PHKEY out)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    if (machine && machine[0]) { *out = NULL; return 53; }   /* ERROR_BAD_NETPATH */
    if (predef_index(key) < 0) { *out = NULL; return ERROR_INVALID_HANDLE; }
    *out = key;
    return ERROR_SUCCESS;
}

ADV LSTATUS RegConnectRegistryA(LPCSTR machine, HKEY key, PHKEY out)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    if (machine && machine[0]) { *out = NULL; return 53; }
    return RegConnectRegistryW(NULL, key, out);
}
