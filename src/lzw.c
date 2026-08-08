#include "lzw.h"
#include <stdlib.h>
#include <string.h>

// ============================================================================
// Lossy LZW Support (inspired by gifsicle --lossy)
// ============================================================================

// Color distance calculation (squared Euclidean in RGB space)
static inline uint32_t color_distance(const LzwColor *a, const LzwColor *b) {
    int dr = (int)a->r - (int)b->r;
    int dg = (int)a->g - (int)b->g;
    int db = (int)a->b - (int)b->b;
    return (uint32_t)(dr * dr + dg * dg + db * db);
}

// Pre-computed color distance matrix (256x256)
typedef struct {
    uint32_t *distances;  // [i * 256 + j] = distance between color i and j
    uint32_t max_distance; // Maximum allowed distance for substitution
    int transparent;       // Transparent color index (-1 if none)
} ColorDistanceMatrix;

static ColorDistanceMatrix* create_distance_matrix(const LzwLossyOptions *lossy) {
    ColorDistanceMatrix *cdm = malloc(sizeof(ColorDistanceMatrix));
    if (!cdm) return NULL;

    cdm->distances = malloc(256 * 256 * sizeof(uint32_t));
    if (!cdm->distances) {
        free(cdm);
        return NULL;
    }
    
    cdm->transparent = lossy->transparent_index;
    
    // Quality 100 = no loss (max_distance = 0)
    // Quality 0 = maximum loss (max_distance = large)
    // Scale: quality 80 gives good results with visible compression
    int loss = 100 - lossy->quality;
    // Convert to squared distance threshold
    // At loss=20 (quality 80), allow colors within ~15 RGB units
    cdm->max_distance = (uint32_t)(loss * loss * 3);
    
    // Pre-compute all pairwise distances
    for (int i = 0; i < lossy->palette_size; i++) {
        for (int j = 0; j <= i; j++) {
            uint32_t dist = color_distance(&lossy->palette[i], &lossy->palette[j]);
            cdm->distances[i * 256 + j] = dist;
            cdm->distances[j * 256 + i] = dist;
        }
        // Fill rest with max distance
        for (int j = lossy->palette_size; j < 256; j++) {
            cdm->distances[i * 256 + j] = UINT32_MAX;
            cdm->distances[j * 256 + i] = UINT32_MAX;
        }
    }
    
    return cdm;
}

static void free_distance_matrix(ColorDistanceMatrix *cdm) {
    if (cdm) {
        free(cdm->distances);
        free(cdm);
    }
}

// Error diffusion state for lossy encoding
typedef struct {
    int32_t r, g, b;  // Accumulated error
} ErrorState;

// Check if substituting 'actual' for 'expected' is acceptable
static inline bool is_acceptable_substitution(
    const ColorDistanceMatrix *cdm,
    const LzwLossyOptions *lossy,
    uint8_t expected, 
    uint8_t actual,
    const ErrorState *error
) {
    // Exact match is always OK
    if (expected == actual) return true;
    
    // Never substitute transparency
    if (expected == cdm->transparent || actual == cdm->transparent) return false;
    
    // Check basic distance
    uint32_t dist = cdm->distances[expected * 256 + actual];
    if (dist > cdm->max_distance) return false;
    
    // Check with error diffusion: would this substitution cause too much cumulative error?
    if (error->r != 0 || error->g != 0 || error->b != 0) {
        const LzwColor *exp_color = &lossy->palette[expected];
        const LzwColor *act_color = &lossy->palette[actual];
        
        // Adjusted expected color (with error diffusion)
        int adj_r = (int)exp_color->r + (error->r * 3 / 4);
        int adj_g = (int)exp_color->g + (error->g * 3 / 4);
        int adj_b = (int)exp_color->b + (error->b * 3 / 4);
        
        // Distance from adjusted expected to actual
        int dr = adj_r - (int)act_color->r;
        int dg = adj_g - (int)act_color->g;
        int db = adj_b - (int)act_color->b;
        uint32_t adj_dist = (uint32_t)(dr * dr + dg * dg + db * db);
        
        if (adj_dist > cdm->max_distance) return false;
    }
    
    return true;
}

