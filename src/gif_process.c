#include "gif_process.h"
#include "lzw.h"
#include <gif_lib.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// GIF interlace pass parameters: start row and step
static const int interlace_start[] = {0, 4, 2, 1};
static const int interlace_step[]  = {8, 8, 4, 2};

// Re-interlace pixel data for writing
// giflib de-interlaces on read, so we need to re-interlace for output
static void reinterlace_pixels(uint8_t *dest, const uint8_t *src, int width, int height) {
    int dest_row = 0;
    for (int pass = 0; pass < 4; pass++) {
        for (int row = interlace_start[pass]; row < height; row += interlace_step[pass]) {
            memcpy(dest + (size_t)dest_row * (size_t)width,
                   src + (size_t)row * (size_t)width,
                   (size_t)width);
            dest_row++;
        }
    }
}

// Original GIFLITE uses Application Extension (0xFF) format:
// 21 FF 0B "GIFLITE " <source-version-suffix> 06 <method_data> 00
// App ID = "GIFLITE " (8 bytes), Auth code = "87a" or "89a" (3 bytes)
// Method parameters for GIFLITE compression methods
// threshold = param1 * 2 + param2
// param1 covers 2 color channels, param2 covers 1 channel
static const MethodParams method_params_table[4] = {
    {0, 0, 0},      // Method 0: param1=0, param2=0, threshold=0 (lossless)
    {8, 32, 48},    // Method 1: param1=8, param2=32, threshold=48 (default)
    {4, 16, 24},    // Method 2: param1=4, param2=16, threshold=24 (moderate)
    {2, 8, 12},     // Method 3: param1=2, param2=8, threshold=12 (minimal)
};

MethodParams get_method_params(int method) {
    if (method < 0 || method > 3) {
        method = 1;  // Default to method 1
    }
    return method_params_table[method];
}

// Color similarity check - algorithm matching original GIFLITE
// Checks:
// 1. total_delta <= threshold (where threshold = param1*2 + param2)
// 2. param1 must cover 2 channels, param2 covers the remaining 1 channel
static bool colors_are_similar(
    uint8_t r1, uint8_t g1, uint8_t b1,
    uint8_t r2, uint8_t g2, uint8_t b2,
    const MethodParams *params
) {
    if (params->threshold == 0) return false;
    
    int delta_r = (r1 > r2) ? (r1 - r2) : (r2 - r1);
    int delta_g = (g1 > g2) ? (g1 - g2) : (g2 - g1);
    int delta_b = (b1 > b2) ? (b1 - b2) : (b2 - b1);
    
    int total_delta = delta_r + delta_g + delta_b;
    
    // First check: total delta must be within threshold
    if (total_delta > params->threshold) {
        return false;
    }
    
    // Additional per-channel checks:
    // param1 must cover 2 channels, param2 covers the remaining 1
    
    // Check 1: param1 >= delta_r AND param1 >= delta_g AND param2 >= delta_b
    if (params->param1 >= delta_r && params->param1 >= delta_g && params->param2 >= delta_b) {
        return true;
    }
    
    // Check 2: param2 >= delta_r AND param1 >= delta_g AND param1 >= delta_b
    if (params->param2 >= delta_r && params->param1 >= delta_g && params->param1 >= delta_b) {
        return true;
    }
    
    // Check 3: param1 >= delta_r AND param2 >= delta_g AND param1 >= delta_b
    if (params->param1 >= delta_r && params->param2 >= delta_g && params->param1 >= delta_b) {
        return true;
    }
    
    return false;
}

// Similar color entry for sorting
typedef struct { uint8_t idx; int dist; } SimilarColor;

// Quicksort for similar colors
// Sorts by distance ASCENDING (closest first)
// Comparator: distance[a] - distance[b]; if > 0, a > b
static void giflite_qsort(SimilarColor *arr, int n) {
    while (n > 2) {
        int hi = n - 1;
        int mid = n >> 1;
        
        // Median-of-three pivot selection
        if (arr[mid].dist - arr[hi].dist > 0) {
            SimilarColor t = arr[mid]; arr[mid] = arr[hi]; arr[hi] = t;
        }
        if (arr[mid].dist - arr[0].dist > 0) {
            SimilarColor t = arr[mid]; arr[mid] = arr[0]; arr[0] = t;
        } else if (arr[0].dist - arr[hi].dist > 0) {
            SimilarColor t = arr[0]; arr[0] = arr[hi]; arr[hi] = t;
        }
        
        // n == 3: swap mid and base, then done
        if (n == 3) {
            SimilarColor t = arr[mid]; arr[mid] = arr[0]; arr[0] = t;
            return;
        }
        
        // Partition setup
        int eq = 1;       // boundary for equal elements
        int left = 1;     // left scan pointer
        int right = hi;   // right scan pointer
        
        // Partition loop (pivot is arr[0])
        do {
            // Scan from left
            while (1) {
                int cmp = arr[left].dist - arr[0].dist;
                if (cmp > 0) break;
                if (cmp == 0) {
                    SimilarColor t = arr[eq]; arr[eq] = arr[left]; arr[left] = t;
                    eq++;
                }
                if (right <= left) goto partition_done;
                left++;
            }
            
            // Scan from right
            while (left < right) {
                int cmp = arr[0].dist - arr[right].dist;
                if (cmp >= 0) {
                    SimilarColor t = arr[left]; arr[left] = arr[right]; arr[right] = t;
                    if (cmp > 0) {
                        left++;
                        right--;
                    }
                    break;
                }
                right--;
            }
        } while (left < right);
        
partition_done:
        // Adjust partition point
        if (arr[left].dist - arr[0].dist <= 0) {
            left++;
        }
        
        // Move equal elements to center
        for (int i = 0, j = left - 1; i < eq && eq <= j; i++, j--) {
            SimilarColor t = arr[i]; arr[i] = arr[j]; arr[j] = t;
        }
        
        // Calculate sizes and recurse/iterate
        int left_size = left - eq;
        int right_size = n - left;
        
        if (right_size < left_size) {
            giflite_qsort(arr + left, right_size);
            n = left_size;
        } else {
            giflite_qsort(arr, left_size);
            arr = arr + left;
            n = right_size;
        }
    }
    
    // Base case n == 2
    if (n == 2) {
        if (arr[0].dist - arr[1].dist > 0) {
            SimilarColor t = arr[0]; arr[0] = arr[1]; arr[1] = t;
        }
    }
}

