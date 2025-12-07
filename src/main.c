#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <strings.h>
#include <ctype.h>
#include <glob.h>
#include <sys/stat.h>
#include <utime.h>
#include <time.h>
#include <libgen.h>
#include <unistd.h>
#include <dirent.h>
#include <termios.h>
#include "gif_process.h"
#include "lzw.h"
#include "utils.h"

// Read single character without waiting for Enter (like DOS getch)
static int getch_nowait(void) {
    struct termios old_term, new_term;
    int ch;
    
    tcgetattr(STDIN_FILENO, &old_term);
    new_term = old_term;
    new_term.c_lflag &= ~(ICANON | ECHO);  // Disable canonical mode and echo
    tcsetattr(STDIN_FILENO, TCSANOW, &new_term);
    
    ch = getchar();
    
    tcsetattr(STDIN_FILENO, TCSANOW, &old_term);  // Restore terminal
    return ch;
}

// Version matching original GIFLITE
#define VERSION_MAJOR 2
#define VERSION_MINOR 10

// Exit codes matching original GIFLITE
#define EXIT_SUCCESS_CODE 0
#define EXIT_FATAL_ERROR 1
#define EXIT_RECOVERABLE_ERROR 2

// Maximum files to process
#define MAX_FILES 4096
#define MAX_LINE_LENGTH 1024

typedef struct {
    char **files;
    int count;
    int capacity;
} FileList;

typedef struct {
    // Original GIFLITE flags (from GIFLITE.EXE help screen)
    bool no_backup;         // -b = no backup .BAK file of the original
    bool filter_header;     // -f = filter out the GIFLITE header
    bool no_header;         // -h = do not insert the GIFLITE header to output file
    bool ignore_header;     // -i = ignore GIFLITE header in the original
    bool no_log;            // -l = no usage log to GIFLITE.USE
    bool overwrite;         // -o = overwrite output if it exists
    bool statistics;        // -s = statistics on usage log
    bool update_time;       // -u = update file time/date to current time/date
    int method;             // -m[0,1,2,3] = use method (default is 1)
    const char *exclude_file;  // -@ExcludeListFile
    bool text_mode;         // -t = text mode only, no graphic display (ignored, always text mode)
    int quality;            // -Q[0-100] for lossy mode (method 4)
    const char *output_path;   // Output file or directory
} Options;

// Global statistics for -s option
typedef struct {
    int files_count;
    size_t total_original;
    size_t total_compressed;
} UsageStats;

static void print_usage(void) {
    printf("GIFLITE (tm)  GIF Compressor  Version %d.%02d\n", VERSION_MAJOR, VERSION_MINOR);
    printf("Copyright (c) 1992-1995  White River Software.  All Rights Reserved.\n");
    printf("Recreated 2025 by Evgeny Stepanischev (from testing original & analyzing output)\n\n");
    printf("Usage: GIFLITE [options] [GifFile[.GIF]]|[@ListFile] [OutFile[.GIF]]|[OutPath]\n");
    printf("Options are:\n");
    // Original GIFLITE flags (exactly as in GIFLITE.EXE)
    printf("  -b = no backup .BAK file of the original\n");
    printf("  -f = filter out the GIFLITE header\n");
    printf("  -h = do not insert the GIFLITE header to output file\n");
    printf("  -i = ignore GIFLITE header in the original\n");
    printf("  -l = no usage log to GIFLITE.USE\n");
    printf("  -o = overwrite output if it exists\n");
    printf("  -s = statistics on usage log\n");
    printf("  -u = update file time/date to current time/date\n");
    printf("  -m[0,1,2,3] = use method 0, 1, 2 or 3 (default is 1)\n");
    printf("       0 = no optimization (pixel-perfect, just LZW repack)\n");
    printf("       1 = maximum compression (most color merging)\n");
    printf("       2 = medium compression\n");
    printf("       3 = minimum compression (best quality)\n");
    printf("  -@ExcludeListFile = exclude files specified in ExcludeListFile\n");
}

// ============================================================================
// File List Management
// ============================================================================

static void filelist_init(FileList *list) {
    list->files = NULL;
    list->count = 0;
    list->capacity = 0;
}

