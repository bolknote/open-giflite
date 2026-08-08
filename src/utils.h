#ifndef GIFLITE_UTILS_H
#define GIFLITE_UTILS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

// Error codes
typedef enum {
    GIFLITE_OK = 0,
    GIFLITE_SKIPPED,        // File skipped (already compressed)
    GIFLITE_ERR_MEMORY,
    GIFLITE_ERR_FILE_OPEN,
    GIFLITE_ERR_FILE_READ,
    GIFLITE_ERR_FILE_WRITE,
    GIFLITE_ERR_INVALID_GIF,
    GIFLITE_ERR_LZW_DECODE,
    GIFLITE_ERR_LZW_ENCODE,
} GifliteError;

// Get error message string
const char* giflite_error_string(GifliteError err);

// Checked file output. Data is written to a temporary file in the target
// directory and becomes visible only after flush, fsync, close, and rename all
// succeed. atomic_file_abort() is safe to call after any failed operation.
typedef struct {
    FILE *stream;
    char *temp_path;
    char *target_path;
} AtomicFile;

GifliteError atomic_file_open(AtomicFile *file, const char *target_path);
GifliteError atomic_file_commit(AtomicFile *file);
void atomic_file_abort(AtomicFile *file);
bool write_all(FILE *stream, const void *data, size_t size);
bool copy_stream(FILE *source, FILE *destination);

// Dynamic buffer for building output
typedef struct {
    uint8_t *data;
    size_t size;
    size_t capacity;
} Buffer;

Buffer* buffer_create(size_t initial_capacity);
void buffer_free(Buffer *buf);
bool buffer_append(Buffer *buf, const uint8_t *data, size_t len);
bool buffer_append_byte(Buffer *buf, uint8_t byte);
void buffer_clear(Buffer *buf);

// Bit stream for reading/writing variable-length codes
typedef struct {
    Buffer *buffer;
    uint32_t bit_buffer;
    int bit_count;
} BitWriter;

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t byte_pos;
    uint32_t bit_buffer;
    int bit_count;
} BitReader;

BitWriter* bitwriter_create(void);
void bitwriter_free(BitWriter *bw);
bool bitwriter_write_bits(BitWriter *bw, uint32_t value, int num_bits);
bool bitwriter_flush(BitWriter *bw);
Buffer* bitwriter_get_buffer(BitWriter *bw);

BitReader* bitreader_create(const uint8_t *data, size_t size);
void bitreader_free(BitReader *br);
int bitreader_read_bits(BitReader *br, int num_bits);  // Returns -1 on error

#endif // GIFLITE_UTILS_H
