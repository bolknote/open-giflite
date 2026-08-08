#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lzw.h"
#include "utils.h"

// Test framework macros (shared with test_runner.c)
extern int tests_run;
extern int tests_passed;
extern int tests_failed;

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

// Test: Basic compression/decompression round-trip
TEST(lzw_roundtrip_simple) {
    uint8_t data[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    size_t data_size = sizeof(data);
    
    LzwOptions opts = lzw_default_options(8);  // 8-bit color depth
    
    LzwResult compressed = lzw_compress(data, data_size, &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(compressed.data != NULL);
    ASSERT(compressed.size > 0);
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT(decompressed.data != NULL);
    ASSERT_EQ(decompressed.size, data_size);
    
    ASSERT(memcmp(data, decompressed.data, data_size) == 0);
    
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: Round-trip with repetitive data (should compress well)
TEST(lzw_roundtrip_repetitive) {
    uint8_t data[1000];
    // Fill with repetitive pattern
    for (int i = 0; i < 1000; i++) {
        data[i] = (uint8_t)(i % 10);
    }
    
    LzwOptions opts = lzw_default_options(4);  // 4-bit (16 colors)
    
    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(compressed.size < sizeof(data));  // Should compress
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 4);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    ASSERT(memcmp(data, decompressed.data, sizeof(data)) == 0);
    
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: Different compression methods
TEST(lzw_methods) {
    uint8_t data[2000];
    for (int i = 0; i < 2000; i++) {
        data[i] = (uint8_t)((i * 7) % 256);
    }
    
    size_t sizes[4];
    
    for (int method = 0; method <= 3; method++) {
        LzwOptions opts = lzw_default_options(8);
        opts.method = method;
        
        LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
        ASSERT(compressed.error == GIFLITE_OK);
        sizes[method] = compressed.size;
        
        // Verify round-trip
        LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
        ASSERT(decompressed.error == GIFLITE_OK);
        ASSERT_EQ(decompressed.size, sizeof(data));
        ASSERT(memcmp(data, decompressed.data, sizeof(data)) == 0);
        
        lzw_result_free(&compressed);
        lzw_result_free(&decompressed);
    }
    
    // All methods should produce valid output
    // (sizes may vary, but all should work)
    for (int i = 0; i < 4; i++) {
        ASSERT(sizes[i] > 0);
    }
}

// Test: Edge case - single byte
TEST(lzw_single_byte) {
    uint8_t data[] = {42};
    
    LzwOptions opts = lzw_default_options(8);
    LzwResult compressed = lzw_compress(data, 1, &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, 1);
    ASSERT_EQ(decompressed.data[0], 42);
    
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: All same bytes
TEST(lzw_all_same) {
    uint8_t data[1000];
    memset(data, 0x55, sizeof(data));
    
    LzwOptions opts = lzw_default_options(8);
    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(compressed.size < 100);  // Should compress very well
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    ASSERT(memcmp(data, decompressed.data, sizeof(data)) == 0);
    
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: Minimum code size (2 bits = 4 colors)
TEST(lzw_min_code_size) {
    uint8_t data[] = {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3};
    
    LzwOptions opts = lzw_default_options(2);  // 2-bit (4 colors)
    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 2);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    ASSERT(memcmp(data, decompressed.data, sizeof(data)) == 0);
    
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: Compression stats
TEST(lzw_stats) {
    uint8_t data[5000];
    for (int i = 0; i < 5000; i++) {
        data[i] = (uint8_t)(i % 64);
    }
    
    LzwOptions opts = lzw_default_options(6);  // 6-bit (64 colors)
    LzwStats stats = {0};
    
    LzwResult compressed = lzw_compress_with_stats(data, sizeof(data), &opts, &stats);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT_EQ(stats.input_size, sizeof(data));
    ASSERT_EQ(stats.output_size, compressed.size);
    ASSERT(stats.compression_ratio > 1.0);  // Should compress
    ASSERT(stats.clear_code_count >= 1);    // At least initial clear
    
    lzw_result_free(&compressed);
}

// Test: Large data (to trigger table resets)
TEST(lzw_large_data) {
    size_t size = 100000;
    uint8_t *data = malloc(size);
    ASSERT(data != NULL);
    
    // Fill with pseudo-random data
    for (size_t i = 0; i < size; i++) {
        data[i] = (uint8_t)((i * 17 + i / 256) % 256);
    }
    
    LzwOptions opts = lzw_default_options(8);
    LzwStats stats = {0};
    
    LzwResult compressed = lzw_compress_with_stats(data, size, &opts, &stats);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(stats.clear_code_count > 1);  // Should have multiple clears
    
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, size);
    ASSERT(memcmp(data, decompressed.data, size) == 0);
    
    free(data);
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

void run_lzw_tests(void) {
    RUN_TEST(lzw_roundtrip_simple);
    RUN_TEST(lzw_roundtrip_repetitive);
    RUN_TEST(lzw_methods);
    RUN_TEST(lzw_single_byte);
    RUN_TEST(lzw_all_same);
    RUN_TEST(lzw_min_code_size);
    RUN_TEST(lzw_stats);
    RUN_TEST(lzw_large_data);
}