static void filelist_free(FileList *list) {
    for (int i = 0; i < list->count; i++) {
        free(list->files[i]);
    }
    free(list->files);
    filelist_init(list);
}

static bool filelist_add(FileList *list, const char *file) {
    if (list->count >= list->capacity) {
        int new_cap = list->capacity == 0 ? 64 : list->capacity * 2;
        char **new_files = realloc(list->files, new_cap * sizeof(char*));
        if (!new_files) return false;
        list->files = new_files;
        list->capacity = new_cap;
    }
    list->files[list->count] = strdup(file);
    if (!list->files[list->count]) return false;
    list->count++;
    return true;
}

static bool filelist_contains(FileList *list, const char *filename) {
    // Extract just the filename part for comparison
    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    
    for (int i = 0; i < list->count; i++) {
        const char *exc_base = strrchr(list->files[i], '/');
        exc_base = exc_base ? exc_base + 1 : list->files[i];
        if (strcasecmp(base, exc_base) == 0) {
            return true;
        }
    }
    return false;
}

// ============================================================================
// File Utilities
// ============================================================================

static char* add_gif_extension(const char *filename) {
    size_t len = strlen(filename);
    
    // Check if already has .gif extension
    if (len > 4 && strcasecmp(filename + len - 4, ".gif") == 0) {
        return strdup(filename);
    }
    
    // Add .gif extension
    char *result = malloc(len + 5);
    if (result) {
        strcpy(result, filename);
        strcat(result, ".gif");
    }
    return result;
}

static char* change_extension(const char *filename, const char *new_ext) {
    size_t len = strlen(filename);
    char *result = malloc(len + strlen(new_ext) + 2);
    if (!result) return NULL;
    
    strcpy(result, filename);
    
    // Find last dot
    char *dot = strrchr(result, '.');
    char *slash = strrchr(result, '/');
    
    // Make sure dot is in the filename part, not in directory
    if (dot && (!slash || dot > slash)) {
        strcpy(dot, new_ext);
    } else {
        strcat(result, new_ext);
    }
    return result;
}

static bool file_exists(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    // Only consider regular files as "existing" for overwrite prompt
    // Device files like /dev/null should not trigger overwrite warning
    return S_ISREG(st.st_mode);
}

static bool is_directory(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    return false;
}

static char* join_path(const char *dir, const char *file) {
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    
    size_t dir_len = strlen(dir);
    size_t base_len = strlen(base);
    char *result = malloc(dir_len + base_len + 2);
    if (!result) return NULL;
    
    strcpy(result, dir);
    if (dir_len > 0 && dir[dir_len-1] != '/') {
        strcat(result, "/");
    }
    strcat(result, base);
    return result;
}

// ============================================================================
// List File Parsing (@ListFile)
// ============================================================================

static bool read_list_file(const char *list_file, FileList *files) {
    FILE *f = fopen(list_file, "r");
    if (!f) {
        fprintf(stderr, "Error: Cannot open list file: %s\n", list_file);
        return false;
    }
    
    char line[MAX_LINE_LENGTH];
    while (fgets(line, sizeof(line), f)) {
        // Trim whitespace
        char *start = line;
        while (*start && isspace(*start)) start++;
        
        char *end = start + strlen(start) - 1;
        while (end > start && isspace(*end)) *end-- = '\0';
        
        if (*start == '\0' || *start == ';' || *start == '#') {
            continue;  // Empty line or comment
        }
        
        // Split by whitespace (multiple files per line allowed)
        char *token = strtok(start, " \t");
        while (token) {
            char *with_ext = add_gif_extension(token);
            if (with_ext) {
                // Handle wildcards
                if (strchr(with_ext, '*') || strchr(with_ext, '?')) {
                    glob_t glob_result;
                    if (glob(with_ext, GLOB_NOCHECK, NULL, &glob_result) == 0) {
                        for (size_t i = 0; i < glob_result.gl_pathc; i++) {
                            filelist_add(files, glob_result.gl_pathv[i]);
                        }
                        globfree(&glob_result);
                    }
                } else {
                    filelist_add(files, with_ext);
                }
                free(with_ext);
            }
            token = strtok(NULL, " \t");
        }
    }
    
    fclose(f);
    return true;
}

