#ifndef WB_LOADER_H
#define WB_LOADER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  *base;       /* where the image is mapped */
    size_t    size;       /* SizeOfImage */
    uint64_t  pref_base;  /* ImageBase from the headers */
    void     *entry;      /* absolute entry point address */
    uint64_t  stack_reserve;
} wb_image;

/* Map, relocate, bind imports and protect a PE32+ x86-64 image.
 * Returns 0 on success; prints the reason and returns -1 on failure. */
int wb_pe_load(const char *path, wb_image *out);

#endif
