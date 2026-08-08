#include "utils.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

static void atomic_file_clear(AtomicFile *file) {
    file->stream = NULL;
    file->temp_path = NULL;
    file->target_path = NULL;
}

void atomic_file_abort(AtomicFile *file) {
    if (!file) return;

    if (file->stream) {
        fclose(file->stream);
        file->stream = NULL;
    }
    if (file->temp_path) {
        unlink(file->temp_path);
    }
    free(file->temp_path);
    free(file->target_path);
    atomic_file_clear(file);
}

GifliteError atomic_file_open(AtomicFile *file, const char *target_path) {
    static const char suffix[] = ".tmp.XXXXXX";

    if (!file) {
        return GIFLITE_ERR_FILE_WRITE;
    }
    atomic_file_clear(file);
    if (!target_path || !*target_path) return GIFLITE_ERR_FILE_WRITE;

    size_t target_length = strlen(target_path);
    if (target_length > SIZE_MAX - sizeof(suffix)) {
        return GIFLITE_ERR_MEMORY;
    }

    file->target_path = strdup(target_path);
    file->temp_path = malloc(target_length + sizeof(suffix));
    if (!file->target_path || !file->temp_path) {
        atomic_file_abort(file);
        return GIFLITE_ERR_MEMORY;
    }
    memcpy(file->temp_path, target_path, target_length);
    memcpy(file->temp_path + target_length, suffix, sizeof(suffix));

    struct stat target_stat;
    bool target_exists = false;
    if (lstat(target_path, &target_stat) == 0) {
        // Atomic replacement is defined only for regular files. Refusing
        // directories, devices, FIFOs, and symlinks avoids silently replacing
        // a filesystem object with a regular file.
        if (!S_ISREG(target_stat.st_mode)) {
            atomic_file_abort(file);
            return GIFLITE_ERR_FILE_WRITE;
        }
        target_exists = true;
    } else if (errno != ENOENT) {
        atomic_file_abort(file);
        return GIFLITE_ERR_FILE_WRITE;
    }

    int descriptor = mkstemp(file->temp_path);
    if (descriptor < 0) {
        atomic_file_abort(file);
        return GIFLITE_ERR_FILE_WRITE;
    }

    // Replacing an existing regular file must not silently change its mode.
    // For a new file, recreate the unique name with mode 0666 so the kernel
    // applies the process umask just as fopen("wb") would.
    if (target_exists) {
        if (fchmod(descriptor, target_stat.st_mode & 0777) != 0) {
            close(descriptor);
            atomic_file_abort(file);
            return GIFLITE_ERR_FILE_WRITE;
        }
    } else {
        int close_result = close(descriptor);
        int unlink_result = unlink(file->temp_path);
        if (close_result != 0 || unlink_result != 0) {
            atomic_file_abort(file);
            return GIFLITE_ERR_FILE_WRITE;
        }
        descriptor = open(file->temp_path, O_CREAT | O_EXCL | O_RDWR, 0666);
        if (descriptor < 0) {
            atomic_file_abort(file);
            return GIFLITE_ERR_FILE_WRITE;
        }
    }

    int descriptor_flags = fcntl(descriptor, F_GETFD);
    if (descriptor_flags < 0 ||
        fcntl(descriptor, F_SETFD, descriptor_flags | FD_CLOEXEC) != 0) {
        close(descriptor);
        atomic_file_abort(file);
        return GIFLITE_ERR_FILE_WRITE;
    }

    file->stream = fdopen(descriptor, "wb");
    if (!file->stream) {
        close(descriptor);
        atomic_file_abort(file);
        return GIFLITE_ERR_FILE_WRITE;
    }
    return GIFLITE_OK;
}

GifliteError atomic_file_commit(AtomicFile *file) {
    if (!file || !file->stream || !file->temp_path || !file->target_path) {
        return GIFLITE_ERR_FILE_WRITE;
    }

    bool failed = fflush(file->stream) != 0;
    int descriptor = fileno(file->stream);
    if (!failed) {
        while (fsync(descriptor) != 0) {
            if (errno == EINTR) continue;
            failed = true;
            break;
        }
    }
    if (fclose(file->stream) != 0) {
        failed = true;
    }
    file->stream = NULL;

    if (!failed && rename(file->temp_path, file->target_path) != 0) {
        failed = true;
    }

    if (failed) {
        atomic_file_abort(file);
        return GIFLITE_ERR_FILE_WRITE;
    }

    free(file->temp_path);
    free(file->target_path);
    atomic_file_clear(file);
    return GIFLITE_OK;
}

bool write_all(FILE *stream, const void *data, size_t size) {
    if (!stream || (size > 0 && !data)) return false;

    const uint8_t *bytes = data;
    size_t written = 0;
    while (written < size) {
        size_t count = fwrite(bytes + written, 1, size - written, stream);
        if (count == 0) return false;
        written += count;
    }
    return true;
}

bool copy_stream(FILE *source, FILE *destination) {
    if (!source || !destination) return false;

    uint8_t buffer[16384];
    while (true) {
        size_t count = fread(buffer, 1, sizeof(buffer), source);
        if (count > 0 && !write_all(destination, buffer, count)) {
            return false;
        }
        if (count < sizeof(buffer)) {
            return feof(source) && !ferror(source);
        }
    }
}

// Buffer implementation
Buffer* buffer_create(size_t initial_capacity) {
    Buffer *buf = malloc(sizeof(Buffer));
    if (!buf) return NULL;

    if (initial_capacity == 0) initial_capacity = 1;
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
    if (!buf || needed > SIZE_MAX - buf->size) return false;
    size_t required = buf->size + needed;
    if (required <= buf->capacity) return true;

    size_t new_capacity = buf->capacity * 2;
    if (new_capacity < buf->capacity) new_capacity = SIZE_MAX;
    while (new_capacity < required) {
        if (new_capacity > SIZE_MAX / 2) {
            new_capacity = SIZE_MAX;
            break;
        }
        new_capacity *= 2;
    }
    if (new_capacity < required) return false;

    uint8_t *new_data = realloc(buf->data, new_capacity);
    if (!new_data) return false;
    
    buf->data = new_data;
    buf->capacity = new_capacity;
    return true;
}

bool buffer_append(Buffer *buf, const uint8_t *data, size_t len) {
    if (!buf || (len > 0 && !data)) return false;
    if (!buffer_grow(buf, len)) return false;
    if (len > 0) memcpy(buf->data + buf->size, data, len);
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
    if (!bw || num_bits <= 0 || num_bits > 24 || bw->bit_count > 31 - num_bits) {
        return false;
    }
    // Add bits to buffer (LSB first for GIF LZW)
    uint32_t mask = (1u << num_bits) - 1u;
    bw->bit_buffer |= ((value & mask) << bw->bit_count);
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
    if (!bw) return false;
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
    return bw ? bw->buffer : NULL;
}

// BitReader implementation
BitReader* bitreader_create(const uint8_t *data, size_t size) {
    if (!data && size > 0) return NULL;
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
    if (!br || num_bits <= 0 || num_bits > 24) return -1;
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