// Update error state after a substitution
static inline void update_error(
    ErrorState *error,
    const LzwLossyOptions *lossy,
    uint8_t expected,
    uint8_t actual
) {
    const LzwColor *exp_color = &lossy->palette[expected];
    const LzwColor *act_color = &lossy->palette[actual];
    
    // Floyd-Steinberg style: propagate 3/4 of the error
    error->r = ((int)exp_color->r - (int)act_color->r) + (error->r * 3 / 4);
    error->g = ((int)exp_color->g - (int)act_color->g) + (error->g * 3 / 4);
    error->b = ((int)exp_color->b - (int)act_color->b) + (error->b * 3 / 4);
    
    // Clamp to prevent runaway error
    if (error->r > 127) error->r = 127;
    if (error->r < -127) error->r = -127;
    if (error->g > 127) error->g = 127;
    if (error->g < -127) error->g = -127;
    if (error->b > 127) error->b = 127;
    if (error->b < -127) error->b = -127;
}

// LZW dictionary entry
typedef struct {
    int prefix;      // Previous code (-1 for single chars)
    uint8_t suffix;  // Last byte of this code's string
    int length;      // Total string length
} DictEntry;

// Hash table for fast prefix+suffix lookup (6029 slots)
// Hash seed = (suffix * 256 + prefix) % 6029
// For root symbols: seed = i * 256 - 1 (16-bit wrap), prefix = 0xFFFF (sentinel)
#define HASH_SIZE 6029
#define HASH(prefix, suffix) (((uint32_t)(suffix) * 256 + (uint16_t)(prefix)) % HASH_SIZE)
#define HASH_ROOT(i) ((uint16_t)((uint16_t)(i) * 256 - 1) % HASH_SIZE)
#define ROOT_PREFIX 0xFFFF  // Sentinel for root symbols

LzwOptions lzw_default_options(int color_bits) {
    if (color_bits < 2) color_bits = 2;
    if (color_bits > 8) color_bits = 8;
    LzwOptions opts = {
        .min_code_size = color_bits,
        .method = LZW_METHOD_1,
        .lossy = NULL,
        .similarity = NULL,
        .reset_interval = 1,
    };
    return opts;
}

// Get the string for a code and write it to output buffer (in reverse)
static int dict_get_string(DictEntry *dict, int code, uint8_t *out, int max_len) {
    int len = 0;
    while (code >= 0 && len < max_len) {
        out[len++] = dict[code].suffix;
        code = dict[code].prefix;
    }
    return len;
}

// Initialize LZW dictionary with root symbols [0..clear_code-1]
// Each root symbol has prefix=0xFFFF, suffix=i, code=i, seed=i*256-1
static void init_dictionary(DictEntry *dict, int *hash_table, int clear_code) {
    memset(hash_table, -1, HASH_SIZE * sizeof(int));
    
    for (int i = 0; i < clear_code; i++) {
        dict[i].prefix = ROOT_PREFIX;
        dict[i].suffix = (uint8_t)i;
        dict[i].length = 1;
        
        // Add to hash table with GIFLITE's root seed formula: i * 256 - 1
        uint32_t hash = HASH_ROOT(i);
        while (hash_table[hash] != -1) {
            hash = (hash + 1) % HASH_SIZE;
        }
        hash_table[hash] = i;
    }
}

// Find code in hash table
static int find_code(const DictEntry *dict, const int *hash_table,
                     int prefix, uint8_t suffix) {
    uint32_t hash = HASH(prefix, suffix);
    
    for (int j = 0; j < HASH_SIZE; j++) {
        int idx = (int)((hash + (uint32_t)j) % HASH_SIZE);
        int code = hash_table[idx];
        if (code == -1) return -1;
        if (dict[code].prefix == prefix && dict[code].suffix == suffix) {
            return code;
        }
    }
    return -1;
}

