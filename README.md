# plycount

PlyCount is a small C99 command-line utility for adding, updating, and
verifying `PlyCount` tags in Portable Game Notation (PGN) chess files and
databases. It is designed to stream very large collections of chess games
at high speed without loading the complete database into memory.

For each PGN chess game, `PlyCount` counts plies in the main line present in
that record's movetext. Comments, NAGs, move numbers, results, and moves inside
RAVs do not count. A FEN fullmove number does not affect the count.

Rewrite with `plycount [OPTIONS] INPUT OUTPUT`, verify one or more files with
`plycount --verify [OPTIONS] INPUT [INPUT ...]`, or update files directly with
`plycount --in-place [OPTIONS] INPUT [INPUT ...]`. `--limit N` selects at most
the first N games **per input file**. In-place processing preserves the other
games unchanged. Ordinary rewrite output is preserved unless `--force` is
supplied; INPUT and OUTPUT must not identify the same file. Help is available
through `--help`, `-h`, or `-?` and exits without processing files.

Build and run the tests with `make` and `make test`. Install with
`make install` (the default prefix is `/usr/local`) and remove the installed
program and manpage with `make uninstall`. `make test-install` exercises both
targets in a temporary `DESTDIR`. After installation, the manual is available
as `man plycount`.

Processing is streaming and retains at most one game in memory. A single
game is limited to 64 MiB. Ordinary rewrite output is staged in a unique
temporary file in the output directory and published by rename after
successful processing.

`--in-place` first checks the selected games. If every selected `PlyCount`
tag is correct, no temporary file is created and the original file is not
touched. Otherwise a temporary file is created beside that input, the changes
are written, and the original path is replaced only after successful writing
and validation. Each file is handled independently; success on earlier files
is not undone if a later file fails. In-place processing requires a regular
file owned by the current user, with no symlink or additional hard link.
Permissions and group are preserved where possible; filesystem metadata such
as timestamps and extended attributes may change.

Verify mode accepts multiple files and checks every selected game, even after
finding discrepancies. By default, it prints one concise result per file. When
several files are given, their directory is shown once per consecutive group,
with a combined total at the end. Use `--verbose` for individual game and line
diagnostics (up to 100 per file), or for the earlier full-path report format.
The same compact per-file reporting is used by `--in-place`. Exit status is
`0` when every selected tag is correct, `1` when discrepancies are found, and
`2` for invocation or fatal processing errors. Output is written to stderr.

PlyCount is licensed under the GNU General Public License version 3
(`GPL-3.0-only`); see `LICENSE`.

Examples:

```sh
plycount --verify games1.pgn games2.pgn
plycount --verify --verbose games1.pgn games2.pgn
plycount --in-place games1.pgn games2.pgn
plycount --in-place --limit 100 opening-book.pgn
```

In multi-file verification, the exit code is `2` if any input fails to process,
otherwise `1` if any tag is incorrect, otherwise `0`.
