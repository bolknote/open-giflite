#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Simple test framework - global counters (not static, shared with test files)
int tests_run = 0;
int tests_passed = 0;
int tests_failed = 0;

#define TEST(name) void test_##name(void)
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
} while(0)

#define ASSERT(condition) do { \
    if (!(condition)) { \
        printf("FAILED\n"); \
        printf("    Assertion failed: %s\n", #condition); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while(0)

#define ASSERT_EQ(a, b) do { \
    if ((a) != (b)) { \
        printf("FAILED\n"); \
        printf("    Expected %s == %s\n", #a, #b); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while(0)

#define ASSERT_STR_EQ(a, b) do { \
    if (strcmp((a), (b)) != 0) { \
        printf("FAILED\n"); \
        printf("    Expected \"%s\" == \"%s\"\n", (a), (b)); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while(0)

// Forward declarations
void run_lzw_tests(void);
void run_gif_tests(void);

int main(void) {
    printf("GIFLITE Test Suite\n");
    printf("==================\n\n");
    
    printf("LZW Tests:\n");
    run_lzw_tests();
    
    printf("\nGIF Tests:\n");
    run_gif_tests();
    
    printf("\n==================\n");
    printf("Results: %d/%d tests passed", tests_passed, tests_run);
    if (tests_failed > 0) {
        printf(" (%d failed)", tests_failed);
    }
    printf("\n");
    
    return tests_failed > 0 ? 1 : 0;
}
