#!/bin/sh
set -eu
ROOT=$(pwd)
BIN="$ROOT/plycount"
SCRATCH=${TMPDIR:-/tmp}
work=$(mktemp -d "$SCRATCH/plycount-test.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

"$BIN" --help "$work/does-not-exist.pgn" >"$work/help1" 2>"$work/err"
"$BIN" -h >"$work/help2"
"$BIN" -? >"$work/help3"
cmp "$work/help1" "$work/help2"
cmp "$work/help1" "$work/help3"
grep -q 'RAV moves are not counted' "$work/help1"
"$BIN" --version | grep -q '^plycount '

if "$BIN" --wat >"$work/out" 2>"$work/err"; then exit 1; fi
grep -q 'unknown option' "$work/err"
if "$BIN" >"$work/out" 2>"$work/err"; then exit 1; fi
if "$BIN" missing.pgn >"$work/out" 2>"$work/err"; then exit 1; fi
if "$BIN" --verify --verbose "$work/no-input.pgn" out.pgn >"$work/out" 2>"$work/err"; then exit 1; fi
if "$BIN" --limit 0 missing.pgn out.pgn >"$work/out" 2>"$work/err"; then exit 1; fi
if "$BIN" --limit -1 missing.pgn out.pgn >"$work/out" 2>"$work/err"; then exit 1; fi
if "$BIN" --limit 18446744073709551616 missing.pgn out.pgn >"$work/out" 2>"$work/err"; then exit 1; fi

cat >"$work/in.pgn" <<'PGN'
[Event "count fixture"]
[Result "1-0"]
[PlyCount "999"]

1. e4 $1 {ignore 18. Qh5} (1. d4 d5 (1... Nf6)) e5 2. Nf3 $2 Nc6 1-0
[Event "second"]
[SetUp "1"]
[FEN "8/8/8/8/8/8/8/K6k b - - 0 37"]
[Result "*"]

*
PGN
"$BIN" --limit 1 "$work/in.pgn" "$work/out.pgn"
grep -q '\[PlyCount "4"\]' "$work/out.pgn"
"$BIN" --verify --verbose --limit 1 "$work/out.pgn"

# A UTF-8 BOM is metadata at byte zero, not part of the first PGN tag.
printf '\357\273\277' >"$work/in-bom.pgn"
cat "$work/in.pgn" >>"$work/in-bom.pgn"
"$BIN" "$work/in.pgn" "$work/out-no-bom.pgn"
"$BIN" "$work/in-bom.pgn" "$work/out-bom.pgn"
tail -c +4 "$work/out-bom.pgn" >"$work/out-bom-without-prefix.pgn"
cmp "$work/out-no-bom.pgn" "$work/out-bom-without-prefix.pgn"
test "$(od -An -tx1 -N3 "$work/out-bom.pgn" | tr -d ' \n')" = efbbbf
test "$(grep -o '\[PlyCount ' "$work/out-bom.pgn" | wc -l)" -eq 2
"$BIN" --verify --verbose "$work/out-bom.pgn"

awk '{ printf "%s\r\n", $0 }' "$work/in.pgn" >"$work/in-crlf.pgn"
printf '\357\273\277' >"$work/in-crlf-bom.pgn"
cat "$work/in-crlf.pgn" >>"$work/in-crlf-bom.pgn"
"$BIN" "$work/in-crlf.pgn" "$work/out-crlf.pgn"
"$BIN" "$work/in-crlf-bom.pgn" "$work/out-crlf-bom.pgn"
tail -c +4 "$work/out-crlf-bom.pgn" >"$work/out-crlf-bom-without-prefix.pgn"
cmp "$work/out-crlf.pgn" "$work/out-crlf-bom-without-prefix.pgn"

# Replacing a PlyCount tag on the BOM-prefixed first line keeps the BOM and
# replaces that tag instead of inserting a duplicate.
printf '\357\273\277[PlyCount "99"]\n[Result "*"]\n\n1. e4 *\n' \
    >"$work/bom-first-plycount.pgn"
"$BIN" "$work/bom-first-plycount.pgn" "$work/bom-first-plycount-out.pgn"
test "$(od -An -tx1 -N3 "$work/bom-first-plycount-out.pgn" | tr -d ' \n')" = efbbbf
test "$(grep -o '\[PlyCount ' "$work/bom-first-plycount-out.pgn" | wc -l)" -eq 1
tail -c +4 "$work/bom-first-plycount-out.pgn" \
    >"$work/bom-first-plycount-out-without-prefix.pgn"
grep -q '^\[PlyCount "1"\]$' \
    "$work/bom-first-plycount-out-without-prefix.pgn"
"$BIN" --verify --verbose "$work/bom-first-plycount-out.pgn"

# A BOM-like byte sequence later in a file is ordinary source data and is not
# stripped as a second file marker.
printf '[Event "First"]\n[Result "*"]\n\n1. e4 *\n\n' \
    >"$work/bom-only-at-zero.pgn"
printf '\357\273\277[Event "Later bytes"]\n[Result "*"]\n\n1. d4 *\n' \
    >>"$work/bom-only-at-zero.pgn"
"$BIN" "$work/bom-only-at-zero.pgn" "$work/bom-only-at-zero-out.pgn"
test "$(od -An -v -tx1 "$work/bom-only-at-zero-out.pgn" |
    grep -o 'ef bb bf' | wc -l)" -eq 1