static bool read_exclude_file(const char *exclude_file, FileList *excludes) {
    FILE *f = fopen(exclude_file, "r");
    if (!f) {
        fprintf(stderr, "Error: Cannot open exclude file: %s\n", exclude_file);
        return false;
    }
    
    char line[MAX_LINE_LENGTH];
    while (fgets(line, sizeof(line), f)) {
        // Trim whitespace and get first word (filename only, no directory)
        char *start = line;
        while (*start && isspace(*start)) start++;
        
        // Get first word only (GIFLITE.USE format has stats after filename)
        char *end = start;
        while (*end && !isspace(*end)) end++;
        *end = '\0';
        
        if (*start == '\0') continue;
        
        // Add without extension check - compare base names only
        filelist_add(excludes, start);
    }
    
    fclose(f);
    return true;
}

// ============================================================================
// GIFLITE.USE Log File
// ============================================================================

static char* get_use_file_path(void) {
    // Check GIFLITE environment variable
    const char *giflite_env = getenv("GIFLITE");
    if (giflite_env && *giflite_env) {
        size_t len = strlen(giflite_env);
        char *path = malloc(len + 20);
        if (path) {
            strcpy(path, giflite_env);
            if (path[len-1] != '/') strcat(path, "/");
            strcat(path, "GIFLITE.USE");
            return path;
        }
    }
    
    // Default: current directory
    return strdup("GIFLITE.USE");
}

static bool write_to_use_file(const char *filename, size_t original, size_t compressed) {
    char *use_path = get_use_file_path();
    if (!use_path) return false;
    
    FILE *f = fopen(use_path, "a");
    free(use_path);
    
    if (!f) return false;
    
    // Extract just filename
    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    
    // Original GIFLITE.USE format:
    // 1.GIF         Original Size:  47K  Compressed Size:  23K  Reduced By: 51.0%
    size_t orig_k = (original + 512) / 1024;
    size_t comp_k = (compressed + 512) / 1024;
    double ratio = 100.0 * (1.0 - (double)compressed / (double)original);
    fprintf(f, "%-12s  Original Size: %3zuK  Compressed Size: %3zuK  Reduced By: %4.1f%%\n",
            base, orig_k, comp_k, ratio);
    
    fclose(f);
    return true;
}

static bool read_statistics(UsageStats *stats) {
    char *use_path = get_use_file_path();
    if (!use_path) return false;
    
    FILE *f = fopen(use_path, "r");
    free(use_path);
    
    if (!f) {
        fprintf(stderr, "Error: Cannot open GIFLITE.USE\n");
        return false;
    }
    
    stats->files_count = 0;
    stats->total_original = 0;
    stats->total_compressed = 0;
    
    char line[MAX_LINE_LENGTH];
    while (fgets(line, sizeof(line), f)) {
        // Parse: "1.GIF         Original Size:  47K  Compressed Size:  23K  Reduced By: 51.0%"
        int orig_k = 0, comp_k = 0;
        if (sscanf(line, "%*s Original Size: %dK Compressed Size: %dK", &orig_k, &comp_k) >= 2) {
            stats->files_count++;
            stats->total_original += orig_k;      // Already in KB
            stats->total_compressed += comp_k;
        }
    }
    
    fclose(f);
    return true;
}

static void print_statistics(void) {
    UsageStats stats;
    if (!read_statistics(&stats)) {
        return;
    }
    
    if (stats.files_count == 0) {
        printf("No files recorded in GIFLITE.USE\n");
        return;
    }
    
    // Original format: Total: 20 Files  Original: 551K  Compressed: 433K  Reduced By:118K (21.4%)
    size_t saved_k = stats.total_original - stats.total_compressed;
    double ratio = 100.0 * (double)saved_k / (double)stats.total_original;
    
    printf("Total: %d Files  Original: %zuK  Compressed: %zuK  Reduced By:%zuK (%.1f%%)\n",
           stats.files_count, stats.total_original, stats.total_compressed, saved_k, ratio);
}

// ============================================================================
// Backup File Creation
// ============================================================================