// Build similarity table for each palette color
// For each color, stores similar color indices sorted by DISTANCE (closest first)
// This preserves quality by preferring smaller color changes
// Structure: [count, idx0, idx1, ...] = 257 bytes per color
static void build_similarity_table(
    uint8_t *table,
    const ColorMapObject *colormap,
    const MethodParams *params,
    int transparent_index
) {
    int num_colors = colormap->ColorCount;
    
    for (int i = 0; i < num_colors; i++) {
        uint8_t *entry = &table[i * 257];

        // Transparency is semantic, not a palette color. Substituting either
        // to or from it changes the frame mask and can visibly break optimized
        // animations even when the RGB values are nearly identical.
        if (i == transparent_index) {
            entry[0] = 0;
            continue;
        }
        
        SimilarColor similar[256];
        int count = 0;
        
        const GifColorType *c1 = &colormap->Colors[i];
        
        // Collect ALL similar colors with distances
        for (int j = 0; j < num_colors; j++) {
            if (i == j || j == transparent_index) continue;
            
            const GifColorType *c2 = &colormap->Colors[j];
            
            if (colors_are_similar(c1->Red, c1->Green, c1->Blue,
                                  c2->Red, c2->Green, c2->Blue,
                                  params)) {
                int dr = abs(c1->Red - c2->Red);
                int dg = abs(c1->Green - c2->Green);
                int db = abs(c1->Blue - c2->Blue);
                similar[count].idx = (uint8_t)j;
                similar[count].dist = dr + dg + db;
                count++;
            }
        }
        
        // Sort by distance using GIFLITE's exact quicksort
        giflite_qsort(similar, count);
        
        // Store first 8 (closest colors) like original GIFLITE
        int store_count = count > 8 ? 8 : count;
        entry[0] = (uint8_t)store_count;
        for (int k = 0; k < store_count; k++) {
            entry[1 + k] = similar[k].idx;
        }
    }
}

GifCompressOptions gif_default_options(void) {
    GifCompressOptions opts = {
        .verbose = false,
        .method = LZW_METHOD_1,
        .quality = 100,  // Default = no loss (100 = lossless)
        .add_header = false,
        .ignore_header = false,
        .preserve_metadata = true,
        .reset_interval = 1,  // GIFLITE original: defer clear by 1
    };
    return opts;
}

static bool get_file_size(const char *path, size_t *size_out) {
    struct stat st;
    if (!path || !size_out || stat(path, &st) != 0 || st.st_size < 0 ||
        (uintmax_t)st.st_size > SIZE_MAX) {
        return false;
    }
    *size_out = (size_t)st.st_size;
    return true;
}

static GifliteError read_file_contents(const char *path, Buffer **contents_out) {
    if (!contents_out) return GIFLITE_ERR_FILE_READ;
    *contents_out = NULL;

    FILE *stream = fopen(path, "rb");
    if (!stream) return GIFLITE_ERR_FILE_OPEN;

    Buffer *contents = buffer_create(16384);
    if (!contents) {
        fclose(stream);
        return GIFLITE_ERR_MEMORY;
    }

    GifliteError result = GIFLITE_OK;
    uint8_t chunk[16384];
    while (true) {
        size_t count = fread(chunk, 1, sizeof(chunk), stream);
        if (count > 0 && !buffer_append(contents, chunk, count)) {
            result = GIFLITE_ERR_MEMORY;
            break;
        }
        if (count < sizeof(chunk)) {
            if (ferror(stream) || !feof(stream)) result = GIFLITE_ERR_FILE_READ;
            break;
        }
    }
    if (fclose(stream) != 0 && result == GIFLITE_OK) {
        result = GIFLITE_ERR_FILE_READ;
    }

    if (result != GIFLITE_OK) {
        buffer_free(contents);
        return result;
    }
    *contents_out = contents;
    return GIFLITE_OK;
}

static bool stream_read_exact(FILE *stream, void *data, size_t size) {
    uint8_t *destination = data;
    size_t position = 0;
    while (position < size) {
        size_t count = fread(destination + position, 1, size - position, stream);
        if (count == 0) return false;
        position += count;
    }
    return true;
}

static bool stream_skip_exact(FILE *stream, size_t size) {
    uint8_t discard[1024];
    while (size > 0) {
        size_t chunk = size > sizeof(discard) ? sizeof(discard) : size;
        if (!stream_read_exact(stream, discard, chunk)) return false;
        size -= chunk;
    }
    return true;
}

static bool stream_skip_sub_blocks(FILE *stream) {
    while (true) {
        uint8_t block_size = 0;
        if (!stream_read_exact(stream, &block_size, 1)) return false;
        if (block_size == 0) return true;
        if (!stream_skip_exact(stream, block_size)) return false;
    }
}

