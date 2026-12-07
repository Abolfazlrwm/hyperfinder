#ifndef HYPERFINDER_FUZZ_CHECK_H
#define HYPERFINDER_FUZZ_CHECK_H

#include <cstdio>
#include <cstdlib>

// A property that must hold for every input. A violation aborts, which
// libFuzzer reports as a crash together with the input that caused it, and
// which fails the corpus replay test in a normal build.
#define FUZZ_CHECK(condition)                                                          \
    do {                                                                               \
        if (!(condition)) {                                                            \
            std::fprintf(stderr, "%s:%d: property violated: %s\n", __FILE__, __LINE__, \
                         #condition);                                                  \
            std::abort();                                                              \
        }                                                                              \
    } while (false)

#endif