static bool create_backup(const char *filepath) {
    char *bak_path = change_extension(filepath, ".BAK");
    if (!bak_path) return false;
    
    // Remove existing backup
    if (file_exists(bak_path)) {
        remove(bak_path);
    }
    
    // Copy original to backup
    FILE *src = fopen(filepath, "rb");
    if (!src) {
        free(bak_path);
        return false;
    }
    
    FILE *dst = fopen(bak_path, "wb");
    if (!dst) {
        fclose(src);
        free(bak_path);
        return false;
    }
    
    char buffer[8192];
    size_t bytes;
    while ((bytes = fread(buffer, 1, sizeof(buffer), src)) > 0) {
        fwrite(buffer, 1, bytes, dst);
    }
    
    fclose(src);
    fclose(dst);
    free(bak_path);
    return true;
}

// ============================================================================
// Update File Time
// ============================================================================

static void update_file_time(const char *filepath) {
    // Set to current time
    utime(filepath, NULL);
}

// ============================================================================
// Filter GIFLITE Header (-f option)
// ============================================================================

static GifliteError filter_giflite_header(const char *input, const char *output) {
    // Read GIF, remove GIFLITE comment block, write back
    // For now, just copy and remove the GIFLITE header comment
    
    FILE *src = fopen(input, "rb");
    if (!src) return GIFLITE_ERR_FILE_OPEN;
    
    // Get file size
    fseek(src, 0, SEEK_END);
    long size = ftell(src);
    fseek(src, 0, SEEK_SET);
    
    unsigned char *data = malloc(size);
    if (!data) {
        fclose(src);
        return GIFLITE_ERR_MEMORY;
    }
    
    fread(data, 1, size, src);
    fclose(src);
    
    FILE *dst = fopen(output, "wb");
    if (!dst) {
        free(data);
        return GIFLITE_ERR_FILE_WRITE;
    }
    
    // Write header (6 bytes: GIF87a or GIF89a)
    // If filtering, change GIF89a back to GIF87a if only GIFLITE extension present
    bool has_other_extensions = false;
    bool has_giflite_comment = false;
    
    // Check for GIFLITE comment and other extensions
    size_t pos = 6;  // Skip header
    
    // Skip Logical Screen Descriptor (7 bytes) + Global Color Table
    if (pos + 7 > (size_t)size) goto write_all;
    
    unsigned char flags = data[pos + 4];
    bool has_gct = flags & 0x80;
    int gct_size = has_gct ? (3 * (1 << ((flags & 0x07) + 1))) : 0;
    pos += 7 + gct_size;
    
    // Scan through blocks
    while (pos < (size_t)size) {
        if (data[pos] == 0x21) {  // Extension block
            if (pos + 2 >= (size_t)size) break;
            unsigned char ext_type = data[pos + 1];
            
            if (ext_type == 0xFE) {  // Comment extension
                // Check if it's GIFLITE
                size_t comment_start = pos + 2;
                if (comment_start + 8 < (size_t)size && data[comment_start] >= 7) {
                    if (memcmp(&data[comment_start + 1], "GIFLITE", 7) == 0) {
                        has_giflite_comment = true;
                    } else {
                        has_other_extensions = true;
                    }
                } else {
                    has_other_extensions = true;
                }
            } else if (ext_type == 0xF9 || ext_type == 0xFF || ext_type == 0x01) {
                has_other_extensions = true;
            }
            
            // Skip extension
            pos += 2;
            while (pos < (size_t)size && data[pos] != 0) {
                pos += data[pos] + 1;
            }
            pos++;  // Skip terminator
        } else if (data[pos] == 0x2C) {  // Image descriptor
            // Skip image
            pos += 10;
            if (pos >= (size_t)size) break;
            
            flags = data[pos - 1];
            bool has_lct = flags & 0x80;
            int lct_size = has_lct ? (3 * (1 << ((flags & 0x07) + 1))) : 0;
            pos += lct_size + 1;  // Skip LCT and LZW min code size
            
            while (pos < (size_t)size && data[pos] != 0) {
                pos += data[pos] + 1;
            }
            pos++;
        } else if (data[pos] == 0x3B) {  // Trailer
            break;
        } else {
            pos++;
        }
    }
    
write_all:
    // If has GIFLITE comment but no other extensions, change to GIF87a
    if (has_giflite_comment && !has_other_extensions) {
        fwrite("GIF87a", 1, 6, dst);
    } else {
        fwrite(data, 1, 6, dst);
    }
    
    // Write rest, skipping GIFLITE comment blocks
    pos = 6;
    
    // Write Logical Screen Descriptor + Global Color Table
    flags = data[pos + 4];
    has_gct = flags & 0x80;
    gct_size = has_gct ? (3 * (1 << ((flags & 0x07) + 1))) : 0;
    fwrite(&data[pos], 1, 7 + gct_size, dst);
    pos += 7 + gct_size;
    
    // Process blocks
    while (pos < (size_t)size) {
        if (data[pos] == 0x21 && pos + 2 < (size_t)size && data[pos + 1] == 0xFE) {
            // Comment extension - check if GIFLITE
            size_t block_start = pos;
            size_t comment_data = pos + 2;
            
            bool is_giflite = false;
            if (comment_data + 8 < (size_t)size && data[comment_data] >= 7) {
                if (memcmp(&data[comment_data + 1], "GIFLITE", 7) == 0) {
                    is_giflite = true;
                }
            }
            
            // Skip to end of comment
            pos += 2;
            while (pos < (size_t)size && data[pos] != 0) {
                pos += data[pos] + 1;
            }
            pos++;  // Skip terminator
            
            if (!is_giflite) {
                fwrite(&data[block_start], 1, pos - block_start, dst);
            }
        } else if (data[pos] == 0x21) {  // Other extension
            size_t block_start = pos;
            pos += 2;
            while (pos < (size_t)size && data[pos] != 0) {
                pos += data[pos] + 1;
            }
            pos++;
            fwrite(&data[block_start], 1, pos - block_start, dst);
        } else if (data[pos] == 0x2C) {  // Image descriptor
            size_t block_start = pos;
            pos += 10;
            if (pos >= (size_t)size) break;
            
            flags = data[pos - 1];
            bool has_lct = flags & 0x80;
            int lct_size = has_lct ? (3 * (1 << ((flags & 0x07) + 1))) : 0;
            pos += lct_size + 1;
            
            while (pos < (size_t)size && data[pos] != 0) {
                pos += data[pos] + 1;
            }
            pos++;
            fwrite(&data[block_start], 1, pos - block_start, dst);
        } else if (data[pos] == 0x3B) {  // Trailer
            fwrite(&data[pos], 1, 1, dst);
            break;
        } else {
            fwrite(&data[pos], 1, 1, dst);
            pos++;
        }
    }
    
    fclose(dst);
    free(data);
    return GIFLITE_OK;
}

