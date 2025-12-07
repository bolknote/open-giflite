#ifndef GIFLITE_LZW_H
#define GIFLITE_LZW_H

#include "utils.h"

// LZW constants for GIF
#define LZW_MAX_CODE_SIZE 12
#define LZW_MAX_CODES (1 << LZW_MAX_CODE_SIZE)  // 4096

// Compression methods (matching original GIFLITE -m option)
// Higher method number = LESS compression, MORE quality preservation
typedef enum {
    LZW_METHOD_0 = 0,  // No optimization: just LZW repack (pixel-perfect)
    LZW_METHOD_1 = 1,  // Maximum compression: threshold=48 (most color merging)
    LZW_METHOD_2 = 2,  // Medium compression: threshold=24
    LZW_METHOD_3 = 3,  // Minimum compression: threshold=12 (best quality)
    LZW_METHOD_4 = 4,  // Lossy LZW: fuzzy matching during encoding (gifsicle-style)
} LzwMethod;

// Color for lossy mode (RGB)
typedef struct {
    uint8_t r, g, b;
} LzwColor;

// Lossy mode options
typedef struct {
    int quality;           // 0-100, higher = better quality, less compression
    LzwColor *palette;     // Color palette (256 colors max)
    int palette_size;      // Number of colors in palette
    int transparent_index; // Transparent color index (-1 if none)
} LzwLossyOptions;

// Similarity options for GIFLITE-style optimization (methods 1-3)
// When LZW can't find [prefix, suffix], it tries [prefix, similar[i]]
typedef struct {
    uint8_t *table;        // 256 * 9 bytes (NULL = disabled)
    int num_colors;        // Number of palette colors
    LzwColor *palette;     // Palette for on-the-fly similarity check
    int param1, param2;    // Similarity thresholds
} LzwSimilarityTable;

// LZW compression result
typedef struct {
    uint8_t *data;
    size_t size;
    GifliteError error;
} LzwResult;

// LZW compression options
typedef struct {
    int min_code_size;       // Usually 2-8 for GIF (based on color depth)
    LzwMethod method;        // Compression method (0-4)
    LzwLossyOptions *lossy;  // Lossy options (for method 4), NULL otherwise
    LzwSimilarityTable *similarity;  // Similarity table (for methods 1-3), NULL otherwise
    int reset_interval;      // Deferred clear: 0=immediate, 1=GIFLITE default
} LzwOptions;

// Create default options
LzwOptions lzw_default_options(int color_bits);

// Compress data using LZW
// Returns result with compressed data (caller must free result.data)
LzwResult lzw_compress(const uint8_t *data, size_t size, const LzwOptions *opts);

// Decompress LZW data
// Returns result with decompressed data (caller must free result.data)
LzwResult lzw_decompress(const uint8_t *data, size_t size, int min_code_size);

// Free result data
void lzw_result_free(LzwResult *result);

// For testing: get compression ratio stats
typedef struct {
    size_t input_size;
    size_t output_size;
    int clear_code_count;
    double compression_ratio;
} LzwStats;

LzwResult lzw_compress_with_stats(const uint8_t *data, size_t size, 
                                   const LzwOptions *opts, LzwStats *stats);

#endif // GIFLITE_LZW_H
