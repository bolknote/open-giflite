#include "utils.h"
#include <stdlib.h>
#include <string.h>

const char* giflite_error_string(GifliteError err) {
    switch (err) {
        case GIFLITE_OK:           return "Success";
        case GIFLITE_SKIPPED:      return "File skipped";
        case GIFLITE_ERR_MEMORY:   return "Out of memory";
        case GIFLITE_ERR_FILE_OPEN: return "Cannot open file";
        case GIFLITE_ERR_FILE_READ: return "Error reading file";
        case GIFLITE_ERR_FILE_WRITE: return "Error writing file";
        case GIFLITE_ERR_INVALID_GIF: return "Invalid GIF file";
        case GIFLITE_ERR_LZW_DECODE: return "LZW decode error";
        case GIFLITE_ERR_LZW_ENCODE: return "LZW encode error";
        default: return "Unknown error";
    }
}

// Buffer implementation
Buffer* buffer_create(size_t initial_capacity) {
    Buffer *buf = malloc(sizeof(Buffer));
    if (!buf) return NULL;
    
    buf->data = malloc(initial_capacity);
    if (!buf->data) {
        free(buf);
        return NULL;
    }
    
    buf->size = 0;
    buf->capacity = initial_capacity;
    return buf;
}

void buffer_free(Buffer *buf) {
    if (buf) {
        free(buf->data);
        free(buf);
    }
}

static bool buffer_grow(Buffer *buf, size_t needed) {
    if (buf->size + needed <= buf->capacity) return true;
    
    size_t new_capacity = buf->capacity * 2;
    while (new_capacity < buf->size + needed) {
        new_capacity *= 2;
    }
    
    uint8_t *new_data = realloc(buf->data, new_capacity);
    if (!new_data) return false;
    
    buf->data = new_data;
    buf->capacity = new_capacity;
    return true;
}

bool buffer_append(Buffer *buf, const uint8_t *data, size_t len) {
    if (!buffer_grow(buf, len)) return false;
    memcpy(buf->data + buf->size, data, len);
    buf->size += len;
    return true;
}

bool buffer_append_byte(Buffer *buf, uint8_t byte) {
    return buffer_append(buf, &byte, 1);
}

void buffer_clear(Buffer *buf) {
    buf->size = 0;
}

// BitWriter implementation
BitWriter* bitwriter_create(void) {
    BitWriter *bw = malloc(sizeof(BitWriter));
    if (!bw) return NULL;
    
    bw->buffer = buffer_create(4096);
    if (!bw->buffer) {
        free(bw);
        return NULL;
    }
    
    bw->bit_buffer = 0;
    bw->bit_count = 0;
    return bw;
}

void bitwriter_free(BitWriter *bw) {
    if (bw) {
        buffer_free(bw->buffer);
        free(bw);
    }
}

bool bitwriter_write_bits(BitWriter *bw, uint32_t value, int num_bits) {
    // Add bits to buffer (LSB first for GIF LZW)
    bw->bit_buffer |= (value << bw->bit_count);
    bw->bit_count += num_bits;
    
    // Flush complete bytes
    while (bw->bit_count >= 8) {
        if (!buffer_append_byte(bw->buffer, (uint8_t)(bw->bit_buffer & 0xFF))) {
            return false;
        }
        bw->bit_buffer >>= 8;
        bw->bit_count -= 8;
    }
    
    return true;
}

bool bitwriter_flush(BitWriter *bw) {
    // Write remaining bits (if any)
    if (bw->bit_count > 0) {
        if (!buffer_append_byte(bw->buffer, (uint8_t)(bw->bit_buffer & 0xFF))) {
            return false;
        }
        bw->bit_buffer = 0;
        bw->bit_count = 0;
    }
    return true;
}

Buffer* bitwriter_get_buffer(BitWriter *bw) {
    return bw->buffer;
}

// BitReader implementation
BitReader* bitreader_create(const uint8_t *data, size_t size) {
    BitReader *br = malloc(sizeof(BitReader));
    if (!br) return NULL;
    
    br->data = data;
    br->size = size;
    br->byte_pos = 0;
    br->bit_buffer = 0;
    br->bit_count = 0;
    return br;
}

void bitreader_free(BitReader *br) {
    free(br);
}

int bitreader_read_bits(BitReader *br, int num_bits) {
    // Fill bit buffer with more bytes as needed
    while (br->bit_count < num_bits) {
        if (br->byte_pos >= br->size) {
            return -1;  // End of data
        }
        br->bit_buffer |= ((uint32_t)br->data[br->byte_pos++] << br->bit_count);
        br->bit_count += 8;
    }
    
    // Extract requested bits (LSB first)
    uint32_t result = br->bit_buffer & ((1u << num_bits) - 1);
    br->bit_buffer >>= num_bits;
    br->bit_count -= num_bits;
    
    return (int)result;
}

