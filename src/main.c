/* winbridge - run a Windows x86-64 PE on Linux.  usage: winbridge prog.exe
 *
 * Boot sequence (mirrors what the Windows kernel does before user mode):
 *   1. map ntdll.dll and connect its service stubs to the gate
 *   2. map the exe and its imports
 *   3. build PEB (with std handles), main thread object and TEB
 *   4. enter the exe entry point with rcx = PEB
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "loader/loader.h"
#include "wbcore/wbcore.h"

#include <stdio.h>
#include <stdlib.h>

extern void wb_gate_entry(void); /* gate.S */

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s program.exe\n", argv[0]);
        return 2;
    }
    wb_trace = getenv("WB_TRACE") != NULL;

    wb_module *ntdll = wb_load_dll("ntdll.dll");
    if (!ntdll) {
        fprintf(stderr, "winbridge: cannot load ntdll.dll (set WB_DLL_PATH?)\n");
        return 1;
    }
    void **gate = wb_module_export(ntdll, "__wb_gate", 0);
    if (!gate) {
        fprintf(stderr, "winbridge: ntdll.dll does not export __wb_gate\n");
        return 1;
    }
    *gate = (void *)wb_gate_entry;

    wb_module *exe = wb_load_exe(argv[1]);
    if (!exe) return 1;

    if (wb_peb_init(exe->base) < 0 || wb_thread_init_main() < 0) {
        fprintf(stderr, "winbridge: process environment setup failed\n");
        return 1;
    }

    wb_thread_run_main(exe->entry, wb_peb()); /* does not return */
    return 0;
}
