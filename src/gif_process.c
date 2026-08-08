#include "gif_process.h"
#include "lzw.h"
#include <gif_lib.h>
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
            memcpy(dest + dest_row * width, src + row * width, width);
            dest_row++;
        }
    }
}

// Original GIFLITE uses Application Extension (0xFF) format:
// 21 FF 0B "GIFLITE    " 06 <method_data> 00
// App ID = "GIFLITE " (8 bytes), Auth code = "   " (3 bytes)
#define GIFLITE_APP_ID "GIFLITE "    // 8 bytes
#define GIFLITE_AUTH   "   "         // 3 bytes (spaces)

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
    ColorMapObject *colormap,
    const MethodParams *params
) {
    int num_colors = colormap->ColorCount;
    
    for (int i = 0; i < num_colors; i++) {
        uint8_t *entry = &table[i * 257];
        
        SimilarColor similar[256];
        int count = 0;
        
        GifColorType *c1 = &colormap->Colors[i];
        
        // Collect ALL similar colors with distances
        for (int j = 0; j < num_colors; j++) {
            if (i == j) continue;
            
            GifColorType *c2 = &colormap->Colors[j];
            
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

static size_t get_file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return (size_t)st.st_size;
    }
    return 0;
}

// Check if extension contains GIFLITE marker
static bool is_giflite_extension(ExtensionBlock *ext) {
    // Check Application Extension (0xFF) - original GIFLITE format
    if (ext->Function == APPLICATION_EXT_FUNC_CODE) {
        if (ext->ByteCount >= 8 && memcmp(ext->Bytes, "GIFLITE", 7) == 0) {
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

// giflib stores a logical extension as one block with the extension function
// followed by zero or more CONTINUE_EXT_FUNC_CODE blocks. Write the whole
// chain under a single extension introducer and terminate it only once.
static bool write_extension_blocks(
    FILE *fp,
    ExtensionBlock *blocks,
    int block_count,
    bool ignore_giflite_header
) {
    int i = 0;

    while (i < block_count) {
        ExtensionBlock *first = &blocks[i];

        // A continuation without a preceding extension cannot be represented
        // as a valid GIF extension stream.
        if (first->Function == CONTINUE_EXT_FUNC_CODE) {
            return false;
        }

        bool skip = ignore_giflite_header && is_giflite_extension(first);
        if (!skip) {
            uint8_t intro[2] = {0x21, (uint8_t)first->Function};
            if (fwrite(intro, 1, sizeof(intro), fp) != sizeof(intro)) {
                return false;
            }
        }

        do {
            ExtensionBlock *block = &blocks[i];
            if (block->ByteCount < 0 || (block->ByteCount > 0 && !block->Bytes)) {
                return false;
            }

            if (!skip) {
                size_t remaining = (size_t)block->ByteCount;
                const uint8_t *data = block->Bytes;

                while (remaining > 0) {
                    size_t chunk = remaining > 255 ? 255 : remaining;
                    uint8_t block_size = (uint8_t)chunk;
                    if (fwrite(&block_size, 1, 1, fp) != 1 ||
                        fwrite(data, 1, chunk, fp) != chunk) {
                        return false;
                    }
                    data += chunk;
                    remaining -= chunk;
                }
            }

            i++;
        } while (i < block_count && blocks[i].Function == CONTINUE_EXT_FUNC_CODE);

        if (!skip) {
            uint8_t terminator = 0;
            if (fwrite(&terminator, 1, 1, fp) != 1) {
                return false;
            }
        }
    }

    return true;
}

static bool extension_blocks_require_gif89(ExtensionBlock *blocks, int block_count) {
    for (int i = 0; i < block_count; i++) {
        int function = blocks[i].Function;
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
static int required_lzw_code_size(const SavedImage *frame, int palette_bits) {
    size_t pixel_count = (size_t)frame->ImageDesc.Width * frame->ImageDesc.Height;
    uint8_t max_index = 0;

    for (size_t i = 0; i < pixel_count; i++) {
        if (frame->RasterBits[i] > max_index) {
            max_index = frame->RasterBits[i];
        }
    }

    int code_size = palette_bits < 2 ? 2 : palette_bits;
    while (code_size < 8 && max_index >= (1u << code_size)) {
        code_size++;
    }
    return code_size;
}

// Check if GIF has GIFLITE header (in global or per-image extensions)
static bool has_giflite_header(GifFileType *gif) {
    // Check global extensions
    for (int i = 0; i < gif->ExtensionBlockCount; i++) {
        if (is_giflite_extension(&gif->ExtensionBlocks[i])) {
            return true;
        }
    }
    // Check per-image extensions (libgif may store comments there)
    for (int img = 0; img < gif->ImageCount; img++) {
        SavedImage *frame = &gif->SavedImages[img];
        for (int i = 0; i < frame->ExtensionBlockCount; i++) {
            if (is_giflite_extension(&frame->ExtensionBlocks[i])) {
                return true;
            }
        }
    }
    return false;
}

GifliteError gif_info(const char *path, GifStats *stats) {
    int error = 0;
    GifFileType *gif = DGifOpenFileName(path, &error);
    
    if (!gif) {
        return GIFLITE_ERR_FILE_OPEN;
    }
    
    if (DGifSlurp(gif) != GIF_OK) {
        DGifCloseFile(gif, &error);
        return GIFLITE_ERR_INVALID_GIF;
    }
    
    if (stats) {
        stats->original_size = get_file_size(path);
        stats->compressed_size = 0;
        stats->width = gif->SWidth;
        stats->height = gif->SHeight;
        stats->num_frames = gif->ImageCount;
        stats->color_depth = gif->SColorMap ? gif->SColorMap->BitsPerPixel : 8;
    }
    
    DGifCloseFile(gif, &error);
    return GIFLITE_OK;
}

// Write GIF file manually with custom LZW compression
static GifliteError write_gif_with_custom_lzw(
    const char *output_path,
    GifFileType *in_gif,
    const GifCompressOptions *opts,
    size_t original_size
) {
    FILE *fp = fopen(output_path, "wb");
    if (!fp) {
        return GIFLITE_ERR_FILE_OPEN;
    }
    
    // GIF Header - preserve original version unless we're adding GIF89 features
    const char *version = DGifGetGifVersion(in_gif);
    if (!version) {
        version = "GIF89a";  // Default if unknown
    }
    
    // Check if we need GIF89a
    bool need_gif89 = false;
    
    // If adding GIFLITE header (comment extension), need GIF89a
    if (opts->add_header) {
        need_gif89 = true;
    }
    
    // Check for existing GIF89 extensions
    for (int i = 0; i < in_gif->ImageCount && !need_gif89; i++) {
        SavedImage *frame = &in_gif->SavedImages[i];
        need_gif89 = extension_blocks_require_gif89(
            frame->ExtensionBlocks, frame->ExtensionBlockCount);
    }
    if (!need_gif89) {
        need_gif89 = extension_blocks_require_gif89(
            in_gif->ExtensionBlocks, in_gif->ExtensionBlockCount);
    }
    
    if (need_gif89 && strcmp(version, "GIF87a") == 0) {
        version = "GIF89a";
    }
    
    fwrite(version, 1, 6, fp);
    
    // Logical Screen Descriptor
    uint8_t lsd[7];
    lsd[0] = in_gif->SWidth & 0xFF;
    lsd[1] = (in_gif->SWidth >> 8) & 0xFF;
    lsd[2] = in_gif->SHeight & 0xFF;
    lsd[3] = (in_gif->SHeight >> 8) & 0xFF;
    
    // Packed byte: Global Color Table Flag, Color Resolution, Sort Flag, Size
    uint8_t packed = 0;
    int gct_size = 0;
    if (in_gif->SColorMap) {
        packed |= 0x80;  // Global color table flag
        packed |= ((in_gif->SColorResolution - 1) & 0x07) << 4;
        // Calculate color table size code
        int colors = in_gif->SColorMap->ColorCount;
        while ((1 << (gct_size + 1)) < colors) gct_size++;
        packed |= gct_size & 0x07;
    }
    lsd[4] = packed;
    lsd[5] = in_gif->SBackGroundColor;
    lsd[6] = 0;  // Pixel aspect ratio (0 = not specified)
    fwrite(lsd, 1, 7, fp);
    
    // Global Color Table
    if (in_gif->SColorMap) {
        int table_size = 1 << (gct_size + 1);
        for (int i = 0; i < table_size; i++) {
            if (i < in_gif->SColorMap->ColorCount) {
                uint8_t rgb[3] = {
                    in_gif->SColorMap->Colors[i].Red,
                    in_gif->SColorMap->Colors[i].Green,
                    in_gif->SColorMap->Colors[i].Blue
                };
                fwrite(rgb, 1, 3, fp);
            } else {
                uint8_t rgb[3] = {0, 0, 0};
                fwrite(rgb, 1, 3, fp);
            }
        }
    }
    
    // Process each image
    for (int img_idx = 0; img_idx < in_gif->ImageCount; img_idx++) {
        SavedImage *frame = &in_gif->SavedImages[img_idx];
        
        // Write extension chains preceding this frame (GCE, application data,
        // comments, etc.).
        if (!write_extension_blocks(fp, frame->ExtensionBlocks,
                                    frame->ExtensionBlockCount,
                                    opts->ignore_header)) {
            fclose(fp);
            return GIFLITE_ERR_FILE_WRITE;
        }
        
        // Add GIFLITE Application Extension AFTER other extensions (like original)
        // Only add on first frame
        if (opts->add_header && img_idx == 0) {
            uint8_t app_ext[3] = {0x21, 0xFF, 0x0B};  // Extension, App label, block size 11
            fwrite(app_ext, 1, 3, fp);
            fwrite(GIFLITE_APP_ID, 1, 8, fp);  // App identifier
            fwrite(GIFLITE_AUTH, 1, 3, fp);     // Auth code
            // Sub-block: 06 02 0a <original_size_lo> <original_size_hi> 00 00
            // Original GIFLITE stores file size in little-endian 16-bit
            uint8_t method_data[7] = {
                0x06, 0x02, 0x0A, 
                (uint8_t)(original_size & 0xFF),
                (uint8_t)((original_size >> 8) & 0xFF),
                0x00, 0x00
            };
            fwrite(method_data, 1, 7, fp);
            uint8_t terminator = 0;
            fwrite(&terminator, 1, 1, fp);
        }
        
        // Image Descriptor
        uint8_t img_sep = 0x2C;
        fwrite(&img_sep, 1, 1, fp);
        
        uint8_t img_desc[9];
        img_desc[0] = frame->ImageDesc.Left & 0xFF;
        img_desc[1] = (frame->ImageDesc.Left >> 8) & 0xFF;
        img_desc[2] = frame->ImageDesc.Top & 0xFF;
        img_desc[3] = (frame->ImageDesc.Top >> 8) & 0xFF;
        img_desc[4] = frame->ImageDesc.Width & 0xFF;
        img_desc[5] = (frame->ImageDesc.Width >> 8) & 0xFF;
        img_desc[6] = frame->ImageDesc.Height & 0xFF;
        img_desc[7] = (frame->ImageDesc.Height >> 8) & 0xFF;
        
        uint8_t img_packed = 0;
        int lct_size = 0;
        if (frame->ImageDesc.ColorMap) {
            img_packed |= 0x80;  // Local color table flag
            int colors = frame->ImageDesc.ColorMap->ColorCount;
            while ((1 << (lct_size + 1)) < colors) lct_size++;
            img_packed |= lct_size & 0x07;
        }
        // Preserve interlace flag from original image
        if (frame->ImageDesc.Interlace) {
            img_packed |= 0x40;
        }
        img_desc[8] = img_packed;
        fwrite(img_desc, 1, 9, fp);
        
        // Local Color Table
        if (frame->ImageDesc.ColorMap) {
            int table_size = 1 << (lct_size + 1);
            for (int i = 0; i < table_size; i++) {
                if (i < frame->ImageDesc.ColorMap->ColorCount) {
                    uint8_t rgb[3] = {
                        frame->ImageDesc.ColorMap->Colors[i].Red,
                        frame->ImageDesc.ColorMap->Colors[i].Green,
                        frame->ImageDesc.ColorMap->Colors[i].Blue
                    };
                    fwrite(rgb, 1, 3, fp);
                } else {
                    uint8_t rgb[3] = {0, 0, 0};
                    fwrite(rgb, 1, 3, fp);
                }
            }
        }
        
        // Determine color depth for LZW
        int color_bits;
        if (frame->ImageDesc.ColorMap) {
            color_bits = frame->ImageDesc.ColorMap->BitsPerPixel;
        } else if (in_gif->SColorMap) {
            color_bits = in_gif->SColorMap->BitsPerPixel;
        } else {
            color_bits = 8;
        }
        
        // LZW Minimum Code Size. Palette depth alone is insufficient for some
        // optimized animations; include the largest actual raster index.
        uint8_t min_code_size = (uint8_t)required_lzw_code_size(frame, color_bits);
        fwrite(&min_code_size, 1, 1, fp);
        
        // Compress pixel data with our LZW
        size_t pixel_count = (size_t)frame->ImageDesc.Width * frame->ImageDesc.Height;
        
        // Get colormap
        ColorMapObject *colormap = frame->ImageDesc.ColorMap ? 
                                   frame->ImageDesc.ColorMap : in_gif->SColorMap;
        
        // Create pixel buffer
        uint8_t *optimized_pixels = malloc(pixel_count);
        if (!optimized_pixels) {
            fclose(fp);
            return GIFLITE_ERR_MEMORY;
        }
        
        // giflib de-interlaces on read, so we need to re-interlace for output
        if (frame->ImageDesc.Interlace) {
            reinterlace_pixels(optimized_pixels, frame->RasterBits, 
                               frame->ImageDesc.Width, frame->ImageDesc.Height);
        } else {
            memcpy(optimized_pixels, frame->RasterBits, pixel_count);
        }
        
        LzwOptions lzw_opts = lzw_default_options(min_code_size);
        lzw_opts.method = opts->method;
        lzw_opts.reset_interval = opts->reset_interval;
        
        // For methods 1-3: Apply pixel preprocessing AND build similarity table
        // Combined approach: preprocess to extend runs + LZW fallback for additional gains
        LzwSimilarityTable sim_table = {0};
        uint8_t *similarity_data = NULL;
        
        if (opts->method >= LZW_METHOD_1 && opts->method <= LZW_METHOD_3 && colormap) {
            MethodParams params = get_method_params(opts->method);
            if (params.threshold > 0) {
                // NO preprocessing - LZW fallback does the right substitutions
                // (changes to any similar color in dictionary, not just prev)
                
                // Build similarity table for LZW fallback
                similarity_data = malloc(256 * 257);  // 1 count + up to 256 indices per color
                if (similarity_data) {
                    memset(similarity_data, 0, 256 * 257);
                    build_similarity_table(similarity_data, colormap, &params);
                    sim_table.table = similarity_data;
                    sim_table.num_colors = colormap->ColorCount;
                    sim_table.param1 = params.param1;
                    sim_table.param2 = params.param2;
                    
                    // Build palette for on-the-fly similarity check
                    sim_table.palette = malloc(256 * sizeof(LzwColor));
                    if (sim_table.palette) {
                        for (int c = 0; c < colormap->ColorCount && c < 256; c++) {
                            sim_table.palette[c].r = colormap->Colors[c].Red;
                            sim_table.palette[c].g = colormap->Colors[c].Green;
                            sim_table.palette[c].b = colormap->Colors[c].Blue;
                        }
                    }
                    lzw_opts.similarity = &sim_table;
                }
            }
        }
        
        // Setup lossy options for method 4
        LzwLossyOptions lossy_opts = {0};
        if (opts->method == LZW_METHOD_4 && colormap) {
            lossy_opts.quality = opts->quality;
            lossy_opts.palette_size = colormap->ColorCount;
            lossy_opts.transparent_index = -1;
            
            // Find transparent index from Graphics Control Extension
            for (int ext_idx = 0; ext_idx < frame->ExtensionBlockCount; ext_idx++) {
                ExtensionBlock *ext = &frame->ExtensionBlocks[ext_idx];
                if (ext->Function == GRAPHICS_EXT_FUNC_CODE && ext->ByteCount >= 4) {
                    if (ext->Bytes[0] & 0x01) {  // Transparent flag
                        lossy_opts.transparent_index = ext->Bytes[3];
                    }
                }
            }
            
            // Build palette array
            lossy_opts.palette = malloc(256 * sizeof(LzwColor));
            if (lossy_opts.palette) {
                for (int i = 0; i < colormap->ColorCount && i < 256; i++) {
                    lossy_opts.palette[i].r = colormap->Colors[i].Red;
                    lossy_opts.palette[i].g = colormap->Colors[i].Green;
                    lossy_opts.palette[i].b = colormap->Colors[i].Blue;
                }
                lzw_opts.lossy = &lossy_opts;
            }
        }
        
        LzwResult compressed = lzw_compress(optimized_pixels, pixel_count, &lzw_opts);
        free(optimized_pixels);
        free(similarity_data);
        free(sim_table.palette);
        free(lossy_opts.palette);
        
        if (compressed.error != GIFLITE_OK) {
            fclose(fp);
            return compressed.error;
        }
        
        // Write compressed data as sub-blocks (max 255 bytes each)
        size_t pos = 0;
        while (pos < compressed.size) {
            size_t chunk = compressed.size - pos;
            if (chunk > 255) chunk = 255;
            uint8_t block_size = (uint8_t)chunk;
            fwrite(&block_size, 1, 1, fp);
            fwrite(compressed.data + pos, 1, chunk, fp);
            pos += chunk;
        }
        
        // Block terminator
        uint8_t terminator = 0;
        fwrite(&terminator, 1, 1, fp);
        
        lzw_result_free(&compressed);
    }

    // DGifSlurp stores extensions after the final image on GifFileType rather
    // than on SavedImage. Preserve those as well.
    if (!write_extension_blocks(fp, in_gif->ExtensionBlocks,
                                in_gif->ExtensionBlockCount,
                                opts->ignore_header)) {
        fclose(fp);
        return GIFLITE_ERR_FILE_WRITE;
    }
    
    // GIF Trailer
    uint8_t trailer = 0x3B;
    fwrite(&trailer, 1, 1, fp);
    
    fclose(fp);
    return GIFLITE_OK;
}

GifliteError gif_compress(
    const char *input_path,
    const char *output_path,
    const GifCompressOptions *opts,
    GifStats *stats_out
) {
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
    
    size_t original_size = get_file_size(input_path);
    
    // Check if already compressed - skip unless -i specified
    if (!opts->ignore_header && has_giflite_header(in_gif)) {
        DGifCloseFile(in_gif, &error);
        return GIFLITE_SKIPPED;
    }
    
    // Write output with our custom LZW
    GifliteError result = write_gif_with_custom_lzw(output_path, in_gif, opts, original_size);
    
    if (result != GIFLITE_OK) {
        DGifCloseFile(in_gif, &error);
        return result;
    }
    
    // Get output size
    size_t compressed_size = get_file_size(output_path);
    
    // Fill stats
    if (stats_out) {
        stats_out->original_size = original_size;
        stats_out->compressed_size = compressed_size;
        stats_out->width = in_gif->SWidth;
        stats_out->height = in_gif->SHeight;
        stats_out->num_frames = in_gif->ImageCount;
        stats_out->color_depth = in_gif->SColorMap ? in_gif->SColorMap->BitsPerPixel : 8;
    }
    
    DGifCloseFile(in_gif, &error);
    return result;
}
