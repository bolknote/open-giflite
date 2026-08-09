#!/usr/bin/env bash

set -u
set -o pipefail

project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
giflite=${GIFLITE_BIN:-"$project_root/giflite"}
work_dir=$(mktemp -d "${TMPDIR:-/tmp}/giflite-cli.XXXXXX") || exit 1
stat_bin=${STAT_BIN:-stat}

cleanup() {
    find "$work_dir" -depth -delete 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 130' HUP INT TERM

fail() {
    echo "CLI test failed: $*" >&2
    exit 1
}

mtime() {
    if "$stat_bin" -c '%Y' "$1" >/dev/null 2>&1; then
        "$stat_bin" -c '%Y' "$1"
    else
        "$stat_bin" -f '%m' "$1"
    fi
}

mode() {
    if "$stat_bin" -c '%a' "$1" >/dev/null 2>&1; then
        "$stat_bin" -c '%a' "$1"
    else
        "$stat_bin" -f '%Lp' "$1"
    fi
}

fixture="$work_dir/source.gif"
printf 'GIF87a\001\000\001\000\200\000\000\000\000\000\377\377\377\054\000\000\000\000\001\000\001\000\000\002\002\104\001\000\073' > "$fixture" || fail "cannot create fixture"

echo "CLI integration tests"

# EOF on a non-interactive overwrite prompt must choose "no", never spin.
prompt_output="$work_dir/prompt.gif"
printf 'KEEP' > "$prompt_output"
"$giflite" -l "$fixture" "$prompt_output" </dev/null >/dev/null || fail "EOF overwrite prompt"
printf 'KEEP' | cmp -s - "$prompt_output" || fail "overwrite prompt changed destination"

# An ambiguous non-directory output with multiple inputs must fail before any
# in-place modification can occur.
multi_a="$work_dir/multi-a.gif"
multi_b="$work_dir/multi-b.gif"
multi_c="$work_dir/multi-c.gif"
cp "$fixture" "$multi_a" || fail "cannot prepare first multiple-input fixture"
cp "$fixture" "$multi_b" || fail "cannot prepare second multiple-input fixture"
cp "$fixture" "$multi_c" || fail "cannot prepare third multiple-input fixture"
if "$giflite" -m0 -l "$multi_a" "$multi_b" "$multi_c" >/dev/null 2>&1; then
    fail "ambiguous multiple-input command returned success"
fi
cmp -s "$fixture" "$multi_a" && cmp -s "$fixture" "$multi_b" &&
    cmp -s "$fixture" "$multi_c" || fail "ambiguous command modified an input"
[ ! -e "$work_dir/multi-a.BAK" ] && [ ! -e "$work_dir/multi-c.BAK" ] ||
    fail "ambiguous command created backups"

# Header insertion and filtering are inverse operations for a GIF87a fixture.
with_header="$work_dir/with-header.gif"
filtered="$work_dir/filtered.gif"
"$giflite" -m0 -l -o "$fixture" "$with_header" >/dev/null || fail "header insertion"
LC_ALL=C grep -a -q 'GIFLITE 87a' "$with_header" || fail "GIFLITE Application Extension missing"
"$giflite" -f -l -o "$with_header" "$filtered" >/dev/null || fail "header filtering"
cmp -s "$fixture" "$filtered" || fail "filter did not restore the GIF87a stream"

# -i recompresses a marked file but replaces, rather than duplicates, its marker.
refreshed="$work_dir/refreshed.gif"
refreshed_filtered="$work_dir/refreshed-filtered.gif"
"$giflite" -i -m0 -l -o "$with_header" "$refreshed" >/dev/null || fail "header refresh"
marker_count=$(LC_ALL=C grep -a -o 'GIFLITE' "$refreshed" | wc -l | tr -d ' ')
[ "$marker_count" = 1 ] || fail "header refresh duplicated the marker"
"$giflite" -f -l -o "$refreshed" "$refreshed_filtered" >/dev/null ||
    fail "refreshed header filtering"
cmp -s "$fixture" "$refreshed_filtered" || fail "header refresh lost the original GIF version"
canonical="$work_dir/canonical.gif"
refreshed_canonical="$work_dir/refreshed-canonical.gif"
"$giflite" -m0 -h -l -o "$fixture" "$canonical" >/dev/null || fail "canonical fixture"
"$giflite" -m0 -h -l -o "$refreshed_filtered" "$refreshed_canonical" >/dev/null ||
    fail "refreshed stream validation"
cmp -s "$canonical" "$refreshed_canonical" || fail "refreshed header changed GIF contents"

# In-place writes create an exact backup and preserve timestamps by default.
in_place="$work_dir/in-place.gif"
cp "$fixture" "$in_place" || fail "cannot prepare in-place fixture"
touch -t 202001020304 "$in_place" || fail "cannot set fixture timestamp"
mtime_before=$(mtime "$in_place")
"$giflite" -m0 -l "$in_place" >/dev/null || fail "in-place compression"
cmp -s "$fixture" "$work_dir/in-place.BAK" || fail "backup differs from original"
[ "$(mtime "$in_place")" = "$mtime_before" ] || fail "timestamp was not preserved"
LC_ALL=C grep -a -q 'GIFLITE 87a' "$in_place" || fail "in-place header missing"
"$giflite" -f -b -l "$in_place" >/dev/null || fail "in-place header filtering"
cmp -s "$fixture" "$in_place" || fail "in-place filter did not restore fixture"

# Supplying the same path explicitly is still an in-place operation with backup.
same_path="$work_dir/same.gif"
cp "$fixture" "$same_path" || fail "cannot prepare same-path fixture"
"$giflite" -m0 -l -o "$same_path" "$same_path" >/dev/null || fail "explicit same-path compression"
cmp -s "$fixture" "$work_dir/same.BAK" || fail "same-path backup missing"

# Backup failure aborts before the input can be replaced.
blocked="$work_dir/blocked.gif"
cp "$fixture" "$blocked" || fail "cannot prepare blocked fixture"
mkdir "$work_dir/blocked.BAK" || fail "cannot create backup blocker"
if "$giflite" -m0 -l "$blocked" >/dev/null 2>&1; then
    fail "backup failure returned success"
fi
cmp -s "$fixture" "$blocked" || fail "backup failure modified input"

# Invalid filter input preserves a pre-existing destination.
bad_input="$work_dir/bad.gif"
preserved="$work_dir/preserved.gif"
printf 'GIF89a\001\000' > "$bad_input"
printf 'KEEP' > "$preserved"
if "$giflite" -f -l -o "$bad_input" "$preserved" >/dev/null 2>&1; then
    fail "truncated GIF returned success"
fi
printf 'KEEP' | cmp -s - "$preserved" || fail "truncated GIF damaged destination"

# Output setup failures are reported and leave neither output nor temp files.
if "$giflite" -m0 -l -o "$fixture" "$work_dir/missing/output.gif" >/dev/null 2>&1; then
    fail "missing output directory returned success"
fi
[ ! -e "$work_dir/missing/output.gif" ] || fail "failed output unexpectedly exists"

# Atomic replacement preserves an existing mode; a new file honors umask.
mode_output="$work_dir/mode.gif"
printf 'OLD' > "$mode_output"
chmod 0640 "$mode_output" || fail "cannot set output mode"
"$giflite" -m0 -h -l -o "$fixture" "$mode_output" >/dev/null || fail "mode-preserving output"
[ "$(mode "$mode_output")" = 640 ] || fail "existing output mode changed"

umask_output="$work_dir/umask.gif"
(umask 027; "$giflite" -m0 -h -l -o "$fixture" "$umask_output" >/dev/null) ||
    fail "umask output"
[ "$(mode "$umask_output")" = 640 ] || fail "new output ignored umask"

# Non-regular output targets are refused, not replaced with regular files.
symlink_target="$work_dir/symlink-target"
symlink_output="$work_dir/symlink.gif"
printf 'KEEP' > "$symlink_target"
ln -s "$symlink_target" "$symlink_output" || fail "cannot create output symlink"
if "$giflite" -m0 -h -l -o "$fixture" "$symlink_output" >/dev/null 2>&1; then
    fail "symlink output returned success"
fi
[ -L "$symlink_output" ] || fail "output symlink was replaced"
printf 'KEEP' | cmp -s - "$symlink_target" || fail "symlink target was modified"

if "$giflite" -Q "$fixture" >/dev/null 2>&1; then
    fail "missing quality value returned success"
fi

mkdir "$work_dir/empty-log" || fail "cannot create statistics directory"
if GIFLITE="$work_dir/empty-log" "$giflite" -s >/dev/null 2>&1; then
    fail "missing statistics log returned success"
fi

# Usage statistics and exclusion parsing support filenames containing spaces.
log_dir="$work_dir/log"
mkdir "$log_dir" || fail "cannot create log directory"
space_input="$work_dir/space name.gif"
space_output="$work_dir/space-output.gif"
cp "$fixture" "$space_input" || fail "cannot prepare spaced filename"
GIFLITE="$log_dir" "$giflite" -m0 -h -o "$space_input" "$space_output" >/dev/null ||
    fail "spaced filename logging"
statistics=$(GIFLITE="$log_dir" "$giflite" -s) || fail "spaced filename statistics"
printf '%s\n' "$statistics" | grep -q 'Total: 1 Files' || fail "spaced log entry was not counted"
excluded_output="$work_dir/excluded.gif"
"$giflite" -l "-@$log_dir/GIFLITE.USE" "$space_input" "$excluded_output" >/dev/null ||
    fail "spaced filename exclusion"
[ ! -e "$excluded_output" ] || fail "spaced filename was not excluded"

leftover=$(find "$work_dir" -name '*.tmp.*' -print -quit)
[ -z "$leftover" ] || fail "transaction temp file leaked: $leftover"

echo "CLI integration tests passed"
