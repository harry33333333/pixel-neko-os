#ifndef BNET_TEST_UTIL_H
#define BNET_TEST_UTIL_H

#include <stdio.h>
#include <string.h>

static int g_test_failures = 0;
static int g_test_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_test_checks++;                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            g_test_failures++;                                                   \
        }                                                                        \
    } while (0)

#define CHECK_STR(actual, expected)                                              \
    do {                                                                         \
        g_test_checks++;                                                         \
        const char* _a = (actual);                                               \
        const char* _e = (expected);                                             \
        if (!_a || !_e || strcmp(_a, _e) != 0) {                                 \
            printf("FAIL %s:%d: got \"%s\", expected \"%s\"\n", __FILE__,         \
                   __LINE__, _a ? _a : "(null)", _e ? _e : "(null)");            \
            g_test_failures++;                                                   \
        }                                                                        \
    } while (0)

#define CHECK_INT(actual, expected)                                              \
    do {                                                                         \
        g_test_checks++;                                                         \
        long long _a = (long long)(actual);                                      \
        long long _e = (long long)(expected);                                    \
        if (_a != _e) {                                                          \
            printf("FAIL %s:%d: got %lld, expected %lld\n", __FILE__, __LINE__,   \
                   _a, _e);                                                      \
            g_test_failures++;                                                   \
        }                                                                        \
    } while (0)

#define TEST_SUMMARY(name)                                                       \
    do {                                                                         \
        printf("%s: %d checks, %d failures\n", name, g_test_checks,              \
               g_test_failures);                                                 \
        return g_test_failures ? 1 : 0;                                          \
    } while (0)

#endif
