/* object.c - object lifetime and the per-process handle table.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wbcore.h"
#include "server.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HANDLE_MAX (1u << 20)

static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static wb_object **table;
static uint32_t table_cap;
static uint32_t free_hint;

wb_object *wb_obj_new(wb_obj_type type)
{
    wb_object *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->type = type;
    atomic_init(&o->refs, 1);
    return o;
}

void wb_obj_ref(wb_object *o)
{
    atomic_fetch_add(&o->refs, 1);
}

void wb_obj_release(wb_object *o)
{
    if (!o || atomic_fetch_sub(&o->refs, 1) != 1) return;
    if (o->sid > 0) {                       /* object kept by the wbserver */
        if (o->type == WB_OBJ_KEY) wbs_reg_close(o->sid);
        else wbs_close(o->sid);
    }
    switch (o->type) {
    case WB_OBJ_FILE:
        wb_file_destroy(o);
        break;
    case WB_OBJ_THREAD:
        /* a running thread holds its own reference, so we only get here
         * after it exited; the pthread was created detached */
        if (o->u.thread.remote) wb_obj_release(o->u.thread.remote);
        free(o->u.thread.susp_ctx);
        break;
    case WB_OBJ_PROCESS:
        if (o->u.process.resume_fd >= 0) close(o->u.process.resume_fd);   /* never resumed: dies with EOF */
        break;
    case WB_OBJ_SECTION:
        if (o->u.section.file) wb_obj_release(o->u.section.file);
        if (o->u.section.fd >= 0) close(o->u.section.fd);
        break;
    case WB_OBJ_KEY:
        wb_key_release(o);
        break;
    case WB_OBJ_IOCP:
        wb_iocp_destroy(o);
        break;
    case WB_OBJ_TIMER:
        wb_timer_destroy(o);
        break;
    default:
        break;
    }
    free(o);
}

static uint32_t handle_to_index(HANDLE h)
{
    uintptr_t v = (uintptr_t)h;
    if (v == 0 || (v & 3) || v / 4 > HANDLE_MAX) return UINT32_MAX;
    return (uint32_t)(v / 4 - 1);
}

NTSTATUS wb_handle_alloc(wb_object *o, HANDLE *out)
{
    pthread_mutex_lock(&table_lock);
    uint32_t i;
    for (i = free_hint; i < table_cap && table[i]; i++) {}
    if (i == table_cap) {
        uint32_t ncap = table_cap ? table_cap * 2 : 64;
        if (ncap > HANDLE_MAX) { pthread_mutex_unlock(&table_lock); return STATUS_NO_MEMORY; }
        wb_object **n = realloc(table, ncap * sizeof *n);
        if (!n) { pthread_mutex_unlock(&table_lock); return STATUS_NO_MEMORY; }
        memset(n + table_cap, 0, (ncap - table_cap) * sizeof *n);
        table = n;
        table_cap = ncap;
    }
    wb_obj_ref(o);
    table[i] = o;
    free_hint = i + 1;
    pthread_mutex_unlock(&table_lock);
    *out = (HANDLE)(uintptr_t)((i + 1) * 4);
    return STATUS_SUCCESS;
}

wb_object *wb_handle_ref(HANDLE h, wb_obj_type want, NTSTATUS *st)
{
    wb_object *o = NULL;

    if (h == NtCurrentThread()) {
        o = wb_cur_thread;
        if (o) wb_obj_ref(o);
    } else {
        uint32_t i = handle_to_index(h);
        pthread_mutex_lock(&table_lock);
        if (i < table_cap && table[i]) {
            o = table[i];
            wb_obj_ref(o);
        }
        pthread_mutex_unlock(&table_lock);
    }

    if (!o) { *st = STATUS_INVALID_HANDLE; return NULL; }
    if (want && o->type != want) {
        wb_obj_release(o);
        *st = STATUS_OBJECT_TYPE_MISMATCH;
        return NULL;
    }
    *st = STATUS_SUCCESS;
    return o;
}

NTSTATUS wb_NtClose(HANDLE Handle)
{
    if (Handle == NtCurrentProcess() || Handle == NtCurrentThread())
        return STATUS_SUCCESS; /* pseudo handles: closing is a no-op on Windows too */

    uint32_t i = handle_to_index(Handle);
    pthread_mutex_lock(&table_lock);
    if (i >= table_cap || !table[i]) {
        pthread_mutex_unlock(&table_lock);
        return STATUS_INVALID_HANDLE;
    }
    wb_object *o = table[i];
    table[i] = NULL;
    if (i < free_hint) free_hint = i;
    pthread_mutex_unlock(&table_lock);

    wb_obj_release(o);
    return STATUS_SUCCESS;
}