if "$BIN" --verify --verbose "$work/out.pgn" "$work/missing.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
if "$BIN" "$work/in.pgn" "$work/in.pgn" >"$work/out" 2>"$work/err"; then exit 1; fi
printf 'sentinel output\n' >"$work/limited.pgn"
if "$BIN" "$work/in.pgn" "$work/limited.pgn" >"$work/out" 2>"$work/err"; then exit 1; fi
test "$(cat "$work/limited.pgn")" = 'sentinel output'
"$BIN" --force --limit 1 "$work/in.pgn" "$work/limited.pgn"
"$BIN" --verify --verbose --limit 1 "$work/limited.pgn"
: >"$work/empty.pgn"
mkdir -p "$work/failed output"
if "$BIN" "$work/empty.pgn" "$work/failed output/empty out.pgn" >"$work/out" 2>"$work/err"; then exit 1; fi
test ! -e "$work/failed output/empty out.pgn"
test -z "$(find "$work/failed output" -maxdepth 1 -name '.plycount.*' -print)"
"$BIN" "$work/in.pgn" "$work/all.pgn"
test "$(grep -c '^\[PlyCount ' "$work/all.pgn")" -eq 2
grep -q '^\[PlyCount "0"\]' "$work/all.pgn"
"$BIN" --verify --verbose "$work/all.pgn"
mkdir -p "$work/current directory" "$work/other directory"
cp "$work/in.pgn" "$work/current directory/input.pgn"
(cd "$work/current directory" && "$BIN" input.pgn 'output file.pgn')
"$BIN" --verify --verbose "$work/current directory/output file.pgn"
test -z "$(find "$work/current directory" -maxdepth 1 -name '.plycount.*' -print)"
"$BIN" "$work/in.pgn" "$work/other directory/output with spaces.pgn"
"$BIN" --verify --verbose "$work/other directory/output with spaces.pgn"
test -z "$(find "$work/other directory" -maxdepth 1 -name '.plycount.*' -print)"

cat >"$work/verify-mix.pgn" <<'PGN'
[Event "mismatch first"]
[PlyCount "0"]
[Result "*"]

1. e4 *
[Event "correct second"]
[PlyCount "2"]
[Result "*"]

1. e4 e5 *
[Event "invalid"]
[PlyCount "abc"]
[Result "*"]

1. Nf3 *
[Event "duplicate"]
[PlyCount "1"]
[PlyCount "1"]
[Result "*"]

1. d4 *
[Event "missing"]
[Result "*"]

1. c4 *
[Event "mismatch last"]
[PlyCount "42"]
[Result "*"]

1. Nf3 *
PGN
if "$BIN" --verify --verbose "$work/verify-mix.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
grep -q 'game 1, line 2: PlyCount 0, calculated 1' "$work/verify-err"
if grep -q '^plycount: game 2:' "$work/verify-err"; then exit 1; fi
grep -q 'game 3, line 12: invalid PlyCount "abc"' "$work/verify-err"
grep -q 'game 4: duplicate PlyCount tags (2 total): line 17 "1", line 18 "1"' \
    "$work/verify-err"
