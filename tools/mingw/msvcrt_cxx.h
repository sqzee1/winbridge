/* Force-included (-include) when C++ is built against msvcrt.dll with a
 * mingw-w64 toolchain whose default CRT is UCRT (see Makefile, CRT_FLAGS).
 * That libstdc++ was configured for UCRT, so <cstdlib> does
 * `using ::quick_exit;`, which msvcrt's headers do not declare. Nothing in
 * our programs calls them; the declarations only let the headers parse. */
#ifdef __cplusplus
extern "C" {
#endif
int at_quick_exit(void (*)(void));
void quick_exit(int) __attribute__((noreturn));
#ifdef __cplusplus
}
#endif
