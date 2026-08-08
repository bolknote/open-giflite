#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <strings.h>
#include <ctype.h>
#include <glob.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <termios.h>
#include "gif_process.h"
#include "lzw.h"
#include "utils.h"

// Read single character without waiting for Enter (like DOS getch)
static int getch_nowait(void) {
    struct termios old_term, new_term;
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &old_term) != 0) {
        return getchar();
    }

    new_term = old_term;
    new_term.c_lflag &= ~((tcflag_t)ICANON | (tcflag_t)ECHO);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &new_term) != 0) return getchar();

    int ch = getchar();
    (void)tcsetattr(STDIN_FILENO, TCSANOW, &old_term);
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
    int method;             // -m[0,1,2,3,4] = use method (default is 1)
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
    printf("  Extended: -m4 = experimental lossy LZW; -Q[0-100] = quality (default 100)\n");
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
    if (!list || !file || list->count >= MAX_FILES) return false;
    if (list->count >= list->capacity) {
        int new_cap = list->capacity == 0 ? 64 : list->capacity * 2;
        if (new_cap > MAX_FILES) new_cap = MAX_FILES;
        char **new_files = realloc(list->files, (size_t)new_cap * sizeof(char *));
        if (!new_files) return false;
        list->files = new_files;
        list->capacity = new_cap;
    }
    list->files[list->count] = strdup(file);
    if (!list->files[list->count]) return false;
    list->count++;
    return true;
}

static bool filelist_contains(const FileList *list, const char *filename) {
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
    if (len >= 4 && strcasecmp(filename + len - 4, ".gif") == 0) {
        return strdup(filename);
    }
    
    // Add .gif extension
    if (len > SIZE_MAX - 5) return NULL;
    char *result = malloc(len + 5);
    if (result) {
        strcpy(result, filename);
        strcat(result, ".gif");
    }
    return result;
}

static char* change_extension(const char *filename, const char *new_ext) {
    size_t len = strlen(filename);
    size_t extension_length = strlen(new_ext);
    if (len > SIZE_MAX - extension_length - 2) return NULL;
    char *result = malloc(len + extension_length + 2);
    if (!result) return NULL;
    
    strcpy(result, filename);
    
    // Find last dot
    char *dot = strrchr(result, '.');
    const char *slash = strrchr(result, '/');
    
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
    // Only regular files are valid input/output file candidates.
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
    if (dir_len > SIZE_MAX - base_len - 2) return NULL;
    char *result = malloc(dir_len + base_len + 2);
    if (!result) return NULL;
    
    strcpy(result, dir);
    if (dir_len > 0 && dir[dir_len-1] != '/') {
        strcat(result, "/");
    }
    strcat(result, base);
    return result;
}

static bool paths_refer_to_same_file(const char *left, const char *right) {
    if (strcmp(left, right) == 0) return true;

    struct stat left_stat;
    struct stat right_stat;
    return stat(left, &left_stat) == 0 && stat(right, &right_stat) == 0 &&
           left_stat.st_dev == right_stat.st_dev &&
           left_stat.st_ino == right_stat.st_ino;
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
    
    char *line = NULL;
    size_t line_capacity = 0;
    while (getline(&line, &line_capacity, f) >= 0) {
        // Trim whitespace
        char *start = line;
        while (*start && isspace((unsigned char)*start)) start++;

        size_t length = strlen(start);
        while (length > 0 && isspace((unsigned char)start[length - 1])) {
            start[--length] = '\0';
        }
        
        if (*start == '\0' || *start == ';' || *start == '#') {
            continue;  // Empty line or comment
        }
        
        // Split by whitespace (multiple files per line allowed)
        char *token = strtok(start, " \t");
        while (token) {
            char *with_ext = add_gif_extension(token);
            if (!with_ext) {
                free(line);
                fclose(f);
                return false;
            }
            // Handle wildcards
            if (strchr(with_ext, '*') || strchr(with_ext, '?')) {
                glob_t glob_result;
                if (glob(with_ext, GLOB_NOCHECK, NULL, &glob_result) == 0) {
                    for (size_t i = 0; i < glob_result.gl_pathc; i++) {
                        if (!filelist_add(files, glob_result.gl_pathv[i])) {
                            globfree(&glob_result);
                            free(with_ext);
                            free(line);
                            fclose(f);
                            return false;
                        }
                    }
                    globfree(&glob_result);
                }
            } else {
                if (!filelist_add(files, with_ext)) {
                    free(with_ext);
                    free(line);
                    fclose(f);
                    return false;
                }
            }
            free(with_ext);
            token = strtok(NULL, " \t");
        }
    }

    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    free(line);
    if (!ok) fprintf(stderr, "Error: Cannot read list file: %s\n", list_file);
    return ok;
}