grep -q 'game 5, starting at line 22: missing PlyCount' "$work/verify-err"
grep -q 'game 6, line 27: PlyCount 42, calculated 1' "$work/verify-err"
grep -q 'checked 6 games: 1 correct, 1 missing, 2 mismatched, 1 invalid, 1 duplicate' "$work/verify-err"
if "$BIN" --verify --verbose --limit 2 "$work/verify-mix.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
grep -q 'checked 2 games: 1 correct, 0 missing, 1 mismatched' "$work/verify-err"
grep -q 'game 1, line 2: PlyCount 0, calculated 1' "$work/verify-err"
cat >"$work/verify-second-bad.pgn" <<'PGN'
[Event "correct first"]
[PlyCount "1"]
[Result "*"]

1. e4 *
[Event "bad second"]
[PlyCount "7"]
[Result "*"]

1. d4 *
PGN
if "$BIN" --verify --verbose "$work/verify-second-bad.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
grep -q 'game 2, line 7: PlyCount 7, calculated 1' "$work/verify-err"
grep -q 'checked 2 games: 1 correct, 0 missing, 1 mismatched' "$work/verify-err"

awk '{ printf "%s\r\n", $0 }' "$work/verify-mix.pgn" \
    >"$work/verify-crlf.pgn"
if "$BIN" --verify --verbose "$work/verify-crlf.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
grep -q 'game 1, line 2: PlyCount 0, calculated 1' "$work/verify-err"
grep -q 'game 4: duplicate PlyCount tags (2 total): line 17 "1", line 18 "1"' \
    "$work/verify-err"
grep -q 'game 6, line 27: PlyCount 42, calculated 1' "$work/verify-err"

cat >"$work/verify-three-duplicates.pgn" <<'PGN'
[Event "three duplicate values"]
[PlyCount "1"]
[PlyCount "1"]
[PlyCount "9"]
[Result "*"]

1. e4 *
PGN
if "$BIN" --verify --verbose "$work/verify-three-duplicates.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
grep -q 'game 1: duplicate PlyCount tags (3 total): line 2 "1", line 3 "1", line 4 "9"' \
    "$work/verify-err"
grep -q 'checked 1 game: 0 correct, 0 missing, 0 mismatched, 0 invalid, 1 duplicate' \
    "$work/verify-err"

: >"$work/many-missing.pgn"
i=0
while [ "$i" -lt 105 ]; do
    cat >>"$work/many-missing.pgn" <<'PGN'
[Event "missing tag"]
[Result "*"]

*
PGN
    i=$((i + 1))
done
if "$BIN" --verify --verbose "$work/many-missing.pgn" >"$work/verify-out" 2>"$work/verify-err"; then exit 1; else test "$?" -eq 1; fi
test "$(grep -c '^plycount: game ' "$work/verify-err")" -eq 100
grep -q 'further discrepancy details suppressed after 100 reports' "$work/verify-err"
grep -q 'checked 105 games: 0 correct, 105 missing' "$work/verify-err"
echo 'CLI/regression tests passed'

# Multi-file verification checks each input independently and reports names.
"$BIN" --verify --verbose "$work/out.pgn" "$work/all.pgn" >"$work/multi-out" 2>"$work/multi-err"
# Both files contain valid tags; counts and filenames are unambiguous.
grep -Fq "$work/out.pgn: verified" "$work/multi-err"
grep -Fq "$work/all.pgn: verified 2 games" "$work/multi-err"
if "$BIN" --verify --verbose "$work/out.pgn" "$work/verify-mix.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 1; fi
grep -Fq "$work/verify-mix.pgn: game 1" "$work/err"
grep -Fq "$work/out.pgn: verified" "$work/err"
if "$BIN" --verify --verbose "$work/verify-mix.pgn" "$work/does-not-exist.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi

