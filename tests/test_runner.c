#include <stdio.h>
#include "test.h"

// Simple test framework - global counters (not static, shared with test files)
int tests_run = 0;
int tests_passed = 0;
int tests_failed = 0;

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
