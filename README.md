# GIFLITE - GIF Compressor

A modern C17 clean-room reimplementation of GIFLITE 2.10 (1992-1995, White River Software).

## Features

- GIFLITE-compatible color optimization and Application Extension format
- Lossless LZW repacking with `-m0`
- Full GIF87a/GIF89a handling: animation, transparency, interlacing, loop data, and extensions
- Atomic output replacement and checked I/O, including in-place operation and backups
- Original GIFLITE command-line options, plus an explicitly documented experimental lossy mode

## Building

### Requirements

- C17-compatible compiler (Clang, GCC, or compatible `cc`)
- giflib (`brew install giflib` on macOS)
- POSIX environment (macOS, Linux, BSD)
- Optional corpus tests: gifsicle and ImageMagick (fallback for recoverable malformed LZW streams)

### Build

```bash
make          # Build giflite
make test     # Run unit and CLI integration tests
make strict   # Treat the extended Clang/GCC warning set as errors
make sanitize # Run the tests under ASan and UBSan
make analyze  # Run cppcheck
make test-corpus # Check every frame in the local .ignore/test corpus
make clean    # Clean build artifacts
```

## Usage

```
GIFLITE (tm)  GIF Compressor  Version 2.10
Copyright (c) 1992-1995  White River Software.  All Rights Reserved.

Usage: GIFLITE [options] [GifFile[.GIF]]|[@ListFile] [OutFile[.GIF]]|[OutPath]
Options are:
  -b = no backup .BAK file of the original
  -f = filter out the GIFLITE header
  -h = do not insert the GIFLITE header to output file
  -i = ignore GIFLITE header in the original
  -l = no usage log to GIFLITE.USE
  -o = overwrite output if it exists
  -s = statistics on usage log
  -t = text mode only, no graphic display
  -u = update file time/date to current time/date
  -m[0,1,2,3] = use method 0, 1, 2 or 3 (default is 1)
       0 = no optimization (pixel-perfect, just LZW repack)
       1 = maximum compression (most color merging)
       2 = medium compression
       3 = minimum compression (best quality)
  -@ExcludeListFile = exclude files specified in ExcludeListFile

Extensions to the original CLI:
  -m4 = experimental lossy LZW mode
  -Q[0-100] = method 4 quality (default is 100)
```

### Examples

```bash
# Compress a GIF with default method (maximum compression)
./giflite image.gif compressed.gif

# Lossless repack (method 0) - just re-encode LZW, insert GIFLITE header
./giflite -m0 image.gif output.gif

# Compress with least compression (preserves more detail)
./giflite -m3 detailed_texture.gif output.gif

# Overwrite existing output
./giflite -o image.gif output.gif

# Compress without adding GIFLITE header (for maximum decoder compatibility)
./giflite -h image.gif output.gif

# Compress in-place (creates .BAK backup)
./giflite image.gif

# Compress in-place without backup
./giflite -b image.gif

# Compress all GIF files in directory
./giflite -b 'images/*.gif'

# Compress files listed in a list file
./giflite @giflite.lst

# Exclude already compressed files using usage log
./giflite -@GIFLITE.USE *

# Filter out GIFLITE header (convert back to GIF87a if possible)
./giflite -f -b image.gif

# Show compression statistics from usage log
./giflite -s
```

## Compression Methods

The compression algorithm was recreated by analyzing GIF files compressed by original GIFLITE and testing parameters against reference outputs. The implementation targets behavioral and format compatibility; byte-identical output is not promised for every encoder input.

### How It Works

GIFLITE optimizes GIFs by **remapping similar palette colors to the same index**. When similar colors share the same index, the pixel data contains more repeated sequences, which LZW compression handles very efficiently.

From the original documentation:
> "High quality digitized GIF images can be further compressed by an average of 30%. 
> The resulting GIF files are almost identical to the original; human eyes can hardly tell them apart."

### Algorithm Parameters

Each method uses two parameters (param1, param2) that control color similarity thresholds:

| Method | param1 | param2 | threshold | Description |
|--------|--------|--------|-----------|-------------|
| 0 | 0 | 0 | 0 | No color merging (lossless LZW repack) |
| 1 | 8 | 32 | 48 | Maximum compression (default) |
| 2 | 4 | 16 | 24 | Moderate compression |
| 3 | 2 | 8 | 12 | Minimum compression, best quality |

Where `threshold = param1 * 2 + param2`

### Color Similarity Algorithm

Two colors are considered similar when:

```
delta_r = abs(color1.r - color2.r)
delta_g = abs(color1.g - color2.g)
delta_b = abs(color1.b - color2.b)
total_delta = delta_r + delta_g + delta_b

Similar if total_delta <= threshold AND at least one of:
  - param1 >= delta_r AND param1 >= delta_g AND param2 >= delta_b
  - param2 >= delta_r AND param1 >= delta_g AND param1 >= delta_b
  - param1 >= delta_r AND param2 >= delta_g AND param1 >= delta_b
```

### Method Recommendations

