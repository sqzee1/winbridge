/* registry_client.c - the Nt*Key services of a WinBridge process.
 *
 * The registry lives in the wbserver (registry.c runs there), so every
 * process of the prefix sees the same keys and only one process writes
 * the hive files. A key handle here is a local handle whose object holds
 * the key's handle in the server (sid); each service is one round trip:
 *   request: WBS_REG, type = service, a = key, ids[0..2] = ULONG arguments,
 *            payload = 2 blobs (name, class or data)
 *   reply:   status, id = new key, value = ResultLength, value2 = Disposition,
 *            payload = the output buffer (copied straight to the caller's)
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"
#include "server.h"

#include <stdlib.h>
#include <string.h>

static NTSTATUS remote_key(HANDLE h, int32_t *out)
{
    *out = 0;
    if (!h) return STATUS_SUCCESS;
    NTSTATUS st;
    wb_object *o = wb_handle_ref(h, WB_OBJ_KEY, &st);
    if (!o) return st;
    *out = o->sid;
    wb_obj_release(o);
    return *out > 0 ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }

static NTSTATUS reg_call(uint32_t svc, int32_t key, uint32_t a0, uint32_t a1, uint32_t a2,
                         const void *b0, uint32_t l0, const void *b1, uint32_t l1,
                         void *out, ULONG outcap, wbs_rsp *rs)
{
    uint32_t total = 8 + pad4(l0) + pad4(l1);
    uint8_t *pl = calloc(1, total);
    if (!pl) return STATUS_NO_MEMORY;
    memcpy(pl, &l0, 4);
    if (l0) memcpy(pl + 4, b0, l0);
    memcpy(pl + 4 + pad4(l0), &l1, 4);
    if (l1) memcpy(pl + 8 + pad4(l0), b1, l1);

    wbs_req rq;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_REG;
    rq.type = svc;
    rq.a = key;
    uint32_t args[3] = { a0, a1, a2 };
    memcpy(rq.ids, args, sizeof args);
    rq.payload_len = total;
    memset(rs, 0, sizeof *rs);
    NTSTATUS st = wbs_call_ex(&rq, pl, -1, rs, out, out ? outcap : 0, NULL);
    free(pl);
    return st;
}

static NTSTATUS publish(int32_t sid, PHANDLE out)
{
    wb_object *o = wb_obj_new(WB_OBJ_KEY);
    if (!o) { wbs_reg_close(sid); return STATUS_NO_MEMORY; }
    o->sid = sid;
    HANDLE h;
    NTSTATUS st = wb_handle_alloc(o, &h);
    wb_obj_release(o);               /* on failure this closes the key in the server */
    if (NT_SUCCESS(st)) *out = h;
    return st;
}

static uint32_t ustr_len(const UNICODE_STRING *s) { return s && s->Buffer ? s->Length : 0; }
static const void *ustr_buf(const UNICODE_STRING *s) { return s ? s->Buffer : NULL; }

static void result_length(NTSTATUS st, const wbs_rsp *rs, PULONG out)
{
    if (out && (NT_SUCCESS(st) || st == STATUS_BUFFER_OVERFLOW || st == STATUS_BUFFER_TOO_SMALL))
        *out = (ULONG)rs->value;
}

static NTSTATUS open_or_create(int create, PHANDLE KeyHandle, POBJECT_ATTRIBUTES oa, ULONG TitleIndex,
                               PUNICODE_STRING Class, ULONG Options, PULONG Disposition)
{
    if (!KeyHandle) return STATUS_ACCESS_VIOLATION;
    if (!oa || !oa->ObjectName) return STATUS_OBJECT_NAME_INVALID;
    int32_t root;
    NTSTATUS st = remote_key(oa->RootDirectory, &root);
    if (!NT_SUCCESS(st)) return st;
    wbs_rsp rs;
    st = reg_call(create ? WBR_CREATE : WBR_OPEN, root, oa->Attributes, Options, TitleIndex,
                  ustr_buf(oa->ObjectName), ustr_len(oa->ObjectName), ustr_buf(Class), ustr_len(Class), NULL, 0, &rs);
    if (!NT_SUCCESS(st)) return st;
    NTSTATUS hs = publish(rs.id, KeyHandle);
    if (!NT_SUCCESS(hs)) return hs;
    if (Disposition) *Disposition = (ULONG)rs.value2;
    return st;
}

