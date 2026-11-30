/* bcryptprimitives.c - ProcessPrng, the system RNG BoringSSL and the
 * MSVC runtime call: the host's getrandom (phase 8d).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/cryptinfo.h"

EXPORT BOOL ProcessPrng(BYTE *buf, SIZE_T len)
{
    while (len) {
        wb_crypto_random r = { buf, len > 0x10000000 ? 0x10000000 : (uint32_t)len };
        NtWbUnixCall(WB_UNIX_CRYPTO, WB_CRYPTO_RANDOM, &r);  /* cannot fail, as on Windows */
        buf += r.len;
        len -= r.len;
    }
    return TRUE;
}
