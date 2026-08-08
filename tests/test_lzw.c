#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lzw.h"
#include "utils.h"
#include "test.h"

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
        opts.method = (LzwMethod)method;
        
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

// Test: method 0 remains lossless even if a caller leaves a similarity table set
TEST(lzw_method0_ignores_similarity) {
    static const uint8_t data[] = {0, 1, 0, 3};
    uint8_t *table = calloc(4, 257);
    ASSERT(table != NULL);
    table[3 * 257] = 1;
    table[3 * 257 + 1] = 1;

    LzwSimilarityTable similarity = {
        .table = table,
        .num_colors = 4,
    };
    LzwOptions opts = lzw_default_options(2);
    opts.method = LZW_METHOD_0;
    opts.similarity = &similarity;

    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 2);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    ASSERT(memcmp(decompressed.data, data, sizeof(data)) == 0);

    free(table);
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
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

    opts.reset_interval = 0;
    LzwStats immediate_stats = {0};
    LzwResult immediate = lzw_compress_with_stats(data, size, &opts, &immediate_stats);
    ASSERT(immediate.error == GIFLITE_OK);
    ASSERT(immediate_stats.clear_code_count > 1);
    LzwResult immediate_decompressed =
        lzw_decompress(immediate.data, immediate.size, 8);
    ASSERT(immediate_decompressed.error == GIFLITE_OK);
    ASSERT_EQ(immediate_decompressed.size, size);
    ASSERT(memcmp(data, immediate_decompressed.data, size) == 0);

    free(data);
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
    lzw_result_free(&immediate);
    lzw_result_free(&immediate_decompressed);
}

// Test: method 4 is lossless at quality 100 and produces a valid stream
TEST(lzw_method4_quality_100) {
    uint8_t data[1024];
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i % 4);

    LzwColor palette[4] = {
        {0, 0, 0}, {32, 32, 32}, {128, 128, 128}, {255, 255, 255}
    };
    LzwLossyOptions lossy = {
        .quality = 100,
        .palette = palette,
        .palette_size = 4,
        .transparent_index = -1,
    };
    LzwOptions opts = lzw_default_options(2);
    opts.method = LZW_METHOD_4;
    opts.lossy = &lossy;

    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);

    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 2);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    ASSERT(memcmp(decompressed.data, data, sizeof(data)) == 0);

    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: quality 100 also survives dictionary growth and reset boundaries
TEST(lzw_method4_quality_100_large) {
    const size_t size = 100000;
    uint8_t *data = malloc(size);
    ASSERT(data != NULL);
    LzwColor palette[256];
    for (int i = 0; i < 256; i++) {
        palette[i] = (LzwColor){(uint8_t)i, (uint8_t)(i * 17), (uint8_t)(i * 31)};
    }
    for (size_t i = 0; i < size; i++) {
        data[i] = (uint8_t)((i * 17 + i / 256) % 256);
    }

    LzwLossyOptions lossy = {
        .quality = 100,
        .palette = palette,
        .palette_size = 256,
        .transparent_index = -1,
    };
    LzwOptions opts = lzw_default_options(8);
    opts.method = LZW_METHOD_4;
    opts.lossy = &lossy;
    LzwStats stats = {0};

    LzwResult compressed = lzw_compress_with_stats(data, size, &opts, &stats);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(stats.clear_code_count > 1);
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 8);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, size);
    ASSERT(memcmp(decompressed.data, data, size) == 0);

    free(data);
    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: lossy mode may merge colors but must preserve the transparency mask