// ============================================================================
// Print Compression Results
// ============================================================================

static void print_file_stats(const char *input, const char *output, const GifStats *stats) {
    double ratio = 0;
    if (stats->original_size > 0) {
        ratio = 100.0 * (1.0 - (double)stats->compressed_size / (double)stats->original_size);
    }
    
    // Match original GIFLITE format:
    // Compressing: TEST/VESNA.GIF into VESNA-DEF.GIF
    // Original Size: 1339  Compressed Size: 1361  Reduced By: 0.0%
    printf("Compressing: %s into %s\n", input, output);
    printf("Original Size: %zu  Compressed Size: %zu  Reduced By: %.1f%%\n",
           stats->original_size, stats->compressed_size, ratio);
}

// ============================================================================
// Option Parsing
// ============================================================================

static bool parse_options(int argc, char *argv[], Options *opts, FileList *input_files) {
    memset(opts, 0, sizeof(Options));
    opts->method = 1;    // Default method
    opts->quality = 100; // Default quality for lossy (100 = no loss)
    
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            const char *arg = &argv[i][1];
            
            // Check for -@ExcludeListFile
            if (*arg == '@') {
                opts->exclude_file = arg + 1;
                continue;
            }
            
            while (*arg) {
                switch (*arg) {
                    // Original GIFLITE flags
                    case 'b': opts->no_backup = true; break;
                    case 'f': opts->filter_header = true; break;
                    case 'h': opts->no_header = true; break;
                    case 'i': opts->ignore_header = true; break;
                    case 'l': opts->no_log = true; break;
                    case 'o': opts->overwrite = true; break;
                    case 's': opts->statistics = true; break;
                    case 't': opts->text_mode = true; break;  // Ignored, always text mode
                    case 'u': opts->update_time = true; break;
                    case 'm':
                        arg++;
                        if (*arg >= '0' && *arg <= '4') {
                            opts->method = *arg - '0';
                        } else {
                            fprintf(stderr, "Error: -m requires method 0, 1, 2, 3, or 4\n");
                            return false;
                        }
                        break;
                    case 'Q':
                        arg++;
                        {
                            int q = 0;
                            while (*arg >= '0' && *arg <= '9') {
                                q = q * 10 + (*arg - '0');
                                arg++;
                            }
                            arg--;  // Back up one since loop will advance
                            if (q < 0) q = 0;
                            if (q > 100) q = 100;
                            opts->quality = q;
                        }
                        break;
                    default:
                        fprintf(stderr, "Error: Unknown option '-%c'\n", *arg);
                        return false;
                }
                arg++;
            }
        } else if (argv[i][0] == '@') {
            // @ListFile
            if (!read_list_file(argv[i] + 1, input_files)) {
                return false;
            }
        } else {
            // Positional argument - input file(s) or output path
            // Rule: first positional = input, second = output
            // Exception: if first is a wildcard, subsequent non-wildcards before output are also input
            
            // Check if it's a wildcard pattern
            if (strchr(argv[i], '*') || strchr(argv[i], '?')) {
                // Wildcard - expand to input files
                char *with_ext = add_gif_extension(argv[i]);
                if (with_ext) {
                    glob_t glob_result;
                    if (glob(with_ext, 0, NULL, &glob_result) == 0) {
                        for (size_t j = 0; j < glob_result.gl_pathc; j++) {
                            filelist_add(input_files, glob_result.gl_pathv[j]);
                        }
                        globfree(&glob_result);
                    }
                    free(with_ext);
                }
            } else if (is_directory(argv[i])) {
                // Directory = output directory
                opts->output_path = argv[i];
            } else if (input_files->count == 0) {
                // First non-wildcard positional = input file
                char *with_ext = add_gif_extension(argv[i]);
                if (with_ext) {
                    filelist_add(input_files, with_ext);
                    free(with_ext);
                }
            } else if (opts->output_path == NULL) {
                // Second positional = output file (don't add .gif extension)
                opts->output_path = argv[i];
            } else {
                // Additional input files
                char *with_ext = add_gif_extension(argv[i]);
                if (with_ext) {
                    filelist_add(input_files, with_ext);
                    free(with_ext);
                }
            }
        }
    }
    
    return true;
}