static bool read_exclude_file(const char *exclude_file, FileList *excludes) {
    FILE *f = fopen(exclude_file, "r");
    if (!f) {
        fprintf(stderr, "Error: Cannot open exclude file: %s\n", exclude_file);
        return false;
    }
    
    char *line = NULL;
    size_t line_capacity = 0;
    while (getline(&line, &line_capacity, f) >= 0) {
        // Trim whitespace. Generated GIFLITE.USE lines are accepted directly,
        // including filenames that contain spaces.
        char *start = line;
        while (*start && isspace((unsigned char)*start)) start++;

        char *stats_marker = strstr(start, "  Original Size:");
        if (stats_marker) *stats_marker = '\0';
        size_t length = strlen(start);
        while (length > 0 && isspace((unsigned char)start[length - 1])) {
            start[--length] = '\0';
        }

        if (*start == '\0' || *start == ';' || *start == '#') continue;
        
        // Add without extension check - compare base names only
        if (!filelist_add(excludes, start)) {
            free(line);
            fclose(f);
            return false;
        }
    }
    
    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    free(line);
    if (!ok) fprintf(stderr, "Error: Cannot read exclude file: %s\n", exclude_file);
    return ok;
}

// ============================================================================
// GIFLITE.USE Log File
// ============================================================================