TEST(lzw_method4_preserves_transparency) {
    static const uint8_t data[] = {
        0, 1, 0, 3, 0, 2, 0, 3, 0, 1, 0, 3, 0, 2, 0, 3
    };
    LzwColor palette[4] = {
        {0, 0, 0}, {255, 0, 0}, {250, 0, 0}, {252, 0, 0}
    };
    LzwLossyOptions lossy = {
        .quality = 0,
        .palette = palette,
        .palette_size = 4,
        .transparent_index = 3,
    };
    LzwOptions opts = lzw_default_options(2);
    opts.method = LZW_METHOD_4;
    opts.lossy = &lossy;

    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    LzwResult decompressed = lzw_decompress(compressed.data, compressed.size, 2);
    ASSERT(decompressed.error == GIFLITE_OK);
    ASSERT_EQ(decompressed.size, sizeof(data));
    for (size_t i = 0; i < sizeof(data); i++) {
        ASSERT((data[i] == 3) == (decompressed.data[i] == 3));
    }

    lzw_result_free(&compressed);
    lzw_result_free(&decompressed);
}

// Test: invalid options, symbols, and truncated streams fail closed
TEST(lzw_rejects_invalid_input) {
    uint8_t data[] = {0, 1, 2, 3, 0, 1, 2, 3};
    LzwOptions opts = lzw_default_options(2);

    LzwResult null_options = lzw_compress(data, sizeof(data), NULL);
    ASSERT(null_options.error == GIFLITE_ERR_LZW_ENCODE);

    LzwStats stale_stats = {1, 2, 3, 4.0};
    LzwResult invalid_with_stats =
        lzw_compress_with_stats(data, sizeof(data), NULL, &stale_stats);
    ASSERT(invalid_with_stats.error == GIFLITE_ERR_LZW_ENCODE);
    ASSERT_EQ(stale_stats.input_size, 0);
    ASSERT_EQ(stale_stats.output_size, 0);
    ASSERT_EQ(stale_stats.clear_code_count, 0);
    ASSERT(stale_stats.compression_ratio == 0.0);

    uint8_t invalid_symbol[] = {4};
    LzwResult bad_symbol = lzw_compress(invalid_symbol, sizeof(invalid_symbol), &opts);
    ASSERT(bad_symbol.error == GIFLITE_ERR_LZW_ENCODE);

    LzwResult compressed = lzw_compress(data, sizeof(data), &opts);
    ASSERT(compressed.error == GIFLITE_OK);
    ASSERT(compressed.size > 1);

    LzwResult truncated = lzw_decompress(compressed.data, compressed.size - 1, 2);
    ASSERT(truncated.error == GIFLITE_ERR_LZW_DECODE);

    uint8_t no_initial_clear[] = {0x28}; // literal 0, then end code 5
    LzwResult no_clear = lzw_decompress(no_initial_clear, sizeof(no_initial_clear), 2);
    ASSERT(no_clear.error == GIFLITE_ERR_LZW_DECODE);

    uint8_t no_end_code[] = {0x04}; // clear code only, followed by padding
    LzwResult no_end = lzw_decompress(no_end_code, sizeof(no_end_code), 2);
    ASSERT(no_end.error == GIFLITE_ERR_LZW_DECODE);

    LzwResult bad_code_size = lzw_decompress(compressed.data, compressed.size, 1);
    ASSERT(bad_code_size.error == GIFLITE_ERR_LZW_DECODE);

    lzw_result_free(&compressed);
    lzw_result_free(&truncated);
    lzw_result_free(&no_clear);
    lzw_result_free(&no_end);
    lzw_result_free(&bad_code_size);
}

void run_lzw_tests(void) {
    RUN_TEST(lzw_roundtrip_simple);
    RUN_TEST(lzw_roundtrip_repetitive);
    RUN_TEST(lzw_methods);
    RUN_TEST(lzw_method0_ignores_similarity);
    RUN_TEST(lzw_single_byte);
    RUN_TEST(lzw_all_same);
    RUN_TEST(lzw_min_code_size);
    RUN_TEST(lzw_stats);
    RUN_TEST(lzw_large_data);
    RUN_TEST(lzw_method4_quality_100);
    RUN_TEST(lzw_method4_quality_100_large);
    RUN_TEST(lzw_method4_preserves_transparency);
    RUN_TEST(lzw_rejects_invalid_input);
}
