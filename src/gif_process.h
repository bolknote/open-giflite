#ifndef GIFLITE_GIF_PROCESS_H
#define GIFLITE_GIF_PROCESS_H

#include "utils.h"
#include "lzw.h"
#include <stddef.h>

// GIF processing statistics
typedef struct {
    size_t original_size;
    size_t compressed_size;
    int width;
    int height;
    int num_frames;
    int color_depth;
} GifStats;

// Method parameters for GIFLITE compression methods
// threshold = param1 * 2 + param2
// Method 0: param1=0, param2=0   -> threshold=0  (disabled)
// Method 1: param1=8, param2=32  -> threshold=48 (most aggressive)
// Method 2: param1=4, param2=16  -> threshold=24 (moderate)
// Method 3: param1=2, param2=8   -> threshold=12 (most conservative)
typedef struct {
    int param1;      // Individual color channel threshold
    int param2;      // Additional threshold component
    int threshold;   // Combined threshold = param1*2 + param2
} MethodParams;

// Get method parameters for a given method (0-3)
MethodParams get_method_params(int method);

// Options for GIF compression
typedef struct {
    bool verbose;           // Print per-frame diagnostics to stderr
    int method;             // LZW compression method (0-4)
    int quality;            // Quality for lossy mode (method 4), 0-100, default 100
    bool add_header;        // Add GIFLITE Application Extension
    bool ignore_header;     // Ignore existing GIFLITE header
    bool preserve_metadata; // Keep comment metadata; functional extensions stay
    int reset_interval;     // LZW clear code defer: 1=GIFLITE original, 0=immediate
} GifCompressOptions;

// Create default options
GifCompressOptions gif_default_options(void);

// Compress a GIF file using optimized LZW
// Returns GIFLITE_OK on success
GifliteError gif_compress(
    const char *input_path,
    const char *output_path,
    const GifCompressOptions *opts,
    GifStats *stats_out  // Optional, can be NULL
);

// Get info about a GIF file without compressing
GifliteError gif_info(const char *path, GifStats *stats);

// Remove GIFLITE Application/legacy Comment Extensions without recompressing.
// Input and output may name the same file; replacement is atomic.
GifliteError gif_filter_header(const char *input_path, const char *output_path);

#endif // GIFLITE_GIF_PROCESS_H