| Method | Compression | Quality | Use Case |
|--------|-------------|---------|----------|
| 0 | Minimal | Lossless | Just re-encode LZW, preserve all colors |
| 1 | **Maximum** | Good | Default, most images |
| 2 | Moderate | Better | Hand-drawn images |
| 3 | Minimal | Best | Detailed textures, when quality matters |

**Higher threshold** → more colors merged → better compression → slight quality loss  
**Lower threshold** → fewer colors merged → less compression → better quality

### Images That Should NOT Be Compressed

From the original documentation:
- Black and white 2-color images
- Images with 16 or fewer colors
- Dithered images

For hand-drawn images or detailed textures, use `-m2` or `-m3` to preserve quality.

## Environment Variable

You can set the `GIFLITE` environment variable to specify where `GIFLITE.USE` log file should be stored:

```bash
export GIFLITE=/path/to/gif/directory
```

If not set, `GIFLITE.USE` is created in the current directory.

## Technical Notes

### File Safety

GIF output, `-f` filtering, and `.BAK` creation use a temporary file in the destination directory. The temporary stream is checked through write, flush, `fsync`, and close before an atomic rename. A failed operation leaves an existing destination untouched and removes its temporary file. In-place processing aborts if its backup cannot be completed.

### LZW Implementation

The LZW implementation follows the behavior recovered from GIFLITE:
- Custom hash function for dictionary lookups
- Root symbols pre-loaded into hash table
- Specific code size growth timing
- Dictionary reset handling

### GIFLITE Header

When the GIFLITE header is added:
- GIF version is upgraded from GIF87a to GIF89a
- An Application Extension records the `GIFLITE` marker, original GIF version, GIFLITE version, and 32-bit original file size
- This helps identify already-compressed files

`-f` removes both the original Application Extension and the legacy comment marker accepted by earlier builds. The filter validates every GIF block before committing output and restores GIF87a when the stored original version and remaining extensions permit it.

The compressed images can be read by standard GIF decoders. As noted in the original documentation:
> "Images compressed by GIFLITE fully conform to the GIF87a and GIF89a specification and pass the GIF validation check from CompuServe."

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Success |
| 1 | Unrecoverable error, such as an invalid command line or exhausted process memory |
| 2 | One or more files could not be read, written, backed up, or validated |

## Verification

`make test` runs unit coverage for LZW, malformed streams, animated GIF metadata, header filtering, transactional failures, and a separate CLI suite for overwrite prompts, in-place backups, timestamp preservation, and failed I/O paths. CI builds with both GCC and Clang and also runs cppcheck, AddressSanitizer, and UndefinedBehaviorSanitizer.

If the untracked reference corpus is present at `.ignore/test`, `make test-corpus` recompresses every GIF with method 0 and independently decodes/normalizes all frames with gifsicle before comparing pixels, timing, disposal, geometry, loop data, and GIF structure. Every readable input is also compressed with the default method and independently checked for decodability and unchanged animation metadata. ImageMagick supplies a bounded fallback for old single-frame files whose malformed LZW minimum size is recoverable by giflib but intentionally rejected by gifsicle.

## Project Structure

```
giflite/
├── src/
│   ├── main.c           # CLI entry point
│   ├── lzw.c/h          # LZW compression
│   ├── gif_process.c/h  # GIF file handling with giflib
│   └── utils.c/h        # Utilities (buffers, bit I/O)
├── tests/
│   ├── test_lzw.c       # LZW tests
│   ├── test_gif.c       # GIF tests
│   ├── test_cli.sh      # CLI and file-safety integration tests
│   ├── test_corpus.sh   # Optional independent full-frame corpus test
│   └── test_runner.c    # Unit test runner
├── .github/workflows/ci.yml
├── Makefile
└── README.md
```

## Version History

### Original GIFLITE Releases

- **v2.10** (6 January 1995) - Bug fix: correctly copy application extension blocks (GDS GIF catalog compatibility)
- **v2.00** (5 January 1993) - GIF89a compliance: header changed from GIF87a to GIF89a when GIFLITE header added; `-f` converts back to GIF87a if no other extensions; `-9` option removed
- **v1.51** (17 April 1992) - Remove text-mode restriction in DESQview
- **v1.50** (30 March 1992) - Add `-@ExcludeListFile` option; add method 0 (`-m0`) for header insertion without compression
- **v1.41** (15 September 1991) - Fix out of memory when compressing many already compressed files
- **v1.40** (1 August 1991) - DOS 5 compatible; Windows and DESQview aware
- **v1.30** (15 June 1991) - Add `-f` option to filter out GIFLITE header
- **v1.10** (29 May 1991) - Support list files (`@giflite.lst`); add `SET GIFLITE=` environment variable
- **v1.00** (18 May 1991) - First public release

## License

MIT License. See [LICENSE](LICENSE) for details.

This is a clean-room reimplementation.
Original GIFLITE was (c) 1992-1995 White River Software.

## Credits

Recreated in 2025 by **Evgeny Stepanischev** through black-box analysis:
running original GIFLITE.EXE and studying the resulting GIF files.
