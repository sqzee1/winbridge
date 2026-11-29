/* cxx_eh.cpp - phase 4: C++ exceptions (g++ SEH model: RaiseException +
 * __gxx_personality_seh0 + RtlUnwindEx), RAII destructors during unwinding,
 * rethrow, catch by base class, catch(...), exceptions across threads of
 * calls. Built with the normal mingw CRT and static libstdc++/libgcc.
 * Output must match tests/expected/cxx_eh.out.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

static int live_objects, destroyed;

struct Guard {
    int id;
    explicit Guard(int i) : id(i) { live_objects++; }
    ~Guard() { live_objects--; destroyed++; }
};

struct MyError : std::runtime_error {
    int code;
    MyError(const std::string &m, int c) : std::runtime_error(m), code(c) {}
};

static int failures;
static void check(bool ok, const char *what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

__attribute__((noinline)) static void level3(int v)
{
    Guard g(3);
    if (v == 1) throw 42;
    if (v == 2) throw MyError("deep failure", 7);
    if (v == 3) throw std::out_of_range("index");
}
__attribute__((noinline)) static void level2(int v) { Guard g(2); level3(v); }
__attribute__((noinline)) static void level1(int v) { Guard g(1); std::vector<int> big(1000, v); level2(v); }

int main()
{
    std::printf("cxx_eh: C++ exceptions\n");

    try { level1(1); check(false, "throw int"); }
    catch (int x) { check(x == 42 && live_objects == 0 && destroyed == 3, "throw int through 3 frames, 3 destructors ran"); }

    try { level1(2); }
    catch (const std::runtime_error &e) {
        const MyError *m = dynamic_cast<const MyError *>(&e);
        check(m && m->code == 7 && std::string(e.what()) == "deep failure", "catch derived by base reference, what()");
    }

    try { level1(3); }
    catch (const std::logic_error &e) { check(std::string(e.what()) == "index", "std::out_of_range caught as logic_error"); }

    try {
        try { throw MyError("inner", 1); }
        catch (MyError &e) { e.code = 99; throw; }
    } catch (const MyError &e) { check(e.code == 99, "rethrow keeps the same exception object"); }

    try { throw std::string("text"); }
    catch (...) { check(true, "catch (...)"); }

    int caught = 0;
    for (int i = 0; i < 1000; i++) {
        try { if (i % 2) throw i; }
        catch (int v) { caught += v == i; }
    }
    check(caught == 500, "1000 iterations, 500 throws caught");

    bool nested_ok = false;
    try {
        try { throw 1; }
        catch (int) {
            try { throw 2; }
            catch (int b) { nested_ok = b == 2; }
        }
    } catch (...) { nested_ok = false; }
    check(nested_ok, "try/catch inside a catch block");

    check(live_objects == 0, "no leaked objects");
    std::printf(failures ? "cxx_eh: FAILED\n" : "cxx_eh: all checks passed\n");
    return failures;
}
