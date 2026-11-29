/* winbridge - run a Windows x86-64 PE on Linux.  usage: winbridge prog.exe */
#include "loader.h"
#include "nt/teb.h"

#include <stdio.h>
#include <stdlib.h>

int wb_call_entry(void *entry, void *peb); /* arch/x86_64/call_entry.S */

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s program.exe\n", argv[0]);
        return 2;
    }

    wb_image img;
    if (wb_pe_load(argv[1], &img) < 0) return 1;
    if (wb_teb_init(img.base) < 0) {
        fprintf(stderr, "winbridge: TEB setup failed\n");
        return 1;
    }

    /* An exe normally ends in ExitProcess; returning is also accepted. */
    int code = wb_call_entry(img.entry, wb_peb());
    return code;
}
