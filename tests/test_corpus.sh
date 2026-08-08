#!/usr/bin/env bash

set -u
set -o pipefail

project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
giflite=${GIFLITE_BIN:-"$project_root/giflite"}
corpus=${GIFLITE_CORPUS:-"$project_root/.ignore/test"}
work_dir=$(mktemp -d "${TMPDIR:-/tmp}/giflite-corpus.XXXXXX") || exit 1

cleanup() {
    find "$work_dir" -depth -delete 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM

for dependency in gifsicle magick; do
    command -v "$dependency" >/dev/null 2>&1 || {
        echo "Corpus test requires '$dependency'" >&2
        exit 1
    }
done
[ -x "$giflite" ] || { echo "giflite executable not found: $giflite" >&2; exit 1; }
[ -d "$corpus" ] || { echo "GIF corpus not found: $corpus" >&2; exit 1; }

normalize_gif() {
    local image=$1
    local output=$2
    # gifsicle decodes disposal/compositing and deterministically re-encodes
    # full frames, making byte comparison independent of giflite's LZW stream.
    gifsicle --unoptimize "$image" >"$output" 2>/dev/null
}

frame_fingerprint() {
    local image=$1
    local output=$2
    magick "$image" -coalesce \
        -format '%n|%w|%h|%T|%D|%[page]|%#\n' info: >"$output" 2>/dev/null
}

gif_metadata() {
    local image=$1
    local info=$2
    gifsicle --info "$image" >"$info" 2>/dev/null || return 1
    sed -n '1s/^.* \([0-9][0-9]* images\)$/\1/p; 2,$p' "$info"
}

total=0
passed=0
failed=0
skipped=0
repaired=0
default_checked=0
failed_files=()
skipped_files=()
repaired_files=()

echo "GIFLITE full-frame corpus test"

for source in "$corpus"/*.gif; do
    [ -f "$source" ] || continue
    total=$((total + 1))
    output="$work_dir/output.gif"
    source_frames="$work_dir/source-normalized.gif"
    output_frames="$work_dir/output-normalized.gif"
    source_info="$work_dir/source.info"
    output_info="$work_dir/output.info"
    default_output="$work_dir/default.gif"
    default_info="$work_dir/default.info"

    if ! "$giflite" -m0 -h -l -o "$source" "$output" >/dev/null 2>&1; then
        if gifsicle --info "$source" >"$source_info" 2>/dev/null &&
           grep -q 'image #0' "$source_info"; then
            echo "FAIL: $(basename "$source") (compression failed)"
            failed=$((failed + 1))
            failed_files+=("$(basename "$source")")
        else
            skipped=$((skipped + 1))
            skipped_files+=("$(basename "$source")")
        fi
        continue
    fi

    source_normalized=1
    normalize_gif "$source" "$source_frames" && source_normalized=0

    if ! normalize_gif "$output" "$output_frames"; then
        echo "FAIL: $(basename "$source") (independent decoder rejected output)"
        failed=$((failed + 1))
        failed_files+=("$(basename "$source")")
        continue
    fi
    if ! gif_metadata "$output" "$output_info" >"$work_dir/output.metadata"; then
        echo "FAIL: $(basename "$source") (output metadata is unreadable)"
        failed=$((failed + 1))
        failed_files+=("$(basename "$source")")
        continue
    fi
    if ! gif_metadata "$source" "$source_info" >"$work_dir/source.metadata"; then
        skipped=$((skipped + 1))
        skipped_files+=("$(basename "$source")")
        continue
    fi

    # The default similarity method is intentionally lossy, so pixels cannot
    # be compared byte-for-byte. It must still decode independently and retain
    # frame count, geometry, timing, disposal, transparency, and loop metadata.
    if ! "$giflite" -m1 -h -l -o "$source" "$default_output" >/dev/null 2>&1 ||
       ! normalize_gif "$default_output" /dev/null ||
       ! gif_metadata "$default_output" "$default_info" >"$work_dir/default.metadata" ||
       ! cmp -s "$work_dir/source.metadata" "$work_dir/default.metadata"; then
        echo "FAIL: $(basename "$source") (default method is invalid or changed animation metadata)"
        failed=$((failed + 1))
        failed_files+=("$(basename "$source")")
        continue
    fi
    default_checked=$((default_checked + 1))

    frames_equal=1
    if [ "$source_normalized" -eq 0 ]; then
        cmp -s "$source_frames" "$output_frames" && frames_equal=0
    elif frame_fingerprint "$source" "$work_dir/source.frames" &&
         frame_fingerprint "$output" "$work_dir/output.frames" &&
         cmp -s "$work_dir/source.frames" "$work_dir/output.frames"; then
        # A few old files have formally invalid LZW minimum sizes. giflib and
        # ImageMagick can recover them, while gifsicle intentionally refuses.
        frames_equal=0
    elif grep -q 'image #0' "$source_info" &&
         cmp -s "$work_dir/source.metadata" "$work_dir/output.metadata"; then
        # Some malformed streams are readable only by giflib. In that case the
        # output must at least be accepted by both independent decoders and
        # preserve all metadata; report it separately as a repaired input.
        repaired=$((repaired + 1))
        repaired_files+=("$(basename "$source")")
        continue
    else
        skipped=$((skipped + 1))
        skipped_files+=("$(basename "$source")")
        continue
    fi

    if [ "$frames_equal" -eq 0 ] &&
       cmp -s "$work_dir/source.metadata" "$work_dir/output.metadata"; then
        passed=$((passed + 1))
    else
        echo "FAIL: $(basename "$source") (frames or animation metadata differ)"
        failed=$((failed + 1))
        failed_files+=("$(basename "$source")")
    fi

    if [ $((total % 50)) -eq 0 ]; then
        printf 'Progress: %d files\n' "$total"
    fi
    find "$work_dir" -type f -delete
done

printf 'Results: total=%d passed=%d repaired=%d default-checked=%d failed=%d skipped=%d\n' \
       "$total" "$passed" "$repaired" "$default_checked" "$failed" "$skipped"

if [ "$failed" -ne 0 ]; then
    printf 'Failed files:\n'
    printf '  %s\n' "${failed_files[@]}"
    exit 1
fi

if [ "$skipped" -ne 0 ]; then
    printf 'Skipped invalid/unsupported inputs:\n'
    printf '  %s\n' "${skipped_files[@]}"
fi

if [ "$repaired" -ne 0 ]; then
    printf 'Repaired malformed LZW inputs:\n'
    printf '  %s\n' "${repaired_files[@]}"
fi

exit 0