NTSTATUS wb_NtCreateKey(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
                        ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition)
{
    (void)DesiredAccess;
    return open_or_create(1, KeyHandle, ObjectAttributes, TitleIndex, Class, CreateOptions, Disposition);
}

NTSTATUS wb_NtOpenKeyEx(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, ULONG OpenOptions)
{
    (void)DesiredAccess;
    return open_or_create(0, KeyHandle, ObjectAttributes, 0, NULL, OpenOptions, NULL);
}

NTSTATUS wb_NtOpenKey(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes)
{
    return wb_NtOpenKeyEx(KeyHandle, DesiredAccess, ObjectAttributes, 0);
}

/* service on an open key with an optional name/data and output buffer */
static NTSTATUS on_key(uint32_t svc, HANDLE h, uint32_t a0, uint32_t a1, uint32_t a2,
                       const UNICODE_STRING *name, const void *data, uint32_t dlen,
                       void *out, ULONG outcap, PULONG result)
{
    int32_t key;
    NTSTATUS st = remote_key(h, &key);
    if (!NT_SUCCESS(st)) return st;
    if (!h) return STATUS_INVALID_HANDLE;
    wbs_rsp rs;
    st = reg_call(svc, key, a0, a1, a2, ustr_buf(name), ustr_len(name), data, dlen, out, outcap, &rs);
    result_length(st, &rs, result);
    return st;
}

NTSTATUS wb_NtDeleteKey(HANDLE KeyHandle)
{
    return on_key(WBR_DELETE, KeyHandle, 0, 0, 0, NULL, NULL, 0, NULL, 0, NULL);
}

NTSTATUS wb_NtSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type,
                          PVOID Data, ULONG DataSize)
{
    if (DataSize && !Data) return STATUS_ACCESS_VIOLATION;
    if (DataSize > WBS_PAYLOAD_MAX - 1024) return STATUS_INSUFFICIENT_RESOURCES;
    return on_key(WBR_SET_VALUE, KeyHandle, TitleIndex, Type, 0, ValueName, Data, DataSize, NULL, 0, NULL);
}

NTSTATUS wb_NtDeleteValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName)
{
    return on_key(WBR_DELETE_VALUE, KeyHandle, 0, 0, 0, ValueName, NULL, 0, NULL, 0, NULL);
}

NTSTATUS wb_NtQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG KeyValueInformationClass,
                            PVOID KeyValueInformation, ULONG Length, PULONG ResultLength)
{
    return on_key(WBR_QUERY_VALUE, KeyHandle, KeyValueInformationClass, Length, 0, ValueName, NULL, 0,
                  KeyValueInformation, Length, ResultLength);
}

NTSTATUS wb_NtEnumerateValueKey(HANDLE KeyHandle, ULONG Index, ULONG KeyValueInformationClass,
                                PVOID KeyValueInformation, ULONG Length, PULONG ResultLength)
{
    return on_key(WBR_ENUM_VALUE, KeyHandle, Index, KeyValueInformationClass, Length, NULL, NULL, 0,
                  KeyValueInformation, Length, ResultLength);
}

NTSTATUS wb_NtEnumerateKey(HANDLE KeyHandle, ULONG Index, ULONG KeyInformationClass, PVOID KeyInformation,
                           ULONG Length, PULONG ResultLength)
{
    return on_key(WBR_ENUM_KEY, KeyHandle, Index, KeyInformationClass, Length, NULL, NULL, 0,
                  KeyInformation, Length, ResultLength);
}

NTSTATUS wb_NtQueryKey(HANDLE KeyHandle, ULONG KeyInformationClass, PVOID KeyInformation, ULONG Length, PULONG ResultLength)
{
    return on_key(WBR_QUERY_KEY, KeyHandle, KeyInformationClass, Length, 0, NULL, NULL, 0,
                  KeyInformation, Length, ResultLength);
}

NTSTATUS wb_NtFlushKey(HANDLE KeyHandle)
{
    return on_key(WBR_FLUSH, KeyHandle, 0, 0, 0, NULL, NULL, 0, NULL, 0, NULL);
}