// Find code with similarity fallback (GIFLITE algorithm)
// If [prefix, suffix] not found, try [prefix, similar[i]] for each similar color
// Returns found code and sets *out_suffix to the actual suffix used
static int find_code_with_similarity(
    const DictEntry *dict,
    const int *hash_table,
    int prefix, 
    uint8_t suffix,
    const LzwSimilarityTable *sim,
    uint8_t *out_suffix
) {
    // First try exact match
    int code = find_code(dict, hash_table, prefix, suffix);
    if (code >= 0) {
        *out_suffix = suffix;
        return code;
    }
    
    // No similarity table - no fallback
    if (!sim || !sim->table || suffix >= sim->num_colors) {
        return -1;
    }
    
    // GIFLITE algorithm: use only the pre-built table with at most 8 colors.
    const uint8_t *entry = &sim->table[suffix * 257];
    int count = entry[0] > 8 ? 8 : entry[0];

    for (int i = 0; i < count; i++) {
        uint8_t similar_idx = entry[1 + i];
        if (similar_idx >= sim->num_colors) continue;
        code = find_code(dict, hash_table, prefix, similar_idx);
        if (code >= 0) {
            *out_suffix = similar_idx;
            return code;
        }
    }
    
    return -1;
}

// Add code to hash table
static void add_to_hash(int *hash_table, int prefix, uint8_t suffix, int code) {
    uint32_t hash = HASH(prefix, suffix);
    while (hash_table[hash] != -1) {
        hash = (hash + 1) % HASH_SIZE;
    }
    hash_table[hash] = code;
}

// GIFLITE uses reset_interval to defer clear_code when dictionary is full
// Default reset_interval=1 means: when full, wait 1 more code before clear
// This can improve compression by allowing one more match attempt