// giflib 6.x does not retain every packed descriptor bit in SavedImage (in
// particular, the local color-table Sort Flag). Recover those source metadata
// bits with a checked streaming pass before manual serialization.
static GifliteError restore_raw_descriptor_metadata(
    const char *path,
    GifFileType *gif
) {
    FILE *stream = fopen(path, "rb");
    if (!stream) return GIFLITE_ERR_FILE_OPEN;

    GifliteError result = GIFLITE_ERR_INVALID_GIF;
    uint8_t header[13];
    if (!stream_read_exact(stream, header, sizeof(header)) ||
        (memcmp(header, "GIF87a", 6) != 0 &&
         memcmp(header, "GIF89a", 6) != 0)) {
        goto done;
    }

    uint8_t screen_packed = header[10];
    bool has_global_table = (screen_packed & 0x80) != 0;
    size_t global_table_size = has_global_table
        ? (size_t)3 << ((screen_packed & 0x07) + 1)
        : 0;
    if (!stream_skip_exact(stream, global_table_size) ||
        has_global_table != (gif->SColorMap != NULL)) {
        goto done;
    }

    gif->SColorResolution = ((screen_packed >> 4) & 0x07) + 1;
    gif->SBackGroundColor = header[11];
    gif->AspectByte = header[12];
    if (gif->SColorMap) {
        gif->SColorMap->SortFlag = (screen_packed & 0x08) != 0;
    }

    int frame_index = 0;
    while (true) {
        uint8_t introducer = 0;
        if (!stream_read_exact(stream, &introducer, 1)) goto done;

        if (introducer == 0x21) {
            uint8_t label = 0;
            if (!stream_read_exact(stream, &label, 1) ||
                !stream_skip_sub_blocks(stream)) {
                goto done;
            }
            continue;
        }

        if (introducer == 0x2c) {
            uint8_t descriptor[9];
            if (frame_index >= gif->ImageCount ||
                !stream_read_exact(stream, descriptor, sizeof(descriptor))) {
                goto done;
            }

            uint8_t image_packed = descriptor[8];
            bool has_local_table = (image_packed & 0x80) != 0;
            size_t local_table_size = has_local_table
                ? (size_t)3 << ((image_packed & 0x07) + 1)
                : 0;
            SavedImage *frame = &gif->SavedImages[frame_index];
            if (has_local_table != (frame->ImageDesc.ColorMap != NULL)) {
                goto done;
            }
            if (frame->ImageDesc.ColorMap) {
                frame->ImageDesc.ColorMap->SortFlag =
                    (image_packed & 0x20) != 0;
            }
            frame->ImageDesc.Interlace = (image_packed & 0x40) != 0;

            uint8_t minimum_code_size = 0;
            if (!stream_skip_exact(stream, local_table_size) ||
                !stream_read_exact(stream, &minimum_code_size, 1) ||
                !stream_skip_sub_blocks(stream)) {
                goto done;
            }
            frame_index++;
            continue;
        }

        if (introducer == 0x3b) {
            if (frame_index == gif->ImageCount) result = GIFLITE_OK;
            break;
        }

        goto done;
    }

done:
    if (ferror(stream)) result = GIFLITE_ERR_FILE_READ;
    if (fclose(stream) != 0 && result == GIFLITE_OK) {
        result = GIFLITE_ERR_FILE_READ;
    }
    return result;
}

static bool find_sub_blocks_end(
    const uint8_t *data,
    size_t size,
    size_t start,
    size_t *end_out
) {
    size_t position = start;
    while (position < size) {
        size_t block_size = data[position++];
        if (block_size == 0) {
            *end_out = position;
            return true;
        }
        if (block_size > size - position) return false;
        position += block_size;
    }
    return false;
}

static bool sub_blocks_contain_marker(
    const uint8_t *data,
    size_t start,
    size_t end,
    const char *marker
) {
    size_t marker_length = strlen(marker);
    size_t matched = 0;
    size_t position = start;

    while (position < end) {
        size_t block_size = data[position++];
        if (block_size == 0) break;
        for (size_t i = 0; i < block_size; i++) {
            uint8_t byte = data[position + i];
            if (byte == (uint8_t)marker[matched]) {
                matched++;
                if (matched == marker_length) return true;
            } else {
                matched = byte == (uint8_t)marker[0] ? 1 : 0;
            }
        }
        position += block_size;
    }
    return false;
}

static bool raw_extension_is_giflite(
    const uint8_t *data,
    size_t sub_blocks_start,
    size_t sub_blocks_end,
    uint8_t label,
    char original_version[4]
) {
    if (label == APPLICATION_EXT_FUNC_CODE) {
        size_t first_size = data[sub_blocks_start];
        const uint8_t *first = data + sub_blocks_start + 1;
        if (first_size >= 11 && memcmp(first, "GIFLITE", 7) == 0) {
            const uint8_t *auth = first + 8;
            if ((memcmp(auth, "87a", 3) == 0 || memcmp(auth, "89a", 3) == 0) &&
                original_version[0] == '\0') {
                memcpy(original_version, auth, 3);
                original_version[3] = '\0';
            }
            return true;
        }
    }

    return label == COMMENT_EXT_FUNC_CODE &&
        sub_blocks_contain_marker(data, sub_blocks_start, sub_blocks_end, "GIFLITE");
}

