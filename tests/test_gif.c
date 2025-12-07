#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gif_process.h"
#include "utils.h"

// Test framework macros
extern int tests_run;
extern int tests_passed;
extern int tests_failed;

#define TEST(name) void test_##name(void)
#define RUN_TEST(name) do { \
    printf("  Running %s... ", #name); \
    fflush(stdout); \
    tests_run++; \
    test_##name(); \
    tests_passed++; \
    printf("PASSED\n"); \
} while(0)

#define ASSERT(condition) do { \
    if (!(condition)) { \
        printf("FAILED\n"); \
        printf("    Assertion failed: %s\n", #condition); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        tests_passed--; \
        return; \
    } \
} while(0)

#define ASSERT_EQ(a, b) do { \
    if ((a) != (b)) { \
        printf("FAILED\n"); \
        printf("    Expected %s == %s\n", #a, #b); \
        printf("    at %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        tests_passed--; \
        return; \
    } \
} while(0)

// Test: Default options
TEST(gif_default_options) {
    GifCompressOptions opts = gif_default_options();
    ASSERT(opts.verbose == false);
    ASSERT(opts.method == LZW_METHOD_1);
    ASSERT(opts.preserve_metadata == true);
}

// Test: Error strings
TEST(error_strings) {
    ASSERT(giflite_error_string(GIFLITE_OK) != NULL);
    ASSERT(giflite_error_string(GIFLITE_ERR_MEMORY) != NULL);
    ASSERT(giflite_error_string(GIFLITE_ERR_FILE_OPEN) != NULL);
    ASSERT(giflite_error_string(GIFLITE_ERR_INVALID_GIF) != NULL);
    ASSERT(giflite_error_string(GIFLITE_ERR_LZW_DECODE) != NULL);
}

// Test: Buffer operations
TEST(buffer_operations) {
    Buffer *buf = buffer_create(16);
    ASSERT(buf != NULL);
    ASSERT(buf->size == 0);
    ASSERT(buf->capacity >= 16);
    
    uint8_t data[] = {1, 2, 3, 4, 5};
    ASSERT(buffer_append(buf, data, 5));
    ASSERT_EQ(buf->size, 5);
    
    ASSERT(buffer_append_byte(buf, 6));
    ASSERT_EQ(buf->size, 6);
    
    // Verify data
    ASSERT(buf->data[0] == 1);
    ASSERT(buf->data[5] == 6);
    
    buffer_clear(buf);
    ASSERT_EQ(buf->size, 0);
    
    buffer_free(buf);
}

// Test: Buffer growth
TEST(buffer_growth) {
    Buffer *buf = buffer_create(4);
    ASSERT(buf != NULL);
    
    // Append more than initial capacity
    for (int i = 0; i < 100; i++) {
        ASSERT(buffer_append_byte(buf, (uint8_t)i));
    }
    
    ASSERT_EQ(buf->size, 100);
    ASSERT(buf->capacity >= 100);
    
    // Verify data integrity
    for (int i = 0; i < 100; i++) {
        ASSERT(buf->data[i] == (uint8_t)i);
    }
    
    buffer_free(buf);
}

// Test: BitWriter operations
TEST(bitwriter_operations) {
    BitWriter *bw = bitwriter_create();
    ASSERT(bw != NULL);
    
    // Write some bits
    ASSERT(bitwriter_write_bits(bw, 5, 3));   // 0b101
    ASSERT(bitwriter_write_bits(bw, 12, 4));  // 0b1100
    ASSERT(bitwriter_write_bits(bw, 1, 1));   // 0b1
    
    ASSERT(bitwriter_flush(bw));
    
    Buffer *buf = bitwriter_get_buffer(bw);
    ASSERT(buf != NULL);
    ASSERT(buf->size > 0);
    
    // Packed LSB-first: 101 + 1100 + 1 = 1_1100_101 = 0xE5
    ASSERT(buf->data[0] == 0xE5);
    
    bitwriter_free(bw);
}

// Test: BitReader operations
TEST(bitreader_operations) {
    uint8_t data[] = {0xE5};  // 11100101 in binary
    
    BitReader *br = bitreader_create(data, sizeof(data));
    ASSERT(br != NULL);
    
    // Read LSB-first
    int v1 = bitreader_read_bits(br, 3);  // Should be 101 = 5
    ASSERT_EQ(v1, 5);
    
    int v2 = bitreader_read_bits(br, 4);  // Should be 1100 = 12
    ASSERT_EQ(v2, 12);
    
    int v3 = bitreader_read_bits(br, 1);  // Should be 1
    ASSERT_EQ(v3, 1);
    
    bitreader_free(br);
}

// Test: Open non-existent file
TEST(gif_open_nonexistent) {
    GifStats stats = {0};
    GifliteError err = gif_info("/nonexistent/path/image.gif", &stats);
    ASSERT(err == GIFLITE_ERR_FILE_OPEN);
}

void run_gif_tests(void) {
    RUN_TEST(gif_default_options);
    RUN_TEST(error_strings);
    RUN_TEST(buffer_operations);
    RUN_TEST(buffer_growth);
    RUN_TEST(bitwriter_operations);
    RUN_TEST(bitreader_operations);
    RUN_TEST(gif_open_nonexistent);
}