// Core compression routine with GIF-compatible LZW timing and GIFLITE similarity fallback
// Key insight: decoder's dictionary is one entry behind encoder's
// So we track decoder's effective next_code for code_size decisions
// When similarity table is provided, substitutes similar colors for better compression
static LzwResult lzw_compress_internal(const uint8_t *data, size_t size, 
                                        const LzwOptions *opts, LzwStats *stats) {
    LzwResult result = {0};
    const LzwSimilarityTable *similarity =
        opts && opts->method >= LZW_METHOD_1 && opts->method <= LZW_METHOD_3
        ? opts->similarity
        : NULL;

    if (!data || size == 0 || !opts ||
        opts->min_code_size < 2 || opts->min_code_size > 8 ||
        opts->reset_interval < 0 ||
        (similarity && similarity->table &&
         (similarity->num_colors < 1 || similarity->num_colors > 256))) {
        result.error = GIFLITE_ERR_LZW_ENCODE;
        return result;
    }
    
    int min_code_size = opts->min_code_size;
    int clear_code = 1 << min_code_size;
    int end_code = clear_code + 1;

    for (size_t i = 0; i < size; i++) {
        if (data[i] >= clear_code) {
            result.error = GIFLITE_ERR_LZW_ENCODE;
            return result;
        }
    }
    
    DictEntry *dict = calloc(LZW_MAX_CODES, sizeof(DictEntry));
    int *hash_table = malloc(HASH_SIZE * sizeof(int));
    
    if (!dict || !hash_table) {
        free(dict);
        free(hash_table);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    BitWriter *bw = bitwriter_create();
    if (!bw) {
        free(dict);
        free(hash_table);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    // Initialize
    int next_code = end_code + 1;
    int code_size = min_code_size + 1;
    int max_code = (1 << code_size);
    init_dictionary(dict, hash_table, clear_code);
    
    // reset_interval controls deferred clear when dictionary is full
    // reset_interval=0 means immediate clear (our implementation)
    int reset_interval = opts->reset_interval;
    int block_countdown = 0;
    
    // Write initial clear code
    if (!bitwriter_write_bits(bw, (uint32_t)clear_code, code_size)) {
        result.error = GIFLITE_ERR_MEMORY;
        goto cleanup;
    }
    
    int clear_count = 1;
    int current_code = data[0];
    
    for (size_t i = 1; i < size; i++) {
        uint8_t next_byte = data[i];
        
        // Use similarity fallback if available (GIFLITE algorithm)
        uint8_t actual_suffix = next_byte;
        int found_code = find_code_with_similarity(dict, hash_table, current_code, next_byte,
                                                    similarity, &actual_suffix);
        
        if (found_code >= 0) {
            current_code = found_code;
        } else {
            // Check deferred clear BEFORE emit, if current_code is a literal
            if (block_countdown > 0 && current_code < clear_code) {
                block_countdown--;
                if (block_countdown == 0) {
                    if (!bitwriter_write_bits(bw, (uint32_t)clear_code, code_size)) {
                        result.error = GIFLITE_ERR_MEMORY;
                        goto cleanup;
                    }
                    clear_count++;
                    next_code = end_code + 1;
                    code_size = min_code_size + 1;
                    max_code = (1 << code_size);
                    init_dictionary(dict, hash_table, clear_code);
                }
            }
            
            // Output current code
            if (!bitwriter_write_bits(bw, (uint32_t)current_code, code_size)) {
                result.error = GIFLITE_ERR_MEMORY;
                goto cleanup;
            }
            
            // Code size growth logic:
            // if (mask < next_code) { code_size++; if (code_size < 13) mask = (1<<code_size)-1; }
            // Note: code_size++ is UNCONDITIONAL when mask < next_code!
            if (next_code > max_code - 1) {
                code_size++;
                if (code_size < LZW_MAX_CODE_SIZE + 1) {  // < 13
                    max_code = (1 << code_size);
                }
            }
            
            // If code_size < 13, add dictionary entry
            if (code_size < LZW_MAX_CODE_SIZE + 1) {  // < 13
                dict[next_code].prefix = current_code;
                dict[next_code].suffix = actual_suffix;
                dict[next_code].length = dict[current_code].length + 1;
                add_to_hash(hash_table, current_code, actual_suffix, next_code);
                next_code++;
            } else {
                // code_size == 13, revert to 12
                code_size--;
                if (reset_interval == 0) {
                    if (!bitwriter_write_bits(bw, (uint32_t)clear_code, code_size)) {
                        result.error = GIFLITE_ERR_MEMORY;
                        goto cleanup;
                    }
                    clear_count++;
                    next_code = end_code + 1;
                    code_size = min_code_size + 1;
                    max_code = (1 << code_size);
                    init_dictionary(dict, hash_table, clear_code);
                } else if (block_countdown == 0) {
                    block_countdown = reset_interval;
                }
            }
            
            current_code = actual_suffix;
        }
    }
    
    // Output final code
    if (!bitwriter_write_bits(bw, (uint32_t)current_code, code_size) ||
        !bitwriter_write_bits(bw, (uint32_t)end_code, code_size) ||
        !bitwriter_flush(bw)) {
        result.error = GIFLITE_ERR_MEMORY;
        goto cleanup;
    }
    
    const Buffer *buf = bitwriter_get_buffer(bw);
    result.data = malloc(buf->size);
    if (result.data) {
        memcpy(result.data, buf->data, buf->size);
        result.size = buf->size;
        result.error = GIFLITE_OK;
    } else {
        result.error = GIFLITE_ERR_MEMORY;
    }
    
    if (stats && result.error == GIFLITE_OK) {
        stats->input_size = size;
        stats->output_size = result.size;
        stats->clear_code_count = clear_count;
        stats->compression_ratio = (double)size / (double)result.size;
    }
    
cleanup:
    bitwriter_free(bw);
    free(hash_table);
    free(dict);
    
    return result;
}

// ============================================================================
// Method 4: Lossy LZW Compression (gifsicle-style)
// ============================================================================

// Extended dictionary entry for lossy mode
typedef struct {
    int prefix;
    uint8_t suffix;
    int length;
    ErrorState error;      // Accumulated error at this node
    uint32_t total_error;  // Total accumulated squared error
} LossyDictEntry;

// Find best matching code in lossy mode
// Returns the best code found, or -1 if no acceptable match
static int find_code_lossy(
    const LossyDictEntry *dict,
    const int *hash_table,
    const ColorDistanceMatrix *cdm,
    const LzwLossyOptions *lossy,
    int prefix,
    uint8_t expected_suffix,
    const ErrorState *current_error,
    ErrorState *result_error,
    uint32_t *result_total_error
) {
    int best_code = -1;
    uint32_t best_score = UINT32_MAX;
    ErrorState best_error = {0, 0, 0};
    
    // Try exact match first
    uint32_t hash = HASH(prefix, expected_suffix);
    for (int j = 0; j < HASH_SIZE; j++) {
        int idx = (int)((hash + (uint32_t)j) % HASH_SIZE);
        int code = hash_table[idx];
        if (code == -1) break;
        if (dict[code].prefix == prefix && dict[code].suffix == expected_suffix) {
            // Exact match - best possible
            *result_error = *current_error;
            *result_total_error = dict[code].total_error;
            return code;
        }
    }
    
    // Try fuzzy matches - scan all entries with same prefix
    // This is O(n) but necessary for lossy matching
    for (int code = 0; code < LZW_MAX_CODES; code++) {
        if (dict[code].length == 0) continue;  // Empty entry
        if (dict[code].prefix != prefix) continue;
        
        uint8_t actual_suffix = dict[code].suffix;
        
        if (is_acceptable_substitution(cdm, lossy, expected_suffix, actual_suffix, current_error)) {
            // Calculate score: prefer lower total error and longer matches
            uint32_t dist = cdm->distances[expected_suffix * 256 + actual_suffix];
            uint32_t score = dict[code].total_error + dist;
            
            // Prefer longer matches (subtract bonus)
            if (dict[code].length > 1) {
                uint32_t length_bonus = (uint32_t)dict[code].length * 10u;
                score = score > length_bonus ? score - length_bonus : 0;
            }
            
            if (score < best_score) {
                best_score = score;
                best_code = code;
                
                // Calculate new error state
                best_error = *current_error;
                if (expected_suffix != actual_suffix) {
                    update_error(&best_error, lossy, expected_suffix, actual_suffix);
                }
            }
        }
    }
    
    if (best_code >= 0) {
        *result_error = best_error;
        *result_total_error = dict[best_code].total_error + 
                              cdm->distances[expected_suffix * 256 + dict[best_code].suffix];
    }
    
    return best_code;
}

// Lossy LZW compression
static LzwResult lzw_compress_lossy(const uint8_t *data, size_t size, 
                                     const LzwOptions *opts, LzwStats *stats) {
    LzwResult result = {0};
    
    if (!data || size == 0 || !opts || !opts->lossy ||
        opts->min_code_size < 2 || opts->min_code_size > 8 ||
        opts->reset_interval < 0 ||
        opts->lossy->quality < 0 || opts->lossy->quality > 100 ||
        !opts->lossy->palette || opts->lossy->palette_size < 1 ||
        opts->lossy->palette_size > 256 ||
        opts->lossy->transparent_index < -1 ||
        opts->lossy->transparent_index > 255) {
        result.error = GIFLITE_ERR_LZW_ENCODE;
        return result;
    }

    int clear_code = 1 << opts->min_code_size;
    for (size_t i = 0; i < size; i++) {
        if (data[i] >= clear_code ||
            (data[i] >= opts->lossy->palette_size &&
             data[i] != opts->lossy->transparent_index)) {
            result.error = GIFLITE_ERR_LZW_ENCODE;
            return result;
        }
    }

    // At quality 100 no substitution is permitted. Use the proven fast path
    // instead of paying the experimental lossy encoder's O(dictionary) search
    // cost for a stream that must be byte-for-byte lossless after decoding.
    if (opts->lossy->quality == 100) {
        LzwOptions lossless_options = *opts;
        lossless_options.method = LZW_METHOD_0;
        lossless_options.lossy = NULL;
        return lzw_compress_internal(data, size, &lossless_options, stats);
    }
    
    // Create color distance matrix
    ColorDistanceMatrix *cdm = create_distance_matrix(opts->lossy);
    if (!cdm) {
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    int min_code_size = opts->min_code_size;
    int end_code = clear_code + 1;
    
    LossyDictEntry *dict = calloc(LZW_MAX_CODES, sizeof(LossyDictEntry));
    int *hash_table = malloc(HASH_SIZE * sizeof(int));
    
    if (!dict || !hash_table) {
        free(dict);
        free(hash_table);
        free_distance_matrix(cdm);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    BitWriter *bw = bitwriter_create();
    if (!bw) {
        free(dict);
        free(hash_table);
        free_distance_matrix(cdm);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    // Initialize dictionary
    int next_code = end_code + 1;
    int code_size = min_code_size + 1;
    int max_code = (1 << code_size);
    
    for (int i = 0; i < clear_code; i++) {
        dict[i].prefix = -1;
        dict[i].suffix = (uint8_t)i;
        dict[i].length = 1;
        dict[i].error = (ErrorState){0, 0, 0};
        dict[i].total_error = 0;
    }
    memset(hash_table, -1, HASH_SIZE * sizeof(int));
    
    int decoder_next = next_code;
    bool first_code_after_clear = true;
    
    // Write initial clear code
    if (!bitwriter_write_bits(bw, (uint32_t)clear_code, code_size)) {
        result.error = GIFLITE_ERR_MEMORY;
        goto cleanup;
    }
    int clear_count = 1;
    
    int current_code = data[0];
    ErrorState current_error = {0, 0, 0};
    uint32_t current_total_error = 0;
    
    for (size_t i = 1; i < size; i++) {
        uint8_t next_byte = data[i];
        
        ErrorState new_error;
        uint32_t new_total_error;
        
        int found_code = find_code_lossy(dict, hash_table, cdm, opts->lossy,
                                          current_code, next_byte, 
                                          &current_error, &new_error, &new_total_error);
        
        if (found_code >= 0) {
            current_code = found_code;
            current_error = new_error;
            current_total_error = new_total_error;
        } else {
            // Output current code
            if (!bitwriter_write_bits(bw, (uint32_t)current_code, code_size)) {
                result.error = GIFLITE_ERR_MEMORY;
                goto cleanup;
            }
            
            bool do_clear = next_code >= LZW_MAX_CODES;
            
            if (do_clear) {
                if (!bitwriter_write_bits(bw, (uint32_t)clear_code, code_size)) {
                    result.error = GIFLITE_ERR_MEMORY;
                    goto cleanup;
                }
                clear_count++;
                
                next_code = end_code + 1;
                decoder_next = next_code;
                code_size = min_code_size + 1;
                max_code = (1 << code_size);
                
                // Reinitialize dictionary
                for (int j = 0; j < clear_code; j++) {
                    dict[j].prefix = -1;
                    dict[j].suffix = (uint8_t)j;
                    dict[j].length = 1;
                    dict[j].error = (ErrorState){0, 0, 0};
                    dict[j].total_error = 0;
                }
                for (int j = clear_code; j < LZW_MAX_CODES; j++) {
                    dict[j].length = 0;
                }
                memset(hash_table, -1, HASH_SIZE * sizeof(int));
                first_code_after_clear = true;
                current_total_error = 0;
            } else if (next_code < LZW_MAX_CODES) {
                // Add new dictionary entry
                dict[next_code].prefix = current_code;
                dict[next_code].suffix = next_byte;
                dict[next_code].length = dict[current_code].length + 1;
                dict[next_code].error = current_error;
                dict[next_code].total_error = current_total_error;
                
                // Add to hash table
                uint32_t h = HASH(current_code, next_byte);
                while (hash_table[h] != -1) h = (h + 1) % HASH_SIZE;
                hash_table[h] = next_code;
                
                next_code++;
                
                if (!first_code_after_clear) {
                    decoder_next++;
                    if (decoder_next == max_code && code_size < LZW_MAX_CODE_SIZE) {
                        code_size++;
                        max_code = (1 << code_size);
                    }
                }
                first_code_after_clear = false;
            }
            
            current_code = next_byte;
            current_error = (ErrorState){0, 0, 0};
            current_total_error = 0;
        }
    }
    
    // Output final code
    if (!bitwriter_write_bits(bw, (uint32_t)current_code, code_size) ||
        !bitwriter_write_bits(bw, (uint32_t)end_code, code_size) ||
        !bitwriter_flush(bw)) {
        result.error = GIFLITE_ERR_MEMORY;
        goto cleanup;
    }
    
    const Buffer *buf = bitwriter_get_buffer(bw);
    result.data = malloc(buf->size);
    if (result.data) {
        memcpy(result.data, buf->data, buf->size);
        result.size = buf->size;
        result.error = GIFLITE_OK;
    } else {
        result.error = GIFLITE_ERR_MEMORY;
    }
    
    if (stats && result.error == GIFLITE_OK) {
        stats->input_size = size;
        stats->output_size = result.size;
        stats->clear_code_count = clear_count;
        stats->compression_ratio = (double)size / (double)result.size;
    }
    
cleanup:
    bitwriter_free(bw);
    free(hash_table);
    free(dict);
    free_distance_matrix(cdm);
    
    return result;
}

LzwResult lzw_compress(const uint8_t *data, size_t size, const LzwOptions *opts) {
    return lzw_compress_with_stats(data, size, opts, NULL);
}

LzwResult lzw_compress_with_stats(const uint8_t *data, size_t size, 
                                   const LzwOptions *opts, LzwStats *stats) {
    if (stats) memset(stats, 0, sizeof(*stats));
    LzwResult invalid = {.error = GIFLITE_ERR_LZW_ENCODE};
    if (!opts || opts->method < LZW_METHOD_0 || opts->method > LZW_METHOD_4) {
        return invalid;
    }
    if (opts->method == LZW_METHOD_4) {
        return lzw_compress_lossy(data, size, opts, stats);
    }
    return lzw_compress_internal(data, size, opts, stats);
}

LzwResult lzw_decompress(const uint8_t *data, size_t size, int min_code_size) {
    LzwResult result = {0};
    
    if (!data || size == 0 || min_code_size < 2 || min_code_size > 8) {
        result.error = GIFLITE_ERR_LZW_DECODE;
        return result;
    }
    
    int clear_code = 1 << min_code_size;
    int end_code = clear_code + 1;
    
    DictEntry *dict = calloc(LZW_MAX_CODES, sizeof(DictEntry));
    if (!dict) {
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    Buffer *output = buffer_create(size < 1024 ? 1024 : size);
    if (!output) {
        free(dict);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    uint8_t *temp = malloc(LZW_MAX_CODES);
    if (!temp) {
        buffer_free(output);
        free(dict);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    BitReader *br = bitreader_create(data, size);
    if (!br) {
        free(temp);
        buffer_free(output);
        free(dict);
        result.error = GIFLITE_ERR_MEMORY;
        return result;
    }
    
    // Initialize dictionary
    int next_code = end_code + 1;
    int code_size = min_code_size + 1;
    int max_code = (1 << code_size);
    
    for (int i = 0; i < clear_code; i++) {
        dict[i].prefix = -1;
        dict[i].suffix = (uint8_t)i;
        dict[i].length = 1;
    }
    
    int prev_code = -1;
    bool saw_initial_clear = false;
    while (true) {
        int code = bitreader_read_bits(br, code_size);
        if (code < 0) {
            result.error = GIFLITE_ERR_LZW_DECODE;
            goto cleanup;
        }
        
        if (code == clear_code) {
            saw_initial_clear = true;
            next_code = end_code + 1;
            code_size = min_code_size + 1;
            max_code = (1 << code_size);
            prev_code = -1;
            continue;
        }

        if (!saw_initial_clear) {
            result.error = GIFLITE_ERR_LZW_DECODE;
            goto cleanup;
        }
        
        if (code == end_code) {
            break;
        }

        if (prev_code < 0 && code >= clear_code) {
            result.error = GIFLITE_ERR_LZW_DECODE;
            goto cleanup;
        }
        
        uint8_t first_byte;
        
        if (code < next_code) {
            if (code < 0 || dict[code].length <= 0 ||
                dict[code].length > LZW_MAX_CODES) {
                result.error = GIFLITE_ERR_LZW_DECODE;
                goto cleanup;
            }
            int len = dict_get_string(dict, code, temp, LZW_MAX_CODES);
            if (len != dict[code].length) {
                result.error = GIFLITE_ERR_LZW_DECODE;
                goto cleanup;
            }
            first_byte = temp[len - 1];
            
            for (int i = len - 1; i >= 0; i--) {
                if (!buffer_append_byte(output, temp[i])) {
                    result.error = GIFLITE_ERR_MEMORY;
                    goto cleanup;
                }
            }
        } else if (code == next_code) {
            if (prev_code < 0 || dict[prev_code].length <= 0 ||
                dict[prev_code].length > LZW_MAX_CODES) {
                result.error = GIFLITE_ERR_LZW_DECODE;
                goto cleanup;
            }
            int len = dict_get_string(dict, prev_code, temp, LZW_MAX_CODES);
            if (len != dict[prev_code].length) {
                result.error = GIFLITE_ERR_LZW_DECODE;
                goto cleanup;
            }
            first_byte = temp[len - 1];
            
            for (int i = len - 1; i >= 0; i--) {
                if (!buffer_append_byte(output, temp[i])) {
                    result.error = GIFLITE_ERR_MEMORY;
                    goto cleanup;
                }
            }
            if (!buffer_append_byte(output, first_byte)) {
                result.error = GIFLITE_ERR_MEMORY;
                goto cleanup;
            }
        } else {
            result.error = GIFLITE_ERR_LZW_DECODE;
            goto cleanup;
        }
        
        // Add to dictionary
        if (prev_code >= 0 && next_code < LZW_MAX_CODES) {
            dict[next_code].prefix = prev_code;
            dict[next_code].suffix = first_byte;
            dict[next_code].length = dict[prev_code].length + 1;
            next_code++;
        }
        
        prev_code = code;
        
        // Increase code_size for NEXT read if we hit threshold
        if (next_code == max_code && code_size < LZW_MAX_CODE_SIZE) {
            code_size++;
            max_code = (1 << code_size);
        }
    }
    
    result.data = malloc(output->size > 0 ? output->size : 1);
    if (result.data) {
        memcpy(result.data, output->data, output->size);
        result.size = output->size;
        result.error = GIFLITE_OK;
    } else {
        result.error = GIFLITE_ERR_MEMORY;
    }
    
cleanup:
    bitreader_free(br);
    free(temp);
    buffer_free(output);
    free(dict);
    
    return result;
}

void lzw_result_free(LzwResult *result) {
    if (!result) return;
    free(result->data);
    result->data = NULL;
    result->size = 0;
}