# --help must win, even with bad options, many files and a missing limit value.
"$BIN" --unknown "$work/no-file-1" --help "$work/no-file-2" >"$work/help-many" 2>"$work/err"
cmp "$work/help1" "$work/help-many"
test ! -s "$work/err"
"$BIN" --limit --help "$work/no-file" >"$work/help-many"
cmp "$work/help1" "$work/help-many"

# Correct in-place input is left byte-for-byte, inode, and mtime unchanged.
cp "$work/all.pgn" "$work/in-place-correct.pgn"
cp "$work/in-place-correct.pgn" "$work/correct-before.pgn"
inode_before=$(stat -c '%i:%Y:%s' "$work/in-place-correct.pgn")
"$BIN" --in-place --verbose "$work/in-place-correct.pgn" >"$work/out" 2>"$work/err"
cmp "$work/in-place-correct.pgn" "$work/correct-before.pgn"
test "$(stat -c '%i:%Y:%s' "$work/in-place-correct.pgn")" = "$inode_before"
test -z "$(find "$work" -maxdepth 1 -name '.plycount.*' -print)"
grep -Fq 'no changes needed' "$work/err"

# A missing or incorrect tag triggers an atomic file update.
cp "$work/in.pgn" "$work/in-place-update.pgn"
chmod 640 "$work/in-place-update.pgn"
"$BIN" --in-place "$work/in-place-update.pgn" >"$work/out" 2>"$work/err"
"$BIN" --verify --verbose "$work/in-place-update.pgn"
test "$(stat -c '%a' "$work/in-place-update.pgn")" = 640
test -z "$(find "$work" -maxdepth 1 -name '.plycount.*' -print)"

# Several files, with no temp creation for the already correct one.
cp "$work/all.pgn" "$work/unchanged2.pgn"
inode_before=$(stat -c '%i' "$work/unchanged2.pgn")
cp "$work/in.pgn" "$work/changed2.pgn"
"$BIN" --in-place "$work/changed2.pgn" "$work/unchanged2.pgn" >"$work/out" 2>"$work/err"
"$BIN" --verify --verbose "$work/changed2.pgn" "$work/unchanged2.pgn"
test "$(stat -c '%i' "$work/unchanged2.pgn")" = "$inode_before"

# --limit 1 rewrites the selected game but preserves all later games exactly.
cp "$work/in.pgn" "$work/in-place-limit.pgn"
cp "$work/in-place-limit.pgn" "$work/before-limit.pgn"
"$BIN" --in-place --limit 1 "$work/in-place-limit.pgn"
grep -q '^\[PlyCount "4"\]' "$work/in-place-limit.pgn"
# Confirm the entire second game is byte-for-byte the original suffix.
sed -n '/^\[Event "second"\]/,$p' "$work/before-limit.pgn" >"$work/tail-before"
sed -n '/^\[Event "second"\]/,$p' "$work/in-place-limit.pgn" >"$work/tail-after"
cmp "$work/tail-before" "$work/tail-after"

# Refuse symlinks, hard links and empty files without changing anything.
ln -s "$work/in.pgn" "$work/link.pgn"
if "$BIN" --in-place "$work/link.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
cp "$work/in.pgn" "$work/hard.pgn"
ln "$work/hard.pgn" "$work/second-hard.pgn"
if "$BIN" --in-place "$work/hard.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
if "$BIN" --in-place "$work/empty.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
if "$BIN" --verify --verbose --in-place "$work/all.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
if "$BIN" --in-place --force "$work/all.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi

# In-place handling of the UTF-8 BOM and CRLF, including already-correct tags.
cp "$work/in-crlf-bom.pgn" "$work/in-place-crlf-bom.pgn"
"$BIN" --in-place "$work/in-place-crlf-bom.pgn"
"$BIN" --verify --verbose "$work/in-place-crlf-bom.pgn"
test "$(od -An -tx1 -N3 "$work/in-place-crlf-bom.pgn" | tr -d ' \n')" = efbbbf
inode_before=$(stat -c '%i:%s' "$work/in-place-crlf-bom.pgn")
"$BIN" --in-place "$work/in-place-crlf-bom.pgn" >"$work/out" 2>"$work/err"
test "$(stat -c '%i:%s' "$work/in-place-crlf-bom.pgn")" = "$inode_before"

