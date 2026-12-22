// Tiny test helper: CHECK(condition) makes main return 1 with a message.
#pragma once
#include <cstdio>

#define CHECK(...)                                                              \
    do {                                                                        \
        if (!(__VA_ARGS__)) {                                                   \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #__VA_ARGS__); \
            return 1;                                                           \
        }                                                                       \
    } while (0)

// CHECK_THROWS(std::runtime_error, expression)
#define CHECK_THROWS(type, ...)                                                 \
    do {                                                                        \
        bool cxxe_thrown = false;                                               \
        try { (void)(__VA_ARGS__); } catch (const type&) { cxxe_thrown = true; } \
        CHECK(cxxe_thrown);                                                     \
    } while (0)
