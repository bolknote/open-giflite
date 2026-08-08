#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <glob.h>
#include <sys/stat.h>
#include <gif_lib.h>
#include "gif_process.h"
#include "utils.h"
#include "test.h"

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
    0x02, 0x00, 0x02, 0x00, 0x99, 0x00, 0x31,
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

// Minimal one-pixel GIF87a with no extensions.
static const uint8_t static_fixture[] = {
    'G', 'I', 'F', '8', '7', 'a',
    0x01, 0x00, 0x01, 0x00, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
    0x2c, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
    0x02, 0x02, 0x44, 0x01, 0x00,
    0x3b,
};

// One-pixel GIF87a with an interlaced, sorted local color table and no global
// table. This exercises descriptor flags that optimized animations often use.
static const uint8_t local_table_fixture[] = {
    'G', 'I', 'F', '8', '7', 'a',
    0x01, 0x00, 0x01, 0x00, 0x30, 0x00, 0x00,
    0x2c, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xe0,
    0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
    0x02, 0x02, 0x44, 0x01, 0x00,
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

static bool write_transparency_fixture(const char *path) {
    static const uint8_t prefix[] = {
        'G', 'I', 'F', '8', '9', 'a',
        0x02, 0x00, 0x02, 0x00, 0x91, 0x00, 0x00,
        0x00, 0x00, 0x00,
        0xff, 0x00, 0x00,
        0x00, 0xff, 0x00,
        0xfa, 0x00, 0x00, // transparent index 3 is close to visible red
        0x21, 0xf9, 0x04, 0x01, 0x00, 0x00, 0x03, 0x00,
        0x2c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00,
        0x02,
    };
    static const uint8_t pixels[] = {0, 1, 0, 3};

    LzwOptions options = lzw_default_options(2);
    options.method = LZW_METHOD_0;
    LzwResult compressed = lzw_compress(pixels, sizeof(pixels), &options);
    if (compressed.error != GIFLITE_OK || compressed.size > 255) {
        lzw_result_free(&compressed);
        return false;
    }

    FILE *fp = fopen(path, "wb");
    uint8_t block_size = (uint8_t)compressed.size;
    static const uint8_t suffix[] = {0x00, 0x3b};
    bool ok = fp &&
        fwrite(prefix, 1, sizeof(prefix), fp) == sizeof(prefix) &&
        fwrite(&block_size, 1, 1, fp) == 1 &&
        fwrite(compressed.data, 1, compressed.size, fp) == compressed.size &&
        fwrite(suffix, 1, sizeof(suffix), fp) == sizeof(suffix);
    if (fp && fclose(fp) != 0) ok = false;
    lzw_result_free(&compressed);
    return ok;
}

static bool write_bytes(const char *path, const uint8_t *data, size_t size) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = fwrite(data, 1, size, fp) == size;
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool append_zero_bytes(const char *path, size_t size) {
    FILE *fp = fopen(path, "ab");
    if (!fp) return false;
    uint8_t zeros[1024] = {0};
    bool ok = true;
    while (size > 0) {
        size_t chunk = size > sizeof(zeros) ? sizeof(zeros) : size;
        if (fwrite(zeros, 1, chunk, fp) != chunk) {
            ok = false;
            break;
        }
        size -= chunk;
    }
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static uint8_t *read_bytes(const char *path, size_t *size_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp || fseek(fp, 0, SEEK_END) != 0) {
        if (fp) fclose(fp);
        return NULL;
    }
    long length = ftell(fp);
    if (length < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *data = malloc((size_t)length > 0 ? (size_t)length : 1);
    if (!data) {
        fclose(fp);
        return NULL;
    }
    bool ok = fread(data, 1, (size_t)length, fp) == (size_t)length &&
              !ferror(fp);
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        free(data);
        return NULL;
    }
    *size_out = (size_t)length;
    return data;
}

static const uint8_t *find_giflite_extension(const uint8_t *data, size_t size) {
    static const uint8_t prefix[] = {
        0x21, 0xff, 0x0b, 'G', 'I', 'F', 'L', 'I', 'T', 'E'
    };
    for (size_t i = 0; i + 22 <= size; i++) {
        if (memcmp(data + i, prefix, sizeof(prefix)) == 0) return data + i;
    }
    return NULL;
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
    ASSERT_EQ(opts.quality, 100);
    ASSERT(opts.preserve_metadata == true);
    ASSERT_EQ(opts.reset_interval, 1);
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
    opts.add_header = true;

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

    size_t output_byte_count = 0;
    uint8_t *output_bytes = read_bytes(output_path, &output_byte_count);
    bool descriptor_metadata_ok = output_bytes && output_byte_count >= 13 &&
        output_bytes[10] == 0x99 && output_bytes[12] == 0x31;

    if (gif) {
        DGifCloseFile(gif, &gif_error);
    }
    free(output_bytes);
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
    ASSERT(descriptor_metadata_ok);
}

// Test: local palette sort/interlace flags survive manual serialization
TEST(gif_local_table_flags) {
    char input_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-local-%ld-input.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-local-%ld-output.gif", (long)getpid());
    remove(input_path);
    remove(output_path);

    bool fixture_ok = write_bytes(input_path, local_table_fixture,
                                  sizeof(local_table_fixture));
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    GifStats stats = {0};
    GifliteError error = fixture_ok
        ? gif_compress(input_path, output_path, &opts, &stats)
        : GIFLITE_ERR_FILE_WRITE;

    size_t output_size = 0;
    uint8_t *output = error == GIFLITE_OK
        ? read_bytes(output_path, &output_size)
        : NULL;
    bool packed_ok = output && output_size > 22 &&
        output[10] == 0x30 && output[22] == 0xe0;

    int gif_error = 0;
    GifFileType *gif = error == GIFLITE_OK
        ? DGifOpenFileName(output_path, &gif_error)
        : NULL;
    bool valid = gif && DGifSlurp(gif) == GIF_OK && gif->ImageCount == 1;
    bool flags_ok = valid && gif->SavedImages[0].ImageDesc.Interlace &&
        gif->SavedImages[0].ImageDesc.ColorMap;
    if (gif) DGifCloseFile(gif, &gif_error);

    free(output);
    remove(input_path);
    remove(output_path);

    ASSERT(fixture_ok);
    ASSERT(error == GIFLITE_OK);
    ASSERT(packed_ok);
    ASSERT(valid);
    ASSERT(flags_ok);
    ASSERT_EQ(stats.color_depth, 1);
}

// Test: palette similarity must never turn transparent pixels into visible ones
TEST(gif_similarity_preserves_transparency) {
    char input_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-transparent-%ld-input.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-transparent-%ld-output.gif", (long)getpid());
    remove(input_path);
    remove(output_path);

    bool fixture_ok = write_transparency_fixture(input_path);
    GifCompressOptions opts = gif_default_options();
    opts.add_header = false;
    GifliteError error = fixture_ok
        ? gif_compress(input_path, output_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;

    int gif_error = 0;
    GifFileType *gif = error == GIFLITE_OK
        ? DGifOpenFileName(output_path, &gif_error)
        : NULL;
    bool valid = gif && DGifSlurp(gif) == GIF_OK && gif->ImageCount == 1;
    static const uint8_t expected[] = {0, 1, 0, 3};
    bool pixels_ok = valid && gif->SavedImages[0].RasterBits &&
        memcmp(gif->SavedImages[0].RasterBits, expected, sizeof(expected)) == 0;
    GraphicsControlBlock control = {0};
    bool transparency_ok = valid &&
        DGifSavedExtensionToGCB(gif, 0, &control) == GIF_OK &&
        control.TransparentColor == 3;
    if (gif) DGifCloseFile(gif, &gif_error);

    remove(input_path);
    remove(output_path);

    ASSERT(fixture_ok);
    ASSERT(error == GIFLITE_OK);
    ASSERT(valid);
    ASSERT(pixels_ok);
    ASSERT(transparency_ok);
}

// Test: the Application Extension is recognized, removed, and restores GIF87a
TEST(giflite_header_filter) {
    char input_path[160];
    char header_path[160];
    char filtered_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-header-%ld-input.gif", (long)getpid());
    snprintf(header_path, sizeof(header_path),
             "/tmp/giflite-header-%ld-output.gif", (long)getpid());
    snprintf(filtered_path, sizeof(filtered_path),
             "/tmp/giflite-header-%ld-filtered.gif", (long)getpid());
    remove(input_path);
    remove(header_path);
    remove(filtered_path);

    const size_t padding_size = 70 * 1024;
    bool fixture_ok = write_bytes(input_path, static_fixture, sizeof(static_fixture)) &&
                      append_zero_bytes(input_path, padding_size);
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    opts.add_header = true;
    GifliteError compress_error = fixture_ok
        ? gif_compress(input_path, header_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;

    size_t header_size = 0;
    uint8_t *header_bytes = compress_error == GIFLITE_OK
        ? read_bytes(header_path, &header_size)
        : NULL;
    const uint8_t *extension = header_bytes
        ? find_giflite_extension(header_bytes, header_size)
        : NULL;
    bool extension_found = extension != NULL;
    bool auth_ok = extension && memcmp(extension + 11, "87a", 3) == 0;
    uint32_t recorded_size = extension
        ? (uint32_t)extension[17] |
          ((uint32_t)extension[18] << 8) |
          ((uint32_t)extension[19] << 16) |
          ((uint32_t)extension[20] << 24)
        : 0;

    GifliteError filter_error = extension
        ? gif_filter_header(header_path, filtered_path)
        : GIFLITE_ERR_INVALID_GIF;
    size_t filtered_size = 0;
    uint8_t *filtered_bytes = filter_error == GIFLITE_OK
        ? read_bytes(filtered_path, &filtered_size)
        : NULL;
    bool version_ok = filtered_bytes && filtered_size >= 6 &&
        memcmp(filtered_bytes, "GIF87a", 6) == 0;
    bool marker_removed = filtered_bytes &&
        find_giflite_extension(filtered_bytes, filtered_size) == NULL;

    int gif_error = 0;
    GifFileType *gif = filter_error == GIFLITE_OK
        ? DGifOpenFileName(filtered_path, &gif_error)
        : NULL;
    bool valid = gif && DGifSlurp(gif) == GIF_OK && gif->ImageCount == 1;
    if (gif) DGifCloseFile(gif, &gif_error);

    free(filtered_bytes);
    free(header_bytes);
    remove(input_path);
    remove(header_path);
    remove(filtered_path);

    ASSERT(fixture_ok);
    ASSERT(compress_error == GIFLITE_OK);
    ASSERT(extension_found);
    ASSERT(auth_ok);
    ASSERT_EQ(recorded_size, sizeof(static_fixture) + padding_size);
    ASSERT(filter_error == GIFLITE_OK);
    ASSERT(version_ok);
    ASSERT(marker_removed);
    ASSERT(valid);
}

// Test: the legacy comment marker is recognized even across GIF sub-blocks
TEST(giflite_legacy_split_comment) {
    static const uint8_t legacy_extension[] = {
        0x21, 0xfe, 0x03, 'G', 'I', 'F', 0x04, 'L', 'I', 'T', 'E', 0x00
    };
    enum { image_offset = 19 };
    uint8_t marked[sizeof(static_fixture) + sizeof(legacy_extension)];
    memcpy(marked, static_fixture, image_offset);
    memcpy(marked, "GIF89a", 6);
    memcpy(marked + image_offset, legacy_extension, sizeof(legacy_extension));
    memcpy(marked + image_offset + sizeof(legacy_extension),
           static_fixture + image_offset, sizeof(static_fixture) - image_offset);

    char input_path[160];
    char compressed_path[160];
    char filtered_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-legacy-%ld-input.gif", (long)getpid());
    snprintf(compressed_path, sizeof(compressed_path),
             "/tmp/giflite-legacy-%ld-compressed.gif", (long)getpid());
    snprintf(filtered_path, sizeof(filtered_path),
             "/tmp/giflite-legacy-%ld-filtered.gif", (long)getpid());
    remove(input_path);
    remove(compressed_path);
    remove(filtered_path);

    bool fixture_ok = write_bytes(input_path, marked, sizeof(marked));
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    GifliteError compress_error = fixture_ok
        ? gif_compress(input_path, compressed_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;
    GifliteError filter_error = fixture_ok
        ? gif_filter_header(input_path, filtered_path)
        : GIFLITE_ERR_FILE_WRITE;
    size_t filtered_size = 0;
    uint8_t *filtered = filter_error == GIFLITE_OK
        ? read_bytes(filtered_path, &filtered_size)
        : NULL;
    bool restored = filtered && filtered_size == sizeof(static_fixture) &&
        memcmp(filtered, static_fixture, sizeof(static_fixture)) == 0;
    struct stat unexpected_output;
    bool compression_output_absent = stat(compressed_path, &unexpected_output) != 0;

    free(filtered);
    remove(input_path);
    remove(compressed_path);
    remove(filtered_path);

    ASSERT(fixture_ok);
    ASSERT(compress_error == GIFLITE_SKIPPED);
    ASSERT(compression_output_absent);
    ASSERT(filter_error == GIFLITE_OK);
    ASSERT(restored);
}

// Test: malformed filter input cannot damage an existing destination
TEST(gif_filter_rejects_truncated_input) {
    static const uint8_t truncated[] = {
        'G', 'I', 'F', '8', '9', 'a',
        0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x21, 0xff, 0x0b, 'G'
    };
    static const uint8_t sentinel[] = {'K', 'E', 'E', 'P'};
    char input_path[160];
    char output_path[160];
    char temp_pattern[180];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-truncated-%ld.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-preserved-%ld.gif", (long)getpid());
    snprintf(temp_pattern, sizeof(temp_pattern), "%s.tmp.*", output_path);
    remove(input_path);
    remove(output_path);

    bool input_ok = write_bytes(input_path, truncated, sizeof(truncated));
    bool output_ok = write_bytes(output_path, sentinel, sizeof(sentinel));
    GifliteError error = input_ok && output_ok
        ? gif_filter_header(input_path, output_path)
        : GIFLITE_ERR_FILE_WRITE;

    size_t result_size = 0;
    uint8_t *result = read_bytes(output_path, &result_size);
    bool preserved = result && result_size == sizeof(sentinel) &&
        memcmp(result, sentinel, sizeof(sentinel)) == 0;
    glob_t leftovers;
    int glob_result = glob(temp_pattern, 0, NULL, &leftovers);
    if (glob_result == 0) globfree(&leftovers);

    free(result);
    remove(input_path);
    remove(output_path);

    ASSERT(input_ok);
    ASSERT(output_ok);
    ASSERT(error == GIFLITE_ERR_INVALID_GIF);
    ASSERT(preserved);
    ASSERT(glob_result == GLOB_NOMATCH);
}

// Test: a failed atomic rename leaves no partial output behind
TEST(gif_atomic_commit_failure) {
    char input_path[160];
    char target_directory[160];
    char temp_pattern[180];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-atomic-%ld.gif", (long)getpid());
    snprintf(target_directory, sizeof(target_directory),
             "/tmp/giflite-atomic-%ld-target", (long)getpid());
    snprintf(temp_pattern, sizeof(temp_pattern), "%s.tmp.*", target_directory);
    remove(input_path);
    rmdir(target_directory);

    bool fixture_ok = write_bytes(input_path, static_fixture, sizeof(static_fixture));
    bool directory_ok = mkdir(target_directory, 0700) == 0;
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    GifliteError error = fixture_ok && directory_ok
        ? gif_compress(input_path, target_directory, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;

    struct stat target_stat;
    bool directory_preserved = stat(target_directory, &target_stat) == 0 &&
                               S_ISDIR(target_stat.st_mode);
    glob_t leftovers;
    int glob_result = glob(temp_pattern, 0, NULL, &leftovers);
    if (glob_result == 0) globfree(&leftovers);

    remove(input_path);
    rmdir(target_directory);

    ASSERT(fixture_ok);
    ASSERT(directory_ok);
    ASSERT(error == GIFLITE_ERR_FILE_WRITE);
    ASSERT(directory_preserved);
    ASSERT(glob_result == GLOB_NOMATCH);
}

// Test: dropping comment metadata keeps animation control and loop behavior
TEST(gif_drop_comment_metadata) {
    char input_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-metadata-%ld-input.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-metadata-%ld-output.gif", (long)getpid());
    remove(input_path);
    remove(output_path);

    bool fixture_ok = write_fixture(input_path);
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    opts.preserve_metadata = false;
    GifliteError error = fixture_ok
        ? gif_compress(input_path, output_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;

    int gif_error = 0;
    GifFileType *gif = error == GIFLITE_OK
        ? DGifOpenFileName(output_path, &gif_error)
        : NULL;
    bool valid = gif && DGifSlurp(gif) == GIF_OK;
    int loop_count = -1;
    bool loop_ok = valid && find_netscape_loop(gif, &loop_count);
    GraphicsControlBlock control = {0};
    bool control_ok = valid && DGifSavedExtensionToGCB(gif, 0, &control) == GIF_OK;
    bool comment_removed = valid && !has_trailing_comment(gif, "tail");
    if (gif) DGifCloseFile(gif, &gif_error);

    remove(input_path);
    remove(output_path);

    ASSERT(fixture_ok);
    ASSERT(error == GIFLITE_OK);
    ASSERT(valid);
    ASSERT(loop_ok);
    ASSERT_EQ(loop_count, 0);
    ASSERT(control_ok);
    ASSERT_EQ(control.DelayTime, 5);
    ASSERT(comment_removed);
}

// Test: every truncated prefix of a valid marked GIF is rejected safely
TEST(gif_filter_rejects_all_truncations) {
    static const uint8_t sentinel[] = {'S', 'A', 'F', 'E'};
    char input_path[160];
    char marked_path[160];
    char truncated_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-prefix-%ld-input.gif", (long)getpid());
    snprintf(marked_path, sizeof(marked_path),
             "/tmp/giflite-prefix-%ld-marked.gif", (long)getpid());
    snprintf(truncated_path, sizeof(truncated_path),
             "/tmp/giflite-prefix-%ld-truncated.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-prefix-%ld-output.gif", (long)getpid());
    remove(input_path);
    remove(marked_path);
    remove(truncated_path);
    remove(output_path);

    bool setup_ok = write_bytes(input_path, static_fixture, sizeof(static_fixture));
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_0;
    opts.add_header = true;
    GifliteError compress_error = setup_ok
        ? gif_compress(input_path, marked_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;
    size_t marked_size = 0;
    uint8_t *marked = compress_error == GIFLITE_OK
        ? read_bytes(marked_path, &marked_size)
        : NULL;

    bool all_rejected = marked != NULL;
    for (size_t prefix = 0; all_rejected && prefix < marked_size; prefix++) {
        if (!write_bytes(truncated_path, marked, prefix) ||
            !write_bytes(output_path, sentinel, sizeof(sentinel)) ||
            gif_filter_header(truncated_path, output_path) != GIFLITE_ERR_INVALID_GIF) {
            all_rejected = false;
            break;
        }
        size_t result_size = 0;
        uint8_t *result = read_bytes(output_path, &result_size);
        bool preserved = result && result_size == sizeof(sentinel) &&
                         memcmp(result, sentinel, sizeof(sentinel)) == 0;
        free(result);
        if (!preserved) all_rejected = false;
    }

    GifliteError complete_error = marked
        ? gif_filter_header(marked_path, output_path)
        : GIFLITE_ERR_INVALID_GIF;
    free(marked);
    remove(input_path);
    remove(marked_path);
    remove(truncated_path);
    remove(output_path);

    ASSERT(setup_ok);
    ASSERT(compress_error == GIFLITE_OK);
    ASSERT(all_rejected);
    ASSERT(complete_error == GIFLITE_OK);
}

// Test: method 4 at quality 100 preserves animated pixels and transparency
TEST(gif_method4_quality_100) {
    char input_path[160];
    char output_path[160];
    snprintf(input_path, sizeof(input_path),
             "/tmp/giflite-method4-%ld-input.gif", (long)getpid());
    snprintf(output_path, sizeof(output_path),
             "/tmp/giflite-method4-%ld-output.gif", (long)getpid());
    remove(input_path);
    remove(output_path);

    bool fixture_ok = write_fixture(input_path);
    GifCompressOptions opts = gif_default_options();
    opts.method = LZW_METHOD_4;
    opts.quality = 100;
    GifliteError error = fixture_ok
        ? gif_compress(input_path, output_path, &opts, NULL)
        : GIFLITE_ERR_FILE_WRITE;

    int gif_error = 0;
    GifFileType *gif = error == GIFLITE_OK
        ? DGifOpenFileName(output_path, &gif_error)
        : NULL;
    bool valid = gif && DGifSlurp(gif) == GIF_OK && gif->ImageCount == 2;
    uint8_t expected_frame_0[] = {0, 1, 2, 3};
    uint8_t expected_frame_1[] = {4, 4, 4, 4};
    bool pixels_ok = valid &&
        memcmp(gif->SavedImages[0].RasterBits,
               expected_frame_0, sizeof(expected_frame_0)) == 0 &&
        memcmp(gif->SavedImages[1].RasterBits,
               expected_frame_1, sizeof(expected_frame_1)) == 0;
    GraphicsControlBlock control = {0};
    bool transparency_ok = valid &&
        DGifSavedExtensionToGCB(gif, 1, &control) == GIF_OK &&
        control.TransparentColor == 4;
    if (gif) DGifCloseFile(gif, &gif_error);

    remove(input_path);
    remove(output_path);

    ASSERT(fixture_ok);
    ASSERT(error == GIFLITE_OK);
    ASSERT(valid);
    ASSERT(pixels_ok);
    ASSERT(transparency_ok);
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
    RUN_TEST(gif_local_table_flags);
    RUN_TEST(gif_similarity_preserves_transparency);
    RUN_TEST(giflite_header_filter);
    RUN_TEST(giflite_legacy_split_comment);
    RUN_TEST(gif_filter_rejects_truncated_input);
    RUN_TEST(gif_atomic_commit_failure);
    RUN_TEST(gif_drop_comment_metadata);
    RUN_TEST(gif_filter_rejects_all_truncations);
    RUN_TEST(gif_method4_quality_100);
}
