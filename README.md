# GIFLITE - GIF Compressor

A modern C17 reimplementation of the original GIFLITE 2.10 (1992-1995, White River Software).

## Features

- Byte-for-byte identical output with original GIFLITE 2.10
- Palette optimization for better GIF compression
- Full GIF87a/GIF89a support (animations, transparency, interlacing, extensions)
- CLI compatible with original GIFLITE options

## Building

### Requirements

- C17 compatible compiler (clang, gcc)
- giflib (`brew install giflib` on macOS)

### Build

```bash
make          # Build giflite
make test     # Run tests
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
./giflite -b C:\GIF\*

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

The compression algorithm was recreated by analyzing GIF files compressed by original GIFLITE and testing various parameters against reference outputs.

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

### LZW Implementation

The LZW implementation precisely matches original GIFLITE behavior:
- Custom hash function for dictionary lookups
- Root symbols pre-loaded into hash table
- Specific code size growth timing
- Dictionary reset handling

### GIFLITE Header

When the GIFLITE header is added:
- GIF version is upgraded from GIF87a to GIF89a
- An Application Extension block is inserted with "GIFLITE" marker and original file size
- This helps identify already-compressed files

The compressed images can be read by standard GIF decoders. As noted in the original documentation:
> "Images compressed by GIFLITE fully conform to the GIF87a and GIF89a specification and pass the GIF validation check from CompuServe."

### Exit Codes

| Code | Meaning |
|------|---------|
| 0 | Success |
| 1 | Unrecoverable error (invalid command line, file not found, disk full, etc.) |
| 2 | Recoverable error (some files had errors or were already compressed) |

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
│   └── test_runner.c    # Test framework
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
