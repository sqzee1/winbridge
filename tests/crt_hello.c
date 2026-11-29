/* crt_hello.c - phase 4: an ordinary C program built with the normal
 * mingw-w64 CRT (crt2.o + msvcrt.dll imports). Everything it prints is
 * what Windows' msvcrt.dll prints (3-digit exponents, 32-bit long).
 * Output must match tests/expected/crt_hello.out.
 * __USE_MINGW_ANSI_STDIO 0: printf/sprintf come from msvcrt.dll (WinBridge's
 * own formatter), not from mingw's statically linked C99 implementation.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define __USE_MINGW_ANSI_STDIO 0
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void at1(void) { puts("atexit 1 (registered first, runs last)"); }
static void at2(void) { puts("atexit 2"); }

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int main(int argc, char **argv)
{
    atexit(at1);
    atexit(at2);

    printf("crt_hello: C runtime\n");
    size_t n0 = strlen(argv[0]);
    printf("argc=%d argv0_ends_with_exe=%d\n", argc, n0 > 4 && strcmp(argv[0] + n0 - 4, ".exe") == 0);

    /* integers */
    printf("[%d] [%5d] [%-5d] [%05d] [%+d] [% d] [%d]\n", 42, 42, 42, 42, 42, 42, -7);
    printf("[%x] [%X] [%#x] [%o] [%#o] [%u]\n", 255, 255, 255, 8, 8, 4294967295u);
    printf("[%lld] [%I64d] [%llx] [%ld] [%hd]\n", -9223372036854775807LL - 1, 1234567890123LL,
           0x1234567890abcdefULL, 2147483647L, (short)-2);
    printf("[%*d] [%-*d] [%.3d] [%.0d]\n", 6, 1, 4, 2, 7, 0);

    /* strings and characters */
    printf("[%s] [%10s] [%-10s] [%.3s] [%c] [%%] [%s]\n", "abc", "abc", "abc", "abcdef", 'Z', (char *)NULL);

    /* floating point: exact decimal conversion, msvcrt exponent style */
    printf("[%f] [%.2f] [%10.3f] [%-10.1f] [%e] [%.3E]\n", 3.14159265, 2.675, -1.5, 0.05, 12345.6789, 0.000123456);
    printf("[%g] [%g] [%g] [%.10g] [%g] [%G]\n", 100000.0, 1000000.0, 0.0001, 1.0 / 3, 0.00001, 1.5e-10);
    printf("[%.17g] [%f] [%e] [%.3f] [%+.1e]\n", 0.1, 1e22, 0.0, 999.9996, -0.000987654);
    printf("[%#.0f] [%#g] [%08.3f] [%.15g]\n", 3.0, 2.0, -3.14159, 123456789.123456789);

    /* sprintf */
    char buf[64];
    int n = sprintf(buf, "%d-%s-%.1f", 7, "x", 2.25);
    printf("sprintf=\"%s\" n=%d\n", buf, n);

    /* conversions */
    char *end;
    long v = strtol("  -123xyz", &end, 10);
    printf("strtol=%ld rest=%s strtoul(ff,16)=%lu atoi=%d\n", v, end, strtoul("ff", NULL, 16), atoi("42"));
    errno = 0;
    v = strtol("99999999999", NULL, 10);
    printf("overflow: %ld errno_is_ERANGE=%d\n", v, errno == ERANGE);
    printf("strtod=%.4f\n", strtod("6.0221e23", NULL) / 1e23);

    /* memory */
    int *a = malloc(4 * sizeof(int));
    a[0] = 5; a[1] = 3; a[2] = 9; a[3] = 1;
    qsort(a, 4, sizeof(int), cmp_int);
    a = realloc(a, 1000 * sizeof(int));
    printf("qsort: %d %d %d %d\n", a[0], a[1], a[2], a[3]);
    free(a);
    int *z = calloc(100, sizeof(int));
    int allzero = 1;
    for (int i = 0; i < 100; i++) allzero &= z[i] == 0;
    printf("calloc zeroed=%d\n", allzero);
    free(z);

    /* strings */
    char s[32] = "hello";
    strcat(s, ", world");
    memmove(s + 1, s, 5);                     /* overlapping */
    printf("%s | len=%u cmp=%d chr=%s str=%s up=%c digit=%d\n", s, (unsigned)strlen(s),
           strcmp("abc", "abd") < 0, strchr("find-me", '-'), strstr("haystack", "st"),
           toupper('q'), isdigit('7') != 0);
    printf("strerror(2)=%s\n", strerror(2));

    return 0;
}