// ============================================================================
// Process Single File
// ============================================================================

static int process_file(const char *input_path, const char *output_path, 
                        Options *opts, FileList *excludes, bool *had_errors) {
    // Check if excluded
    if (excludes->count > 0 && filelist_contains(excludes, input_path)) {
        return 0;  // Skip silently
    }
    
    // Check input file exists
    if (!file_exists(input_path)) {
        fprintf(stderr, "Error: Cannot open file: %s\n", input_path);
        *had_errors = true;
        return EXIT_RECOVERABLE_ERROR;
    }
    
    // Determine actual output path
    char *actual_output = NULL;
    bool same_file = false;
    
    if (output_path) {
        if (is_directory(output_path)) {
            actual_output = join_path(output_path, input_path);
        } else {
            actual_output = strdup(output_path);
        }
    } else {
        // Same file
        actual_output = strdup(input_path);
        same_file = true;
    }
    
    if (!actual_output) {
        fprintf(stderr, "Error: Out of memory\n");
        *had_errors = true;
        return EXIT_FATAL_ERROR;
    }
    
    // Check if output exists and -o not specified
    if (!same_file && file_exists(actual_output) && !opts->overwrite) {
        printf("File: %s already exists.  Overwrite (y/n)? ", actual_output);
        fflush(stdout);
        
        int c;
        // Wait for y/Y/n/N only, ignore other keys
        while (1) {
            c = getch_nowait();
            if (c == 'y' || c == 'Y' || c == 'n' || c == 'N') {
                printf("%c\n", c);  // Echo the character and newline
                break;
            }
        }
        
        if (c == 'n' || c == 'N') {
            printf("Skipped.\n");
            free(actual_output);
            return 0;
        }
    }
    
    // Create backup unless -b flag is set (no backup)
    if (!opts->no_backup && same_file) {
        create_backup(input_path);
    }
    
    // For same file, use temp output
    char *temp_output = NULL;
    const char *write_path = actual_output;
    
    if (same_file) {
        temp_output = malloc(strlen(input_path) + 10);
        if (temp_output) {
            sprintf(temp_output, "%s.tmp", input_path);
            write_path = temp_output;
        }
    }
    
    GifStats stats = {0};
    GifliteError err;
    
    if (opts->filter_header) {
        // Filter mode: just remove GIFLITE header
        err = filter_giflite_header(input_path, write_path);
        if (err == GIFLITE_OK) {
            struct stat st;
            if (stat(input_path, &st) == 0) stats.original_size = st.st_size;
            if (stat(write_path, &st) == 0) stats.compressed_size = st.st_size;
        }
    } else {
        // Compress mode
        GifCompressOptions compress_opts = gif_default_options();
        compress_opts.verbose = false;
        compress_opts.method = opts->method;
        compress_opts.quality = opts->quality;
        compress_opts.add_header = !opts->no_header;
        compress_opts.ignore_header = opts->ignore_header;
        compress_opts.reset_interval = 0;
        
        err = gif_compress(input_path, write_path, &compress_opts, &stats);
    }
    
    if (err == GIFLITE_SKIPPED) {
        printf("%s is already compressed\n", input_path);
        if (temp_output) {
            remove(temp_output);
            free(temp_output);
        }
        free(actual_output);
        return EXIT_SUCCESS;  // Not an error
    }
    
    if (err != GIFLITE_OK) {
        fprintf(stderr, "Error in compressing: %s\n", input_path);
        fprintf(stderr, "%s\n", giflite_error_string(err));
        if (temp_output) {
            remove(temp_output);
            free(temp_output);
        }
        free(actual_output);
        *had_errors = true;
        return EXIT_RECOVERABLE_ERROR;
    }
    
    // Replace original with temp if same file
    if (same_file && temp_output) {
        remove(input_path);
        rename(temp_output, input_path);
        free(temp_output);
    }
    
    // Update file time if requested
    if (opts->update_time) {
        update_file_time(same_file ? input_path : actual_output);
    }
    
    // Print results (use final output path for display)
    const char *display_output = same_file ? input_path : actual_output;
    print_file_stats(input_path, display_output, &stats);
    
    // Write to log file
    if (!opts->no_log) {
        write_to_use_file(input_path, stats.original_size, stats.compressed_size);
    }
    
    free(actual_output);
    return 0;
}