# One bad file cannot cause publication of an incomplete version of that file.
cp "$work/in.pgn" "$work/in-place-success.pgn"
: >"$work/in-place-empty.pgn"
if "$BIN" --in-place "$work/in-place-success.pgn" "$work/in-place-empty.pgn" >"$work/out" 2>"$work/err"; then exit 1; else test "$?" -eq 2; fi
"$BIN" --verify --verbose "$work/in-place-success.pgn"
test ! -s "$work/in-place-empty.pgn"
test -z "$(find "$work" -maxdepth 1 -name '.plycount.*' -print)"

# Human-readable mode: concise per-file results, shared directory heading,
# no per-game noise, and correct aggregate counts. Verbose mode above retains
# all previous detailed diagnostics and the 100-message cap.
mkdir -p "$work/compact-a" "$work/compact-b"
cp "$work/all.pgn" "$work/compact-a/good.pgn"
cp "$work/verify-mix.pgn" "$work/compact-a/bad.pgn"
cp "$work/verify-second-bad.pgn" "$work/compact-b/another.pgn"
if "$BIN" --verify "$work/compact-a/good.pgn" \
    "$work/compact-a/bad.pgn" "$work/compact-b/another.pgn" \
    >"$work/human-out" 2>"$work/human-err"; then exit 1; else test "$?" -eq 1; fi
test ! -s "$work/human-out"
grep -Fxq "$work/compact-a/" "$work/human-err"
grep -Fxq "$work/compact-b/" "$work/human-err"
test "$(grep -Fxc "$work/compact-a/" "$work/human-err")" -eq 1
grep -Fq 'OK    good.pgn: 2 games verified' "$work/human-err"
grep -Fq 'FAIL  bad.pgn: 6 games; 1 missing 2 mismatched 1 invalid 1 duplicate' "$work/human-err"
grep -Fq 'FAIL  another.pgn: 2 games; 1 mismatched' "$work/human-err"
grep -Fq 'Total: 3 files, 10 games; 4 correct, 1 missing, 3 mismatched, 1 invalid, 1 duplicate' "$work/human-err"
if grep -q 'game 1, line' "$work/human-err"; then exit 1; fi
if grep -q 'plycount: ' "$work/human-err"; then exit 1; fi

# Default single-file output contains its complete path just once.
"$BIN" --verify "$work/compact-a/good.pgn" >"$work/human-out" 2>"$work/human-err"
grep -Fxq "OK    $work/compact-a/good.pgn: 2 games verified" "$work/human-err"
test "$(wc -l <"$work/human-err")" -eq 1

# Lots of discrepancies should still be summarized in just one line.
if "$BIN" --verify "$work/many-missing.pgn" >"$work/human-out" 2>"$work/human-err"; then exit 1; else test "$?" -eq 1; fi
grep -Fq '105 games; 105 missing' "$work/human-err"
test "$(wc -l <"$work/human-err")" -eq 1

# In-place summary is compact; unchanged inputs still require no temp file.
cp "$work/compact-a/good.pgn" "$work/compact-a/unchanged.pgn"
cp "$work/verify-mix.pgn" "$work/compact-a/needs-work.pgn"
"$BIN" --in-place "$work/compact-a/unchanged.pgn" \
    "$work/compact-a/needs-work.pgn" >"$work/human-out" 2>"$work/human-err"
grep -Fq 'OK       unchanged.pgn: 2 games; 0 changes' "$work/human-err"
grep -Fq 'UPDATED  needs-work.pgn: 6 games; 5 changes' "$work/human-err"
grep -Fq 'Total: 2 files, 8 games; 5 changes' "$work/human-err"
test -z "$(find "$work/compact-a" -maxdepth 1 -name '.plycount.*' -print)"

# Processing error wins over the presence of tag discrepancies.
if "$BIN" --verify "$work/compact-a/bad.pgn" "$work/missing.pgn" \
    >"$work/human-out" 2>"$work/human-err"; then exit 1; else test "$?" -eq 2; fi
grep -Fq '1 file failed to process' "$work/human-err"

echo 'Extended multi-file/in-place CLI tests passed'