GifliteError gif_filter_header(const char *input_path, const char *output_path) {
    if (!input_path || !*input_path) return GIFLITE_ERR_FILE_OPEN;
    if (!output_path || !*output_path) return GIFLITE_ERR_FILE_WRITE;

    Buffer *input = NULL;
    GifliteError result = read_file_contents(input_path, &input);
    if (result != GIFLITE_OK) return result;

    if (input->size < 13 ||
        (memcmp(input->data, "GIF87a", 6) != 0 &&
         memcmp(input->data, "GIF89a", 6) != 0) ||
        (input->data[6] == 0 && input->data[7] == 0) ||
        (input->data[8] == 0 && input->data[9] == 0)) {
        buffer_free(input);
        return GIFLITE_ERR_INVALID_GIF;
    }

    uint8_t logical_packed = input->data[10];
    bool has_global_table = (logical_packed & 0x80) != 0;
    size_t global_table_size = has_global_table
        ? (size_t)3 << ((logical_packed & 0x07) + 1)
        : 0;
    size_t position = 13;
    if (global_table_size > input->size - position) {
        buffer_free(input);
        return GIFLITE_ERR_INVALID_GIF;
    }
    position += global_table_size;

    size_t filtered_size = position;
    bool removed_header = false;
    bool has_other_extensions = false;
    bool saw_trailer = false;
    bool saw_image = false;
    char original_version[4] = {0};

    while (position < input->size) {
        size_t block_start = position;
        uint8_t introducer = input->data[position];

        if (introducer == 0x21) {
            if (input->size - position < 3) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            uint8_t label = input->data[position + 1];
            size_t block_end = 0;
            if (!find_sub_blocks_end(input->data, input->size, position + 2, &block_end)) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }

            bool is_giflite = raw_extension_is_giflite(
                input->data, position + 2, block_end, label, original_version);
            if (is_giflite) {
                removed_header = true;
            } else {
                has_other_extensions = true;
                size_t block_length = block_end - block_start;
                memmove(input->data + filtered_size,
                        input->data + block_start, block_length);
                filtered_size += block_length;
            }
            position = block_end;
            continue;
        }

        if (introducer == 0x2c) {
            if (input->size - position < 10) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            if ((input->data[position + 5] == 0 && input->data[position + 6] == 0) ||
                (input->data[position + 7] == 0 && input->data[position + 8] == 0)) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            uint8_t image_packed = input->data[position + 9];
            size_t local_table_size = (image_packed & 0x80)
                ? (size_t)3 << ((image_packed & 0x07) + 1)
                : 0;
            if (!has_global_table && local_table_size == 0) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            size_t code_size_position = position + 10;
            if (local_table_size > input->size - code_size_position) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            code_size_position += local_table_size;
            if (code_size_position >= input->size ||
                input->data[code_size_position] < 2 ||
                input->data[code_size_position] > 8) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }

            size_t block_end = 0;
            if (!find_sub_blocks_end(input->data, input->size,
                                     code_size_position + 1, &block_end)) {
                result = GIFLITE_ERR_INVALID_GIF;
                break;
            }
            size_t block_length = block_end - block_start;
            memmove(input->data + filtered_size,
                    input->data + block_start, block_length);
            filtered_size += block_length;
            saw_image = true;
            position = block_end;
            continue;
        }

        if (introducer == 0x3b) {
            size_t trailing_length = input->size - position;
            memmove(input->data + filtered_size,
                    input->data + position, trailing_length);
            filtered_size += trailing_length;
            saw_trailer = true;
            break;
        }

        result = GIFLITE_ERR_INVALID_GIF;
        break;
    }

    if (result == GIFLITE_OK && (!saw_image || !saw_trailer)) {
        result = GIFLITE_ERR_INVALID_GIF;
    }

    if (result == GIFLITE_OK && removed_header) {
        const char *version = (has_other_extensions || strcmp(original_version, "89a") == 0)
            ? "GIF89a"
            : "GIF87a";
        memcpy(input->data, version, 6);
    }

    if (result == GIFLITE_OK) {
        AtomicFile output = {0};
        result = atomic_file_open(&output, output_path);
        if (result == GIFLITE_OK) {
            if (!write_all(output.stream, input->data, filtered_size)) {
                atomic_file_abort(&output);
                result = GIFLITE_ERR_FILE_WRITE;
            } else {
                result = atomic_file_commit(&output);
            }
        }
    }

    buffer_free(input);
    return result;
}