// ============================================================================
// Main
// ============================================================================

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage();
        return EXIT_FATAL_ERROR;
    }
    
    Options opts;
    FileList input_files;
    FileList excludes;
    
    filelist_init(&input_files);
    filelist_init(&excludes);
    
    if (!parse_options(argc, argv, &opts, &input_files)) {
        filelist_free(&input_files);
        return EXIT_FATAL_ERROR;
    }
    
    // Statistics mode
    if (opts.statistics && input_files.count == 0) {
        print_statistics();
        filelist_free(&input_files);
        return EXIT_SUCCESS_CODE;
    }
    
    // Load exclude list
    if (opts.exclude_file) {
        read_exclude_file(opts.exclude_file, &excludes);
    }
    
    // Check for input files
    if (input_files.count == 0) {
        fprintf(stderr, "Error: No input file specified\n");
        filelist_free(&input_files);
        filelist_free(&excludes);
        return EXIT_FATAL_ERROR;
    }
    
    bool had_errors = false;
    int result = EXIT_SUCCESS_CODE;
    
    // Process files
    for (int i = 0; i < input_files.count; i++) {
        const char *output = NULL;
        
        // If single file and output specified, use it
        if (input_files.count == 1 && opts.output_path) {
            output = opts.output_path;
        } else if (opts.output_path && is_directory(opts.output_path)) {
            output = opts.output_path;
        }
        
        int file_result = process_file(input_files.files[i], output, &opts, &excludes, &had_errors);
        if (file_result > result) {
            result = file_result;
        }
    }
    
    filelist_free(&input_files);
    filelist_free(&excludes);
    
    return had_errors ? EXIT_RECOVERABLE_ERROR : EXIT_SUCCESS_CODE;
}
