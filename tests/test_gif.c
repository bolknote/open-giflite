#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gif_lib.h>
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

// Two-frame GIF89a fixture with:
// - a NETSCAPE2.0 loop extension (application header + continuation block),
// - distinct GCE delay/disposal/transparency values for both frames,
// - a 4-color global table but LZW minimum code size 3 in frame 2,
// - transparent pixel index 4 in frame 2,
// - a comment extension after the final image.
//
// Frame 2 reproduces optimized GIFs that use a transparent index just beyond
// the physical color table. Rewriting it with minimum code size 2 turns pixel
// value 4 into the LZW clear code and corrupts the frame.
static const uint8_t animated_fixture[] = {
    'G', 'I', 'F', '8', '9', 'a',
    0x02, 0x00, 0x02, 0x00, 0x91, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0xff, 0x00, 0x00,
    0x00, 0xff, 0x00,
    0x00, 0x00, 0xff,

    0x21, 0xff, 0x0b,
    'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
    0x03, 0x01, 0x00, 0x00, 0x00,

    0x21, 0xf9, 0x04, 0x05, 0x05, 0x00, 0x03, 0x00,
    0x2c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00,
    0x02, 0x04, 0x04, 0x43, 0x71, 0x05, 0x00,

    0x21, 0xf9, 0x04, 0x09, 0x07, 0x00, 0x04, 0x00,
    0x2c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00,
    0x03, 0x05, 0x48, 0x48, 0x48, 0x48, 0x09, 0x00,

    0x21, 0xfe, 0x04, 't', 'a', 'i', 'l', 0x00,
    0x3b,
};

static bool write_fixture(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = fwrite(animated_fixture, 1, sizeof(animated_fixture), fp) ==
              sizeof(animated_fixture);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool find_netscape_loop_in_blocks(
    ExtensionBlock *blocks,
    int block_count,
    int *loop_count
) {
    static const uint8_t app_id[] = "NETSCAPE2.0";

    for (int i = 0; i < block_count; i++) {
        ExtensionBlock *block = &blocks[i];
        if (block->Function != APPLICATION_EXT_FUNC_CODE ||
            block->ByteCount != (int)(sizeof(app_id) - 1) ||
            memcmp(block->Bytes, app_id, sizeof(app_id) - 1) != 0) {
            continue;
        }

        for (int j = i + 1;
             j < block_count && blocks[j].Function == CONTINUE_EXT_FUNC_CODE;
             j++) {
            ExtensionBlock *payload = &blocks[j];
            if (payload->ByteCount >= 3 && payload->Bytes[0] == 0x01) {
                *loop_count = payload->Bytes[1] | (payload->Bytes[2] << 8);
                return true;
            }
        }
    }

    return false;
}

static bool find_netscape_loop(GifFileType *gif, int *loop_count) {
    for (int i = 0; i < gif->ImageCount; i++) {
        SavedImage *frame = &gif->SavedImages[i];
        if (find_netscape_loop_in_blocks(frame->ExtensionBlocks,
                                          frame->ExtensionBlockCount,
                                          loop_count)) {
            return true;
        }
    }

    return find_netscape_loop_in_blocks(gif->ExtensionBlocks,
                                         gif->ExtensionBlockCount,
                                         loop_count);
}

static bool has_trailing_comment(GifFileType *gif, const char *text) {
    size_t text_len = strlen(text);
    for (int i = 0; i < gif->ExtensionBlockCount; i++) {
        ExtensionBlock *block = &gif->ExtensionBlocks[i];
        if (block->Function == COMMENT_EXT_FUNC_CODE &&
            block->ByteCount == (int)text_len &&
            memcmp(block->Bytes, text, text_len) == 0) {
            return true;
        }
    }
    return false;
}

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

// Test: animated GIF extensions and all frame pixels survive a method-0 repack
TEST(animated_gif_roundtrip) {
    char input_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-animation-%ld-input.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-animation-%ld-output.gif", (long)getpid());

    remove(input_path);
    remove(output_path);

    bool fixture_ok = write_fixture(input_path);
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    opts.add_header = false;
    opts.reset_interval = 0;

    GifStats stats = {0};
    GifliteError compress_error = fixture_ok
        ? gif_compress(input_path, output_path, &opts, &stats)
        : GIFLITE_ERR_FILE_WRITE;

    int gif_error = 0;
    GifFileType *gif = compress_error == GIFLITE_OK
        ? DGifOpenFileName(output_path, &gif_error)
        : NULL;
    bool slurp_ok = gif && DGifSlurp(gif) == GIF_OK;

    int image_count = slurp_ok ? gif->ImageCount : 0;
    uint8_t expected_frame_0[] = {0, 1, 2, 3};
    uint8_t expected_frame_1[] = {4, 4, 4, 4};
    bool frame_0_ok = image_count == 2 && gif->SavedImages[0].RasterBits &&
        memcmp(gif->SavedImages[0].RasterBits,
               expected_frame_0, sizeof(expected_frame_0)) == 0;
    bool frame_1_ok = image_count == 2 && gif->SavedImages[1].RasterBits &&
        memcmp(gif->SavedImages[1].RasterBits,
               expected_frame_1, sizeof(expected_frame_1)) == 0;

    int loop_count = -1;
    bool loop_ok = slurp_ok && find_netscape_loop(gif, &loop_count);

    GraphicsControlBlock frame_0_gcb = {0};
    GraphicsControlBlock frame_1_gcb = {0};
    bool frame_0_gcb_ok = slurp_ok &&
        DGifSavedExtensionToGCB(gif, 0, &frame_0_gcb) == GIF_OK;
    bool frame_1_gcb_ok = slurp_ok &&
        DGifSavedExtensionToGCB(gif, 1, &frame_1_gcb) == GIF_OK;
    bool trailing_comment_ok = slurp_ok && has_trailing_comment(gif, "tail");

    if (gif) {
        DGifCloseFile(gif, &gif_error);
    }
    remove(input_path);
    remove(output_path);

    ASSERT(fixture_ok);
    ASSERT(compress_error == GIFLITE_OK);
    ASSERT(slurp_ok);
    ASSERT_EQ(stats.num_frames, 2);
    ASSERT(frame_0_ok);
    ASSERT(frame_1_ok);
    ASSERT(loop_ok);
    ASSERT_EQ(loop_count, 0);
    ASSERT(frame_0_gcb_ok);
    ASSERT_EQ(frame_0_gcb.DisposalMode, DISPOSE_DO_NOT);
    ASSERT_EQ(frame_0_gcb.DelayTime, 5);
    ASSERT_EQ(frame_0_gcb.TransparentColor, 3);
    ASSERT(frame_1_gcb_ok);
    ASSERT_EQ(frame_1_gcb.DisposalMode, DISPOSE_BACKGROUND);
    ASSERT_EQ(frame_1_gcb.DelayTime, 7);
    ASSERT_EQ(frame_1_gcb.TransparentColor, 4);
    ASSERT(trailing_comment_ok);
}

void run_gif_tests(void) {
    RUN_TEST(gif_default_options);
    RUN_TEST(error_strings);
    RUN_TEST(buffer_operations);
    RUN_TEST(buffer_growth);
    RUN_TEST(bitwriter_operations);
    RUN_TEST(bitreader_operations);
    RUN_TEST(gif_open_nonexistent);
    RUN_TEST(animated_gif_roundtrip);
}