// Check if extension contains GIFLITE marker
static bool is_giflite_extension(const ExtensionBlock *ext) {
    if (!ext || ext->ByteCount < 0 || (ext->ByteCount > 0 && !ext->Bytes)) {
        return false;
    }
    // Check Application Extension (0xFF) - original GIFLITE format
    if (ext->Function == APPLICATION_EXT_FUNC_CODE) {
        if (ext->ByteCount >= 11 && memcmp(ext->Bytes, "GIFLITE", 7) == 0) {
            return true;
        }
    }
    // Check Comment Extension (0xFE) - our old format for compatibility
    if (ext->Function == COMMENT_EXT_FUNC_CODE) {
        static const char marker[] = "GIFLITE";
        if (ext->ByteCount >= (int)(sizeof(marker) - 1)) {
            for (int i = 0; i <= ext->ByteCount - (int)(sizeof(marker) - 1); i++) {
                if (memcmp(ext->Bytes + i, marker, sizeof(marker) - 1) == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool extension_chain_is_giflite(
    const ExtensionBlock *blocks,
    int start,
    int block_count
) {
    if (!blocks || start < 0 || start >= block_count) return false;
    const ExtensionBlock *first = &blocks[start];
    if (is_giflite_extension(first)) return true;
    if (first->Function != COMMENT_EXT_FUNC_CODE) return false;

    static const uint8_t marker[] = "GIFLITE";
    size_t matched = 0;
    for (int i = start;
         i < block_count &&
         (i == start || blocks[i].Function == CONTINUE_EXT_FUNC_CODE);
         i++) {
        const ExtensionBlock *block = &blocks[i];
        if (block->ByteCount < 0 || (block->ByteCount > 0 && !block->Bytes)) {
            return false;
        }
        for (int j = 0; j < block->ByteCount; j++) {
            uint8_t byte = block->Bytes[j];
            if (byte == marker[matched]) {
                matched++;
                if (matched == sizeof(marker) - 1) return true;
            } else {
                matched = byte == marker[0] ? 1 : 0;
            }
        }
    }
    return false;
}

static bool extension_blocks_have_giflite(
    const ExtensionBlock *blocks,
    int block_count
) {
    if (!blocks || block_count <= 0) return false;
    for (int i = 0; i < block_count; i++) {
        if (blocks[i].Function == CONTINUE_EXT_FUNC_CODE) continue;
        if (extension_chain_is_giflite(blocks, i, block_count)) return true;
    }
    return false;
}

static bool extension_blocks_original_version(
    const ExtensionBlock *blocks,
    int block_count,
    char version_out[7]
) {
    if (!blocks || block_count <= 0 || !version_out) return false;

    for (int i = 0; i < block_count; i++) {
        const ExtensionBlock *block = &blocks[i];
        if (block->Function != APPLICATION_EXT_FUNC_CODE ||
            block->ByteCount < 11 || !block->Bytes ||
            memcmp(block->Bytes, "GIFLITE", 7) != 0) {
            continue;
        }
        const uint8_t *auth = block->Bytes + 8;
        if (memcmp(auth, "87a", 3) != 0 && memcmp(auth, "89a", 3) != 0) {
            continue;
        }
        memcpy(version_out, "GIF", 3);
        memcpy(version_out + 3, auth, 3);
        version_out[6] = '\0';
        return true;
    }
    return false;
}

static bool giflite_original_version(const GifFileType *gif, char version_out[7]) {
    for (int i = 0; i < gif->ImageCount; i++) {
        const SavedImage *frame = &gif->SavedImages[i];
        if (extension_blocks_original_version(frame->ExtensionBlocks,
                                              frame->ExtensionBlockCount,
                                              version_out)) {
            return true;
        }
    }
    return extension_blocks_original_version(gif->ExtensionBlocks,
                                             gif->ExtensionBlockCount,
                                             version_out);
}

// giflib stores a logical extension as one block with the extension function
// followed by zero or more CONTINUE_EXT_FUNC_CODE blocks. Write the whole
// chain under a single extension introducer and terminate it only once.
static GifliteError write_extension_blocks(
    FILE *fp,
    const ExtensionBlock *blocks,
    int block_count,
    bool ignore_giflite_header,
    bool preserve_metadata
) {
    if (block_count < 0 || (block_count > 0 && !blocks)) {
        return GIFLITE_ERR_INVALID_GIF;
    }
    int i = 0;

    while (i < block_count) {
        const ExtensionBlock *first = &blocks[i];

        // A continuation without a preceding extension cannot be represented
        // as a valid GIF extension stream.
        if (first->Function == CONTINUE_EXT_FUNC_CODE ||
            first->Function < 0 || first->Function > UINT8_MAX) {
            return GIFLITE_ERR_INVALID_GIF;
        }

        bool skip = (ignore_giflite_header &&
                     extension_chain_is_giflite(blocks, i, block_count)) ||
                    (!preserve_metadata && first->Function == COMMENT_EXT_FUNC_CODE);
        if (!skip) {
            uint8_t intro[2] = {0x21, (uint8_t)first->Function};
            if (!write_all(fp, intro, sizeof(intro))) {
                return GIFLITE_ERR_FILE_WRITE;
            }
        }

        do {
            const ExtensionBlock *block = &blocks[i];
            if (block->ByteCount < 0 || (block->ByteCount > 0 && !block->Bytes)) {
                return GIFLITE_ERR_INVALID_GIF;
            }

            if (!skip) {
                size_t remaining = (size_t)block->ByteCount;
                const uint8_t *data = block->Bytes;

                while (remaining > 0) {
                    size_t chunk = remaining > 255 ? 255 : remaining;
                    uint8_t block_size = (uint8_t)chunk;
                    if (!write_all(fp, &block_size, 1) ||
                        !write_all(fp, data, chunk)) {
                        return GIFLITE_ERR_FILE_WRITE;
                    }
                    data += chunk;
                    remaining -= chunk;
                }
            }

            i++;
        } while (i < block_count && blocks[i].Function == CONTINUE_EXT_FUNC_CODE);

        if (!skip) {
            uint8_t terminator = 0;
            if (!write_all(fp, &terminator, 1)) {
                return GIFLITE_ERR_FILE_WRITE;
            }
        }
    }

    return GIFLITE_OK;
}

static bool extension_blocks_require_gif89(
    const ExtensionBlock *blocks,
    int block_count,
    const GifCompressOptions *opts
) {
    if (!opts || block_count <= 0 || !blocks) return false;
    for (int i = 0; i < block_count; i++) {
        int function = blocks[i].Function;
        if (function == CONTINUE_EXT_FUNC_CODE) continue;
        if (opts->ignore_header &&
            extension_chain_is_giflite(blocks, i, block_count)) continue;
        if (!opts->preserve_metadata && function == COMMENT_EXT_FUNC_CODE) continue;
        if (function == GRAPHICS_EXT_FUNC_CODE ||
            function == COMMENT_EXT_FUNC_CODE ||
            function == APPLICATION_EXT_FUNC_CODE ||
            function == PLAINTEXT_EXT_FUNC_CODE) {
            return true;
        }
    }
    return false;
}

// GIF encoders are allowed to use a minimum LZW code size larger than the
// palette depth. This is common in optimized animations where a transparent
// index lies just beyond the physical color table. DGifSlurp does not retain
// the original minimum code size, so derive a safe value from the raster too.
static int required_lzw_code_size(
    const SavedImage *frame,
    int palette_bits,
    int palette_colors,
    int transparent_index
) {
    size_t pixel_count = (size_t)frame->ImageDesc.Width *
                         (size_t)frame->ImageDesc.Height;
    uint8_t max_index = 0;

    for (size_t i = 0; i < pixel_count; i++) {
        uint8_t index = frame->RasterBits[i];
        if (index >= palette_colors && index != transparent_index) {
            return -1;
        }
        if (index > max_index) {
            max_index = index;
        }
    }

    int code_size = palette_bits < 2 ? 2 : palette_bits;
    while (code_size < 8 && max_index >= (1u << code_size)) {
        code_size++;
    }
    return code_size;
}

// Check if GIF has GIFLITE header (in global or per-image extensions)
static bool has_giflite_header(const GifFileType *gif) {
    // Check global extensions
    if (extension_blocks_have_giflite(gif->ExtensionBlocks,
                                      gif->ExtensionBlockCount)) return true;
    // Check per-image extensions (libgif may store comments there)
    for (int img = 0; img < gif->ImageCount; img++) {
        const SavedImage *frame = &gif->SavedImages[img];
        if (extension_blocks_have_giflite(frame->ExtensionBlocks,
                                          frame->ExtensionBlockCount)) return true;
    }
    return false;
}

static int gif_color_depth(const GifFileType *gif) {
    int depth = gif->SColorMap ? gif->SColorMap->BitsPerPixel : 0;
    for (int i = 0; i < gif->ImageCount; i++) {
        const ColorMapObject *local = gif->SavedImages[i].ImageDesc.ColorMap;
        if (local && local->BitsPerPixel > depth) depth = local->BitsPerPixel;
    }
    return depth > 0 ? depth : 8;
}

GifliteError gif_info(const char *path, GifStats *stats) {
    if (stats) memset(stats, 0, sizeof(*stats));
    if (!path || !*path) return GIFLITE_ERR_FILE_OPEN;

    int error = 0;
    GifFileType *gif = DGifOpenFileName(path, &error);
    
    if (!gif) {
        return GIFLITE_ERR_FILE_OPEN;
    }
    
    if (DGifSlurp(gif) != GIF_OK) {
        DGifCloseFile(gif, &error);
        return GIFLITE_ERR_INVALID_GIF;
    }

    size_t original_size = 0;
    if (gif->ImageCount <= 0 || gif->SWidth <= 0 || gif->SHeight <= 0) {
        DGifCloseFile(gif, &error);
        return GIFLITE_ERR_INVALID_GIF;
    }
    if (!get_file_size(path, &original_size)) {
        DGifCloseFile(gif, &error);
        return GIFLITE_ERR_FILE_READ;
    }
    
    if (stats) {
        stats->original_size = original_size;
        stats->compressed_size = 0;
        stats->width = gif->SWidth;
        stats->height = gif->SHeight;
        stats->num_frames = gif->ImageCount;
        stats->color_depth = gif_color_depth(gif);
    }
    
    return DGifCloseFile(gif, &error) == GIF_OK
        ? GIFLITE_OK
        : GIFLITE_ERR_FILE_READ;
}

static bool color_table_size_code(const ColorMapObject *colormap, int *size_code) {
    if (!colormap || !colormap->Colors ||
        colormap->ColorCount < 2 || colormap->ColorCount > 256) {
        return false;
    }

    int code = 0;
    while (code < 7 && (1 << (code + 1)) < colormap->ColorCount) code++;
    if ((1 << (code + 1)) < colormap->ColorCount) return false;
    *size_code = code;
    return true;
}

static bool write_color_table(FILE *fp, const ColorMapObject *colormap, int size_code) {
    int table_size = 1 << (size_code + 1);
    for (int i = 0; i < table_size; i++) {
        uint8_t rgb[3] = {0, 0, 0};
        if (i < colormap->ColorCount) {
            rgb[0] = colormap->Colors[i].Red;
            rgb[1] = colormap->Colors[i].Green;
            rgb[2] = colormap->Colors[i].Blue;
        }
        if (!write_all(fp, rgb, sizeof(rgb))) return false;
    }
    return true;
}

static bool write_giflite_extension(
    FILE *fp,
    const char *source_version,
    size_t original_size
) {
    const char *auth = source_version && strlen(source_version) >= 6
        ? source_version + 3
        : "89a";
    uint32_t recorded_size = original_size > UINT32_MAX
        ? UINT32_MAX
        : (uint32_t)original_size;

    uint8_t extension[] = {
        0x21, 0xff, 0x0b,
        'G', 'I', 'F', 'L', 'I', 'T', 'E', ' ',
        (uint8_t)auth[0], (uint8_t)auth[1], (uint8_t)auth[2],
        0x06, 0x02, 0x0a,
        (uint8_t)(recorded_size & 0xff),
        (uint8_t)((recorded_size >> 8) & 0xff),
        (uint8_t)((recorded_size >> 16) & 0xff),
        (uint8_t)((recorded_size >> 24) & 0xff),
        0x00
    };
    return write_all(fp, extension, sizeof(extension));
}

static int frame_transparent_index(const SavedImage *frame) {
    int transparent_index = -1;

    // If malformed input contains more than one GCE, the last one before the
    // image is the one a decoder applies to that rendering block.
    for (int i = 0; i < frame->ExtensionBlockCount; i++) {
        const ExtensionBlock *extension = &frame->ExtensionBlocks[i];
        if (extension->Function != GRAPHICS_EXT_FUNC_CODE ||
            extension->ByteCount < 4 || !extension->Bytes) {
            continue;
        }
        transparent_index = (extension->Bytes[0] & 0x01)
            ? extension->Bytes[3]
            : -1;
    }
    return transparent_index;
}

static GifliteError write_frame(
    FILE *fp,
    const GifFileType *in_gif,
    const SavedImage *frame,
    const GifCompressOptions *opts,
    int frame_index
) {
    int width = frame->ImageDesc.Width;
    int height = frame->ImageDesc.Height;
    if (width <= 0 || height <= 0 || (size_t)width > SIZE_MAX / (size_t)height ||
        !frame->RasterBits) {
        return GIFLITE_ERR_INVALID_GIF;
    }
    size_t pixel_count = (size_t)width * (size_t)height;

    uint8_t descriptor[10] = {0};
    descriptor[0] = 0x2c;
    descriptor[1] = frame->ImageDesc.Left & 0xff;
    descriptor[2] = (frame->ImageDesc.Left >> 8) & 0xff;
    descriptor[3] = frame->ImageDesc.Top & 0xff;
    descriptor[4] = (frame->ImageDesc.Top >> 8) & 0xff;
    descriptor[5] = width & 0xff;
    descriptor[6] = (width >> 8) & 0xff;
    descriptor[7] = height & 0xff;
    descriptor[8] = (height >> 8) & 0xff;

    int local_size_code = 0;
    const ColorMapObject *local_colormap = frame->ImageDesc.ColorMap;
    const ColorMapObject *colormap = local_colormap ? local_colormap : in_gif->SColorMap;
    if (!colormap) return GIFLITE_ERR_INVALID_GIF;
    int transparent_index = frame_transparent_index(frame);

    if (local_colormap) {
        if (!color_table_size_code(local_colormap, &local_size_code)) {
            return GIFLITE_ERR_INVALID_GIF;
        }
        descriptor[9] |= 0x80 | (local_size_code & 0x07);
        if (local_colormap->SortFlag) descriptor[9] |= 0x20;
    }
    if (frame->ImageDesc.Interlace) descriptor[9] |= 0x40;

    if (!write_all(fp, descriptor, sizeof(descriptor)) ||
        (local_colormap && !write_color_table(fp, local_colormap, local_size_code))) {
        return GIFLITE_ERR_FILE_WRITE;
    }

    int color_bits = colormap->BitsPerPixel;
    int code_size = required_lzw_code_size(frame, color_bits,
                                           colormap->ColorCount,
                                           transparent_index);
    if (code_size < 2 || code_size > 8) return GIFLITE_ERR_INVALID_GIF;
    uint8_t min_code_size = (uint8_t)code_size;
    if (!write_all(fp, &min_code_size, 1)) return GIFLITE_ERR_FILE_WRITE;

    uint8_t *pixels = malloc(pixel_count);
    if (!pixels) return GIFLITE_ERR_MEMORY;
    if (frame->ImageDesc.Interlace) {
        reinterlace_pixels(pixels, frame->RasterBits, width, height);
    } else {
        memcpy(pixels, frame->RasterBits, pixel_count);
    }

    LzwOptions lzw_opts = lzw_default_options(code_size);
    lzw_opts.method = (LzwMethod)opts->method;
    lzw_opts.reset_interval = opts->reset_interval;

    LzwSimilarityTable similarity = {0};
    uint8_t *similarity_data = NULL;
    if (opts->method >= LZW_METHOD_1 && opts->method <= LZW_METHOD_3 && colormap) {
        MethodParams params = get_method_params(opts->method);
        similarity_data = calloc(256, 257);
        if (!similarity_data) {
            free(pixels);
            return GIFLITE_ERR_MEMORY;
        }
        build_similarity_table(similarity_data, colormap, &params,
                               transparent_index);
        similarity.table = similarity_data;
        similarity.num_colors = colormap->ColorCount;
        lzw_opts.similarity = &similarity;
    }

    LzwLossyOptions lossy = {0};
    if (opts->method == LZW_METHOD_4) {
        if (!colormap) {
            free(similarity_data);
            free(pixels);
            return GIFLITE_ERR_INVALID_GIF;
        }
        lossy.quality = opts->quality;
        lossy.palette_size = colormap->ColorCount;
        lossy.transparent_index = transparent_index;
        lossy.palette = calloc(256, sizeof(LzwColor));
        if (!lossy.palette) {
            free(similarity_data);
            free(pixels);
            return GIFLITE_ERR_MEMORY;
        }
        for (int i = 0; i < colormap->ColorCount; i++) {
            lossy.palette[i].r = colormap->Colors[i].Red;
            lossy.palette[i].g = colormap->Colors[i].Green;
            lossy.palette[i].b = colormap->Colors[i].Blue;
        }
        lzw_opts.lossy = &lossy;
    }

    LzwResult compressed = lzw_compress(pixels, pixel_count, &lzw_opts);
    free(lossy.palette);
    free(similarity_data);
    free(pixels);
    if (compressed.error != GIFLITE_OK) return compressed.error;

    GifliteError result = GIFLITE_OK;
    size_t position = 0;
    while (position < compressed.size) {
        size_t chunk = compressed.size - position;
        if (chunk > 255) chunk = 255;
        uint8_t block_size = (uint8_t)chunk;
        if (!write_all(fp, &block_size, 1) ||
            !write_all(fp, compressed.data + position, chunk)) {
            result = GIFLITE_ERR_FILE_WRITE;
            break;
        }
        position += chunk;
    }
    uint8_t terminator = 0;
    if (result == GIFLITE_OK && !write_all(fp, &terminator, 1)) {
        result = GIFLITE_ERR_FILE_WRITE;
    }

    if (opts->verbose && result == GIFLITE_OK) {
        fprintf(stderr, "Frame %d: %dx%d, %zu pixels, %zu LZW bytes\n",
                frame_index + 1, width, height, pixel_count, compressed.size);
    }
    lzw_result_free(&compressed);
    return result;
}

// Write a complete GIF stream to an already-open transactional output.
static GifliteError write_gif_with_custom_lzw(
    FILE *fp,
    GifFileType *in_gif,
    const GifCompressOptions *opts,
    size_t original_size
) {
    char recorded_version[7] = {0};
    const char *source_version = giflite_original_version(in_gif, recorded_version)
        ? recorded_version
        : DGifGetGifVersion(in_gif);
    if (!source_version ||
        (strcmp(source_version, "GIF87a") != 0 && strcmp(source_version, "GIF89a") != 0)) {
        source_version = "GIF89a";
    }

    bool need_gif89 = opts->add_header;
    for (int i = 0; i < in_gif->ImageCount && !need_gif89; i++) {
        const SavedImage *frame = &in_gif->SavedImages[i];
        need_gif89 = extension_blocks_require_gif89(
            frame->ExtensionBlocks, frame->ExtensionBlockCount, opts);
    }
    if (!need_gif89) {
        need_gif89 = extension_blocks_require_gif89(
            in_gif->ExtensionBlocks, in_gif->ExtensionBlockCount, opts);
    }
    const char *output_version = need_gif89 ? "GIF89a" : source_version;
    if (!write_all(fp, output_version, 6)) return GIFLITE_ERR_FILE_WRITE;

    int global_size_code = 0;
    int color_resolution = in_gif->SColorResolution;
    if (color_resolution < 1) color_resolution = 1;
    if (color_resolution > 8) color_resolution = 8;
    uint8_t packed = (uint8_t)((color_resolution - 1) << 4);
    if (in_gif->SColorMap) {
        if (!color_table_size_code(in_gif->SColorMap, &global_size_code)) {
            return GIFLITE_ERR_INVALID_GIF;
        }
        packed |= 0x80 | (uint8_t)(global_size_code & 0x07);
        if (in_gif->SColorMap->SortFlag) packed |= 0x08;
    }
    uint8_t logical_descriptor[7] = {
        in_gif->SWidth & 0xff,
        (in_gif->SWidth >> 8) & 0xff,
        in_gif->SHeight & 0xff,
        (in_gif->SHeight >> 8) & 0xff,
        packed,
        (uint8_t)in_gif->SBackGroundColor,
        in_gif->AspectByte
    };
    if (!write_all(fp, logical_descriptor, sizeof(logical_descriptor)) ||
        (in_gif->SColorMap &&
         !write_color_table(fp, in_gif->SColorMap, global_size_code))) {
        return GIFLITE_ERR_FILE_WRITE;
    }

    for (int i = 0; i < in_gif->ImageCount; i++) {
        const SavedImage *frame = &in_gif->SavedImages[i];
        GifliteError extension_result = write_extension_blocks(
            fp, frame->ExtensionBlocks, frame->ExtensionBlockCount,
            opts->ignore_header, opts->preserve_metadata);
        if (extension_result != GIFLITE_OK) return extension_result;
        if (opts->add_header && i == 0 &&
            !write_giflite_extension(fp, source_version, original_size)) {
            return GIFLITE_ERR_FILE_WRITE;
        }

        GifliteError result = write_frame(fp, in_gif, frame, opts, i);
        if (result != GIFLITE_OK) return result;
    }

    GifliteError extension_result = write_extension_blocks(
        fp, in_gif->ExtensionBlocks, in_gif->ExtensionBlockCount,
        opts->ignore_header, opts->preserve_metadata);
    if (extension_result != GIFLITE_OK) return extension_result;
    uint8_t trailer = 0x3b;
    return write_all(fp, &trailer, 1) ? GIFLITE_OK : GIFLITE_ERR_FILE_WRITE;
}

GifliteError gif_compress(
    const char *input_path,
    const char *output_path,
    const GifCompressOptions *opts,
    GifStats *stats_out
) {
    if (stats_out) memset(stats_out, 0, sizeof(*stats_out));
    if (!input_path || !*input_path) return GIFLITE_ERR_FILE_OPEN;
    if (!output_path || !*output_path) return GIFLITE_ERR_FILE_WRITE;
    if (!opts || opts->method < LZW_METHOD_0 || opts->method > LZW_METHOD_4 ||
        opts->quality < 0 || opts->quality > 100 ||
        opts->reset_interval < 0) {
        return GIFLITE_ERR_INVALID_GIF;
    }

    int error = 0;
    
    // Open input GIF
    GifFileType *in_gif = DGifOpenFileName(input_path, &error);
    if (!in_gif) {
        return GIFLITE_ERR_FILE_OPEN;
    }
    
    // Read entire GIF into memory
    if (DGifSlurp(in_gif) != GIF_OK) {
        DGifCloseFile(in_gif, &error);
        return GIFLITE_ERR_INVALID_GIF;
    }
    GifliteError metadata_result =
        restore_raw_descriptor_metadata(input_path, in_gif);
    if (metadata_result != GIFLITE_OK) {
        DGifCloseFile(in_gif, &error);
        return metadata_result;
    }
    if (in_gif->ImageCount <= 0 || in_gif->SWidth <= 0 || in_gif->SHeight <= 0) {
        DGifCloseFile(in_gif, &error);
        return GIFLITE_ERR_INVALID_GIF;
    }
    
    size_t original_size = 0;
    if (!get_file_size(input_path, &original_size)) {
        DGifCloseFile(in_gif, &error);
        return GIFLITE_ERR_FILE_READ;
    }
    
    // Check if already compressed - skip unless -i specified
    if (!opts->ignore_header && has_giflite_header(in_gif)) {
        DGifCloseFile(in_gif, &error);
        return GIFLITE_SKIPPED;
    }
    
    int width = in_gif->SWidth;
    int height = in_gif->SHeight;
    int frame_count = in_gif->ImageCount;
    int color_depth = gif_color_depth(in_gif);

    AtomicFile output = {0};
    size_t compressed_size = 0;
    GifliteError result = atomic_file_open(&output, output_path);
    if (result == GIFLITE_OK) {
        result = write_gif_with_custom_lzw(output.stream, in_gif, opts, original_size);
        if (result == GIFLITE_OK) {
            off_t position = ftello(output.stream);
            if (position <= 0 || (uintmax_t)position > SIZE_MAX) {
                result = GIFLITE_ERR_FILE_WRITE;
            } else {
                compressed_size = (size_t)position;
            }
        }
    }

    if (DGifCloseFile(in_gif, &error) != GIF_OK && result == GIFLITE_OK) {
        result = GIFLITE_ERR_FILE_READ;
    }

    if (result == GIFLITE_OK) {
        result = atomic_file_commit(&output);
    } else if (output.stream || output.temp_path || output.target_path) {
        atomic_file_abort(&output);
    }
    if (result != GIFLITE_OK) return result;

    if (stats_out) {
        stats_out->original_size = original_size;
        stats_out->compressed_size = compressed_size;
        stats_out->width = width;
        stats_out->height = height;
        stats_out->num_frames = frame_count;
        stats_out->color_depth = color_depth;
    }
    return GIFLITE_OK;
}