static char* get_use_file_path(void) {
    // Check GIFLITE environment variable
    const char *giflite_env = getenv("GIFLITE");
    if (giflite_env && *giflite_env) {
        size_t len = strlen(giflite_env);
        if (len > SIZE_MAX - 20) return NULL;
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
    size_t orig_k = original / 1024 + (original % 1024 >= 512);
    size_t comp_k = compressed / 1024 + (compressed % 1024 >= 512);
    double ratio = original > 0
        ? 100.0 * (1.0 - (double)compressed / (double)original)
        : 0.0;
    bool ok = fprintf(
        f,
        "%-12s  Original Size: %3zuK  Compressed Size: %3zuK  Reduced By: %4.1f%%\n",
        base, orig_k, comp_k, ratio) >= 0;
    if (fclose(f) != 0) ok = false;
    return ok;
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
    
    char *line = NULL;
    size_t line_capacity = 0;
    while (getline(&line, &line_capacity, f) >= 0) {
        // Parse: "1.GIF         Original Size:  47K  Compressed Size:  23K  Reduced By: 51.0%"
        size_t orig_k = 0, comp_k = 0;
        const char *statistics = strstr(line, "Original Size:");
        if (statistics &&
            sscanf(statistics, "Original Size: %zuK Compressed Size: %zuK",
                   &orig_k, &comp_k) == 2) {
            if (stats->files_count == INT_MAX ||
                orig_k > SIZE_MAX - stats->total_original ||
                comp_k > SIZE_MAX - stats->total_compressed) {
                free(line);
                fclose(f);
                return false;
            }
            stats->files_count++;
            stats->total_original += orig_k;      // Already in KB
            stats->total_compressed += comp_k;
        }
    }
    
    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    free(line);
    return ok;
}

static bool print_statistics(void) {
    UsageStats stats;
    if (!read_statistics(&stats)) {
        return false;
    }
    
    if (stats.files_count == 0) {
        printf("No files recorded in GIFLITE.USE\n");
        return true;
    }
    
    // Original format: Total: 20 Files  Original: 551K  Compressed: 433K  Reduced By:118K (21.4%)
    bool reduced = stats.total_original >= stats.total_compressed;
    size_t difference_k = reduced
        ? stats.total_original - stats.total_compressed
        : stats.total_compressed - stats.total_original;
    double ratio = stats.total_original > 0
        ? 100.0 * (1.0 -
                   (double)stats.total_compressed / (double)stats.total_original)
        : 0.0;

    printf("Total: %d Files  Original: %zuK  Compressed: %zuK  Reduced By:%s%zuK (%.1f%%)\n",
           stats.files_count, stats.total_original, stats.total_compressed,
           reduced ? "" : "-", difference_k, ratio);
    return true;
}

// ============================================================================
// Backup File Creation
// ============================================================================

static bool restore_file_times(const char *path, const struct stat *source_stat) {
    struct timespec times[2];
#if defined(__APPLE__)
    times[0] = source_stat->st_atimespec;
    times[1] = source_stat->st_mtimespec;
#else
    times[0] = source_stat->st_atim;
    times[1] = source_stat->st_mtim;
#endif
    return utimensat(AT_FDCWD, path, times, 0) == 0;
}

static GifliteError create_backup(const char *filepath) {
    char *bak_path = change_extension(filepath, ".BAK");
    if (!bak_path) return GIFLITE_ERR_MEMORY;

    FILE *src = fopen(filepath, "rb");
    if (!src) {
        free(bak_path);
        return GIFLITE_ERR_FILE_OPEN;
    }

    AtomicFile backup = {0};
    GifliteError result = atomic_file_open(&backup, bak_path);
    if (result != GIFLITE_OK) {
        fclose(src);
        free(bak_path);
        return result;
    }

    struct stat source_stat;
    if (stat(filepath, &source_stat) != 0 ||
        fchmod(fileno(backup.stream), source_stat.st_mode & 0777) != 0) {
        result = GIFLITE_ERR_FILE_WRITE;
    } else if (!copy_stream(src, backup.stream)) {
        result = ferror(src) ? GIFLITE_ERR_FILE_READ : GIFLITE_ERR_FILE_WRITE;
    }
    if (fclose(src) != 0 && result == GIFLITE_OK) {
        result = GIFLITE_ERR_FILE_READ;
    }

    if (result == GIFLITE_OK) {
        result = atomic_file_commit(&backup);
        if (result == GIFLITE_OK && !restore_file_times(bak_path, &source_stat)) {
            result = GIFLITE_ERR_FILE_WRITE;
        }
    } else {
        atomic_file_abort(&backup);
    }
    free(bak_path);
    return result;
}

// ============================================================================
// Update File Time
// ============================================================================

static bool update_file_time(const char *filepath) {
    return utimensat(AT_FDCWD, filepath, NULL, 0) == 0;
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
                            if (*arg < '0' || *arg > '9') {
                                fprintf(stderr, "Error: -Q requires a quality from 0 to 100\n");
                                return false;
                            }
                            int q = 0;
                            while (*arg >= '0' && *arg <= '9') {
                                if (q <= 100) q = q * 10 + (*arg - '0');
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
                if (!with_ext) return false;
                glob_t glob_result;
                if (glob(with_ext, 0, NULL, &glob_result) == 0) {
                    for (size_t j = 0; j < glob_result.gl_pathc; j++) {
                        if (!filelist_add(input_files, glob_result.gl_pathv[j])) {
                            globfree(&glob_result);
                            free(with_ext);
                            return false;
                        }
                    }
                    globfree(&glob_result);
                }
                free(with_ext);
            } else if (is_directory(argv[i])) {
                // Directory = output directory
                opts->output_path = argv[i];
            } else if (input_files->count == 0) {
                // First non-wildcard positional = input file
                char *with_ext = add_gif_extension(argv[i]);
                if (with_ext) {
                    if (!filelist_add(input_files, with_ext)) {
                        free(with_ext);
                        return false;
                    }
                    free(with_ext);
                } else {
                    return false;
                }
            } else if (opts->output_path == NULL) {
                // Second positional = output file (don't add .gif extension)
                opts->output_path = argv[i];
            } else {
                // Additional input files
                char *with_ext = add_gif_extension(argv[i]);
                if (with_ext) {
                    if (!filelist_add(input_files, with_ext)) {
                        free(with_ext);
                        return false;
                    }
                    free(with_ext);
                } else {
                    return false;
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
                        const Options *opts, const FileList *excludes) {
    // Check if excluded
    if (excludes->count > 0 && filelist_contains(excludes, input_path)) {
        return 0;  // Skip silently
    }
    
    // Check input file exists
    if (!file_exists(input_path)) {
        fprintf(stderr, "Error: Cannot open file: %s\n", input_path);
        return EXIT_RECOVERABLE_ERROR;
    }
    
    // Determine actual output path
    char *actual_output = NULL;
    bool same_file = output_path == NULL;
    
    if (output_path) {
        if (is_directory(output_path)) {
            actual_output = join_path(output_path, input_path);
        } else {
            actual_output = strdup(output_path);
        }
    } else {
        actual_output = strdup(input_path);
    }
    
    if (!actual_output) {
        fprintf(stderr, "Error: Out of memory\n");
        return EXIT_FATAL_ERROR;
    }

    if (!same_file) same_file = paths_refer_to_same_file(input_path, actual_output);

    struct stat original_stat;
    if (stat(input_path, &original_stat) != 0) {
        fprintf(stderr, "Error: Cannot stat file: %s\n", input_path);
        free(actual_output);
        return EXIT_RECOVERABLE_ERROR;
    }
    
    // Check if output exists and -o not specified
    if (!same_file && file_exists(actual_output) && !opts->overwrite) {
        printf("File: %s already exists.  Overwrite (y/n)? ", actual_output);
        fflush(stdout);
        
        int c;
        // Wait for y/Y/n/N only, ignore other keys
        while (1) {
            c = getch_nowait();
            if (c == EOF) {
                c = 'n';
                printf("n\n");
                break;
            }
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
        GifliteError backup_error = create_backup(input_path);
        if (backup_error != GIFLITE_OK) {
            fprintf(stderr, "Error: Cannot create backup for %s: %s\n",
                    input_path, giflite_error_string(backup_error));
            free(actual_output);
            return EXIT_RECOVERABLE_ERROR;
        }
    }
    
    GifStats stats = {0};
    GifliteError err;
    
    if (opts->filter_header) {
        err = gif_filter_header(input_path, actual_output);
        if (err == GIFLITE_OK) {
            struct stat st;
            stats.original_size = (size_t)original_stat.st_size;
            if (stat(actual_output, &st) == 0 && st.st_size >= 0) {
                stats.compressed_size = (size_t)st.st_size;
            } else {
                err = GIFLITE_ERR_FILE_WRITE;
            }
        }
    } else {
        // Compress mode
        GifCompressOptions compress_opts = gif_default_options();
        compress_opts.verbose = false;
        compress_opts.method = opts->method;
        compress_opts.quality = opts->quality;
        compress_opts.add_header = !opts->no_header;
        compress_opts.ignore_header = opts->ignore_header;

        err = gif_compress(input_path, actual_output, &compress_opts, &stats);
    }
    
    if (err == GIFLITE_SKIPPED) {
        printf("%s is already compressed\n", input_path);
        free(actual_output);
        return EXIT_SUCCESS;  // Not an error
    }
    
    if (err != GIFLITE_OK) {
        fprintf(stderr, "Error processing: %s\n", input_path);
        fprintf(stderr, "%s\n", giflite_error_string(err));
        free(actual_output);
        return EXIT_RECOVERABLE_ERROR;
    }
    
    bool time_error = false;
    if (same_file && !opts->update_time) {
        if (!restore_file_times(actual_output, &original_stat)) time_error = true;
    } else if (opts->update_time && !update_file_time(actual_output)) {
        time_error = true;
    }
    if (time_error) {
        fprintf(stderr, "Warning: Cannot update timestamp: %s\n", actual_output);
    }
    
    // Print results (use final output path for display)
    print_file_stats(input_path, actual_output, &stats);
    
    // Write to log file
    if (!opts->no_log) {
        if (!write_to_use_file(input_path, stats.original_size, stats.compressed_size)) {
            fprintf(stderr, "Warning: Cannot update GIFLITE.USE\n");
        }
    }
    
    free(actual_output);
    return time_error ? EXIT_RECOVERABLE_ERROR : EXIT_SUCCESS_CODE;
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
        bool statistics_ok = print_statistics();
        filelist_free(&input_files);
        return statistics_ok ? EXIT_SUCCESS_CODE : EXIT_FATAL_ERROR;
    }
    
    // Load exclude list
    if (opts.exclude_file) {
        if (!read_exclude_file(opts.exclude_file, &excludes)) {
            filelist_free(&input_files);
            filelist_free(&excludes);
            return EXIT_FATAL_ERROR;
        }
    }
    
    // Check for input files
    if (input_files.count == 0) {
        fprintf(stderr, "Error: No input file specified\n");
        filelist_free(&input_files);
        filelist_free(&excludes);
        return EXIT_FATAL_ERROR;
    }

    if (input_files.count > 1 && opts.output_path &&
        !is_directory(opts.output_path)) {
        fprintf(stderr, "Error: Multiple input files require an output directory\n");
        filelist_free(&input_files);
        filelist_free(&excludes);
        return EXIT_FATAL_ERROR;
    }
    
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
        
        int file_result = process_file(input_files.files[i], output, &opts, &excludes);
        if (file_result == EXIT_FATAL_ERROR) {
            result = EXIT_FATAL_ERROR;
            break;
        }
        if (file_result == EXIT_RECOVERABLE_ERROR) result = EXIT_RECOVERABLE_ERROR;
    }
    
    filelist_free(&input_files);
    filelist_free(&excludes);
    
    return result;
}
