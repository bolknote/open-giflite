#ifndef GIFLITE_TEST_H
#define GIFLITE_TEST_H

#include <stdio.h>
#include <string.h>

extern int tests_run;
extern int tests_passed;
extern int tests_failed;

#define TEST(name) static void test_##name(void)

#define RUN_TEST(name) do { \
    printf("  Running %s... ", #name); \
    fflush(stdout); \
    tests_run++; \
    int failures_before = tests_failed; \
    test_##name(); \
    if (tests_failed == failures_before) { \
        tests_passed++; \
        printf("PASSED\n"); \
    } \
} while (0)

#define ASSERT(condition) do { \
    if (!(condition)) { \
        printf("FAILED\n"); \
        printf("    Assertion failed: %s\n", #condition); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_EQ(left, right) do { \
    if ((left) != (right)) { \
        printf("FAILED\n"); \
        printf("    Expected %s == %s\n", #left, #right); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_STR_EQ(left, right) do { \
    if (strcmp((left), (right)) != 0) { \
        printf("FAILED\n"); \
        printf("    Expected \"%s\" == \"%s\"\n", (left), (right)); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while (0)

#endif
