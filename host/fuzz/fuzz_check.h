#pragma once

// Helpers shared by the libFuzzer targets.

#include <cstdio>
#include <cstdlib>

// A property violation is a crash as far as libFuzzer is concerned: it saves the input.
#define LANRD_FUZZ_CHECK(cond)                                                            \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                                 \
        }                                                                                 \
    } while (false)
