#pragma once

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>

namespace astl_test {

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline void check(
    bool condition,
    const char* expr,
    const char* file,
    int line) {

    if (condition) {
        return;
    }

    std::fprintf(
        stderr,
        "FAIL %s:%d: %s\n",
        file,
        line,
        expr);
    ++failure_count();
}

inline int report_and_exit() {
    if (failure_count() == 0) {
        std::printf("All tests passed.\n");
        return EXIT_SUCCESS;
    }

    std::fprintf(
        stderr,
        "%d test(s) failed.\n",
        failure_count());
    return EXIT_FAILURE;
}

} // namespace astl_test

#define ASTL_CHECK(expr) \
    ::astl_test::check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

#define ASTL_CHECK_EQ(a, b) ASTL_CHECK((a) == (b))
#define ASTL_CHECK_NE(a, b) ASTL_CHECK((a) != (b))
#define ASTL_CHECK_TRUE(expr) ASTL_CHECK(expr)
#define ASTL_CHECK_FALSE(expr) ASTL_CHECK(!(expr))
