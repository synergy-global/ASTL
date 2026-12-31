#include "test_harness.h"
#include "test_runners.h"

// No try/catch: the tests build with -fno-exceptions, like the library.
int main() {
    run_allocator_tests();
    run_container_tests();
    return astl_test::report_and_exit();
}
