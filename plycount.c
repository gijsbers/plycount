/* SPDX-License-Identifier: GPL-3.0-only */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define GAME_LIMIT (64u * 1024u * 1024u)
#define VERIFY_DIAGNOSTIC_LIMIT 100u
#define PLY_TAG_DETAIL_LIMIT 8u

typedef struct {
    uint64_t line, value;
    int numeric;
    const char *raw;
    size_t raw_len;
} PlyTagOccurrence;

typedef struct { char *data; size_t len, cap; } Buffer;
typedef struct {
    uint64_t checked, correct, missing, mismatched, invalid, duplicate;
    uint64_t diagnostics;
    int suppression_reported;
} VerifyStats;
typedef struct {
    uint64_t count;
    size_t detail_count;
    PlyTagOccurrence details[PLY_TAG_DETAIL_LIMIT];
} PlyTagInfo;
typedef struct {
    int verify, in_place, force, have_limit, show_version, verbose;
    uint64_t limit;
    const char **files;
    int file_count;
} Options;

enum {
    MODE_REWRITE = 0,
    MODE_VERIFY = 1,
    MODE_SCAN = 2,
    MODE_REWRITE_IN_PLACE = 3
};

static void usage(FILE *out)
{
    fputs("Usage:\n"
          "  plycount [OPTIONS] INPUT OUTPUT\n"
          "  plycount --verify [OPTIONS] INPUT [INPUT ...]\n"
          "  plycount --in-place [OPTIONS] INPUT [INPUT ...]\n\n"
          "Add or replace PlyCount tags with the number of main-line plies,\n"
          "or verify existing tags. RAV moves are not counted. A FEN\n"
          "fullmove number is not added to the count. A single game is\n"
          "limited to 64 MiB.\n\n"
          "Options:\n"
          "  --verify       Check existing tags in one or more files.\n"
          "  --in-place     Update one or more input files atomically, only\n"
          "                 when at least one selected tag needs changing.\n"
          "  --limit N      Process at most N games per input file.\n"
          "  --force        Replace an existing OUTPUT (rewrite mode only).\n"
          "  --verbose      Show detailed diagnostics for each PGN game.\n"
          "  --help, -h, -? Show this help and exit.\n"
          "  --version      Show version information and exit.\n\n"
          "--in-place preserves all unselected games and requires regular,\n"
          "non-symlink input files without additional hard links.\n"
          "Exit status: 0 success, 1 verification discrepancies,\n"
          "2 invocation or processing error.\n", out);
}

static int parse_u64(const char *s, uint64_t *v)
{
    uint64_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    if (!*p)
        return 0;
    while (*p) {
        unsigned d;
        if (*p < '0' || *p > '9')
            return 0;
        d = (unsigned)(*p++ - '0');
        if (n > (UINT64_MAX - d) / 10u)
            return 0;
        n = n * 10u + d;
    }
    if (n == 0)
        return 0;
    *v = n;
    return 1;
}

static int parse_decimal(const char *s, size_t len, uint64_t *v)
{
    uint64_t n = 0;
    size_t i;
    if (!len)
        return 0;
    for (i = 0; i < len; ++i) {
        unsigned d;
        if (s[i] < '0' || s[i] > '9')
            return 0;
        d = (unsigned)(s[i] - '0');
        if (n > (UINT64_MAX - d) / 10u)
            return 0;
        n = n * 10u + d;
    }
    *v = n;
    return 1;
}

static int parse_options(int argc, char **argv, Options *o)
{
    int i, positional = 0;
    memset(o, 0, sizeof(*o));
    o->files = (const char **)calloc((size_t)argc, sizeof(*o->files));
    if (!o->files) {
        fputs("plycount: out of memory\n", stderr);
        return 0;
    }
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!positional && !strcmp(a, "--")) {
            positional = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--version")) {
            o->show_version = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--verify")) {
            o->verify = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--in-place")) {
            o->in_place = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--verbose")) {
            o->verbose = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--force")) {
            o->force = 1;
            continue;
        }
        if (!positional && !strcmp(a, "--limit")) {
            if (++i >= argc || !parse_u64(argv[i], &o->limit)) {
                fputs("plycount: --limit requires a positive integer\n", stderr);
                return 0;
            }
            o->have_limit = 1;
            continue;
        }
        if (!positional && a[0] == '-') {
            fprintf(stderr, "plycount: unknown option: %s\n", a);
            return 0;
        }
        o->files[o->file_count++] = a;
    }
    if (o->show_version)
        return 1;
    if (o->verify && o->in_place) {
        fputs("plycount: --verify and --in-place cannot be combined\n", stderr);
        return 0;
    }
    if (o->force && (o->verify || o->in_place)) {
        fputs("plycount: --force is only valid with INPUT OUTPUT\n", stderr);
        return 0;
    }
    if (o->verify || o->in_place) {
        if (!o->file_count) {
            fputs("plycount: this mode requires at least one INPUT\n", stderr);
            return 0;
        }
    } else if (o->file_count != 2) {
        fputs("plycount: rewrite mode requires INPUT and OUTPUT\n", stderr);
        return 0;
    }
    return 1;
}

static int reserve(Buffer *b, size_t extra)
{
    size_t need, cap;
    char *p;
    if (extra > GAME_LIMIT || b->len > GAME_LIMIT - extra) {
        errno = EFBIG;
        return 0;
    }
    need = b->len + extra;
    if (need <= b->cap)
        return 1;
    cap = b->cap ? b->cap : 4096;
    while (cap < need) {
        if (cap > GAME_LIMIT / 2) {
            cap = GAME_LIMIT;
            break;
        }
        cap *= 2;
    }
    p = (char *)realloc(b->data, cap);
    if (!p)
        return 0;
    b->data = p;
    b->cap = cap;
    return 1;
}

static int append(Buffer *b, const void *p, size_t n)
{
    if (!reserve(b, n))
        return 0;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return 1;
}

static int tag_line(const char *s, size_t n,
                    size_t *name_start, size_t *name_len,
                    int allow_initial_bom)
{
    size_t i = 0, start;
    if (allow_initial_bom && n >= 3 &&
        (unsigned char)s[0] == 0xef &&
        (unsigned char)s[1] == 0xbb &&
        (unsigned char)s[2] == 0xbf)
        i = 3;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        ++i;
    if (i == n || s[i++] != '[')
        return 0;
    start = i;
    while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_'))
        ++i;
    if (i == start || i == n || !(s[i] == ' ' || s[i] == '\t'))
        return 0;
    *name_start = start;
    *name_len = i - start;
    return 1;
}

static size_t header_end(const char *s, size_t n, int allow_initial_bom)
{
    size_t pos = (allow_initial_bom && n >= 3 &&
                  (unsigned char)s[0] == 0xef &&
                  (unsigned char)s[1] == 0xbb &&
                  (unsigned char)s[2] == 0xbf) ? 3 : 0;
    while (pos < n) {
        size_t end = pos, ns, nl;
        while (end < n && s[end] != '\n')
            ++end;
        if (!tag_line(s + pos, end - pos, &ns, &nl, pos == 0))
            break;
        pos = end < n ? end + 1 : end;
    }
    return pos;
}

static int is_result(const char *s, size_t n)
{
    return (n == 3 && (!memcmp(s, "1-0", 3) ||
                       !memcmp(s, "0-1", 3) ||
                       !memcmp(s, "***", 3))) ||
           (n == 7 && !memcmp(s, "1/2-1/2", 7)) ||
           (n == 1 && s[0] == '*');
}

static int is_move_number(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && isdigit((unsigned char)s[i]))
        ++i;
    if (!i || i == n)
        return 0;
    while (i < n && s[i] == '.')
        ++i;
    return i == n;
}

static int token_is_ignored(const char *s, size_t n)
{
    if (!n || is_move_number(s, n) || is_result(s, n))
        return 1;
    if ((n == 4 && !memcmp(s, "e.p.", 4)) ||
        (n == 3 && !memcmp(s, "...", 3)))
        return 1;
    if (n <= 3 && (strchr("!?", s[0]) != NULL)) {
        size_t i;
        for (i = 0; i < n; ++i) {
            if (s[i] != '!' && s[i] != '?')
                return 0;
        }
        return 1;
    }
    if (s[0] == '$') {
        size_t i = 1;
        if (i == n)
            return 0;
        while (i < n && isdigit((unsigned char)s[i]))
            ++i;
        return i == n;
    }
    return 0;
}

static int inspect_ply_tag(const char *line, size_t n, uint64_t *value,
                           const char **raw, size_t *raw_len)
{
    size_t i = 0, name_start, name_end, value_start, value_end;
    while (i < n && (line[i] == ' ' || line[i] == '\t'))
        ++i;
    if (i == n || line[i++] != '[')
        return -1;
    name_start = i;
    while (i < n && (isalnum((unsigned char)line[i]) || line[i] == '_'))
        ++i;
    name_end = i;
    if (name_end - name_start != 8 ||
        memcmp(line + name_start, "PlyCount", 8))
        return -1;
    if (i >= n || !(line[i] == ' ' || line[i] == '\t')) {
        *raw = line + i; *raw_len = n - i;
        return 0;
    }
    while (i < n && (line[i] == ' ' || line[i] == '\t'))
        ++i;
    if (i >= n || line[i++] != '"') {
        *raw = line + i; *raw_len = n - i;
        return 0;
    }
    value_start = i;
    while (i < n && line[i] != '"' && line[i] != '\n' && line[i] != '\r')
        ++i;
    value_end = i;
    *raw = line + value_start; *raw_len = value_end - value_start;
    if (i >= n || line[i] != '"')
        return 0;
    ++i;
    while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r'))
        ++i;
    if (i >= n || line[i] != ']')
        return 0;
    ++i;
    while (i < n && (line[i] == '\n' || line[i] == '\r' ||
                     line[i] == ' ' || line[i] == '\t'))
        ++i;
    if (i != n)
        return 0;
    return parse_decimal(line + value_start, value_end - value_start,
                         value);
}

static int parse_game(const char *s, size_t n, uint64_t start_line,
                      int allow_initial_bom,
                      uint64_t *plies, int *has_result, PlyTagInfo *tag)
{
    size_t h = header_end(s, n, allow_initial_bom), i = h;
    uint64_t count = 0;
    int rav = 0, brace = 0, line_comment = 0, found_result = 0;
    memset(tag, 0, sizeof(*tag));
    /* Header tags are inspected independently of movetext tokenization. */
    {
        size_t p = (allow_initial_bom && h >= 3 &&
                    (unsigned char)s[0] == 0xef &&
                    (unsigned char)s[1] == 0xbb &&
                    (unsigned char)s[2] == 0xbf) ? 3 : 0;
        uint64_t line = start_line;
        while (p < h) {
            size_t e = p;
            while (e < h && s[e] != '\n')
                ++e;
            {
                uint64_t value = 0;
                const char *raw = NULL;
                size_t raw_len = 0;
                int status = inspect_ply_tag(s + p, e - p, &value,
                                             &raw, &raw_len);
                if (status >= 0) {
                    if (tag->count == UINT64_MAX) {
                        errno = EOVERFLOW;
                        return 0;
                    }
                    ++tag->count;
                    if (tag->detail_count < PLY_TAG_DETAIL_LIMIT) {
                        PlyTagOccurrence *occurrence =
                            &tag->details[tag->detail_count++];
                        occurrence->line = line;
                        occurrence->numeric = status == 1;
                        occurrence->value = value;
                        occurrence->raw = raw;
                        occurrence->raw_len = raw_len;
                    }
                }
            }
            p = e < h ? e + 1 : e;
            if (e < h && line < UINT64_MAX)
                ++line;
        }
    }
    while (i < n) {
        size_t start, len;
        unsigned char c = (unsigned char)s[i];
        if (line_comment) {
            if (c == '\n')
                line_comment = 0;
            ++i;
            continue;
        }
        if (brace) {
            if (c == '}')
                brace = 0;
            ++i;
            continue;
        }
        if (c == '{') {
            brace = 1;
            ++i;
            continue;
        }
        if (c == ';') {
            line_comment = 1;
            ++i;
            continue;
        }
        if (c == '(') {
            ++rav;
            ++i;
            continue;
        }
        if (c == ')') {
            if (rav)
                --rav;
            ++i;
            continue;
        }
        if (isspace(c)) {
            ++i;
            continue;
        }
        if (c == '$') {
            ++i;
            while (i < n && isdigit((unsigned char)s[i]))
                ++i;
            continue;
        }
        start = i;
        while (i < n && !isspace((unsigned char)s[i]) &&
               s[i] != '{' && s[i] != '}' && s[i] != '(' &&
               s[i] != ')' && s[i] != ';')
            ++i;
        len = i - start;
        if (rav)
            continue;
        if (is_result(s + start, len)) {
            found_result = 1;
            continue;
        }
        /* Accept compact forms such as 1.e4 and 1...e5. */
        while (len && isdigit((unsigned char)s[start])) {
            ++start;
            --len;
        }
        while (len && s[start] == '.') {
            ++start;
            --len;
        }
        if (token_is_ignored(s + start, len))
            continue;
        if (count == UINT64_MAX) {
            errno = EOVERFLOW;
            return 0;
        }
        ++count;
    }
    *plies = count; *has_result = found_result;
    return 1;
}

static int output_game(FILE *out, const char *s, size_t n,
                       uint64_t plies, int replace,
                       int allow_initial_bom)
{
    size_t h = header_end(s, n, allow_initial_bom), p = 0, first = 1;
    char tag[96];
    int z = snprintf(tag, sizeof(tag), "[PlyCount \"%" PRIu64 "\"]\n",
                     plies);
    if (z < 0 || (size_t)z >= sizeof(tag))
        return 0;
    while (p < h) {
        size_t e = p, ns, nl, line_end;
        while (e < h && s[e] != '\n')
            ++e;
        line_end = e < h ? e + 1 : e;
        if (tag_line(s + p, e - p, &ns, &nl,
                     p == 0 && allow_initial_bom) && nl == 8 &&
            !memcmp(s + p + ns, "PlyCount", 8)) {
            if (first) {
                if (p == 0 && allow_initial_bom && n >= 3 &&
                    (unsigned char)s[0] == 0xef &&
                    (unsigned char)s[1] == 0xbb &&
                    (unsigned char)s[2] == 0xbf &&
                    fwrite(s, 1, 3, out) != 3)
                    return 0;
                if (fwrite(tag, 1, (size_t)z, out) != (size_t)z)
                    return 0;
                first = 0;
            }
            p = line_end;
            continue;
        }
        if (fwrite(s + p, 1, line_end - p, out) != line_end - p)
            return 0;
        p = line_end;
    }
    if (first) {
        if (h == 0) {
            if (fwrite(tag, 1, (size_t)z, out) != (size_t)z)
                return 0;
        } else if (fwrite(tag, 1, (size_t)z, out) != (size_t)z) {
            return 0;
        }
    }
    if (n > h && fwrite(s + h, 1, n - h, out) != n - h)
        return 0;
    (void)replace;
    return 1;
}

static int valid_tag_candidate(const char *line, size_t n)
{
    size_t i = 0, a, b, q;
    if (!tag_line(line, n, &a, &b, 0))
        return 0;
    i = a + b;
    while (i < n && (line[i] == ' ' || line[i] == '\t'))
        ++i;
    if (i >= n || line[i++] != '"')
        return 0;
    q = i;
    while (q < n) {
        if (line[q] == '\\' && q + 1 < n) {
            q += 2;
            continue;
        }
        if (line[q] == '"')
            break;
        ++q;
    }
    if (q >= n)
        return 0;
    ++q;
    while (q < n && (line[q] == ' ' || line[q] == '\t' || line[q] == '\r'))
        ++q;
    return q < n && line[q] == ']';
}

static int same_file(const char *in, const char *out)
{
    struct stat a, b;
    char *ri = realpath(in, NULL);
    char *ro = realpath(out, NULL);
    int same = 0;
    if (stat(in, &a) == 0 && stat(out, &b) == 0 &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino)
        same = 1;
    if (ri && ro && !strcmp(ri, ro))
        same = 1;
    free(ri);
    free(ro);
    return same;
}

static char *make_stage_template(const char *output)
{
    const char *slash = strrchr(output, '/');
    const char *base = slash ? slash + 1 : output;
    const char *suffix = ".plycount.XXXXXX";
    size_t prefix_len, suffix_len = strlen(suffix), total;
    const char *prefix;
    char *path;

    if (!*base) {
        errno = EINVAL;
        return NULL;
    }
    if (!slash) {
        prefix = "./";
        prefix_len = 2;
    } else if (slash == output) {
        prefix = "/";
        prefix_len = 1;
    } else {
        prefix = output;
        prefix_len = (size_t)(slash - output) + 1;
    }
    if (prefix_len > SIZE_MAX - suffix_len - 1) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    total = prefix_len + suffix_len + 1;
    path = (char *)malloc(total);
    if (!path)
        return NULL;
    memcpy(path, prefix, prefix_len);
    memcpy(path + prefix_len, suffix, suffix_len + 1);
    return path;
}

static void report_progress(uint64_t games, uint64_t bytes, time_t *last)
{
    time_t now = time(NULL);
    if (now - *last >= 5) {
        fprintf(stderr, "plycount: processed %" PRIu64 " games "
                "(%" PRIu64 " input bytes)\n", games, bytes);
        *last = now;
    }
}

static void print_raw_value(const char *s, size_t n)
{
    size_t i, limit = n < 80 ? n : 80;
    fputc('"', stderr);
    for (i = 0; i < limit; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            fputc('\\', stderr);
            fputc(c, stderr);
        } else if (c >= 32 && c < 127)
            fputc(c, stderr);
        else
            fputc('?', stderr);
    }
    if (limit < n)
        fputs("...", stderr);
    fputc('"', stderr);
}

static void report_discrepancy(VerifyStats *stats, const char *label,
                               uint64_t game_no,
                               uint64_t start_line, int category,
                               const PlyTagInfo *tag, uint64_t plies)
{
    if (stats->diagnostics < VERIFY_DIAGNOSTIC_LIMIT) {
        if (label)
            fprintf(stderr, "plycount: %s: game %" PRIu64, label, game_no);
        else
            fprintf(stderr, "plycount: game %" PRIu64, game_no);
        if (category == 1)
            fprintf(stderr, ", starting at line %" PRIu64
                    ": missing PlyCount (calculated %" PRIu64 ")\n",
                    start_line, plies);
        else if (category == 2) {
            const PlyTagOccurrence *occurrence = &tag->details[0];
            fprintf(stderr, ", line %" PRIu64 ": PlyCount %" PRIu64
                    ", calculated %" PRIu64 "\n",
                    occurrence->line, occurrence->value, plies);
        }
        else if (category == 3) {
            const PlyTagOccurrence *occurrence = &tag->details[0];
            fprintf(stderr, ", line %" PRIu64 ": invalid PlyCount ",
                    occurrence->line);
            print_raw_value(occurrence->raw ? occurrence->raw : "",
                            occurrence->raw_len);
            fprintf(stderr, " (calculated %" PRIu64 ")\n", plies);
        } else {
            size_t i;
            fprintf(stderr, ": duplicate PlyCount tags (%" PRIu64
                    " total): ", tag->count);
            for (i = 0; i < tag->detail_count; ++i) {
                const PlyTagOccurrence *occurrence = &tag->details[i];
                if (i)
                    fputs(", ", stderr);
                fprintf(stderr, "line %" PRIu64 " ", occurrence->line);
                print_raw_value(occurrence->raw ? occurrence->raw : "",
                                occurrence->raw_len);
            }
            if (tag->count > tag->detail_count)
                fputs(", additional tags omitted", stderr);
            fprintf(stderr, " (calculated %" PRIu64 ")\n", plies);
        }
        ++stats->diagnostics;
    } else if (!stats->suppression_reported) {
        if (label)
            fprintf(stderr, "plycount: %s: ", label);
        else
            fputs("plycount: ", stderr);
        fprintf(stderr, "further discrepancy details suppressed "
                "after %u reports\n",
                (unsigned)VERIFY_DIAGNOSTIC_LIMIT);
        stats->suppression_reported = 1;
    }
}

static int tag_needs_change(const PlyTagInfo *tag, uint64_t plies)
{
    return tag->count != 1 || !tag->details[0].numeric ||
           tag->details[0].value != plies;
}

static int process_record(int mode, FILE *out, Buffer *game,
                          uint64_t game_no, uint64_t start_line,
                          int allow_initial_bom, VerifyStats *stats,
                          uint64_t *changes, const char *label,
                          int verbose)
{
    uint64_t plies = 0;
    int result = 0, need_change;
    PlyTagInfo tag;
    if (!parse_game(game->data, game->len, start_line, allow_initial_bom,
                    &plies, &result, &tag))
        return 0;
    need_change = tag_needs_change(&tag, plies);
    if (mode == MODE_VERIFY) {
        int category = 0;
        if (tag.count == 0)
            category = 1;
        else if (tag.count > 1)
            category = 4;
        else if (!tag.details[0].numeric)
            category = 3;
        else if (tag.details[0].value != plies)
            category = 2;
        if (!category)
            ++stats->correct;
        else {
            if (category == 1)
                ++stats->missing;
            else if (category == 2)
                ++stats->mismatched;
            else if (category == 3)
                ++stats->invalid;
            else
                ++stats->duplicate;
            if (verbose)
                report_discrepancy(stats, label, game_no, start_line,
                                   category, &tag, plies);
        }
        ++stats->checked;
    } else if (mode == MODE_SCAN) {
        if (need_change)
            ++*changes;
    } else if (mode == MODE_REWRITE_IN_PLACE) {
        if (need_change) {
            ++*changes;
            if (!output_game(out, game->data, game->len, plies,
                             tag.count != 0, allow_initial_bom))
                return 0;
        } else if (fwrite(game->data, 1, game->len, out) != game->len)
            return 0;
    } else if (!output_game(out, game->data, game->len, plies,
                            tag.count != 0, allow_initial_bom)) {
        return 0;
    }
    (void)result;
    return 1;
}

static int unchanged_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
           a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
           a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
           a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static int copy_remaining(FILE *in, FILE *out, const Buffer *next)
{
    char chunk[65536];
    size_t n;
    if (next->len && fwrite(next->data, 1, next->len, out) != next->len)
        return 0;
    while ((n = fread(chunk, 1, sizeof(chunk), in)) > 0) {
        if (fwrite(chunk, 1, n, out) != n)
            return 0;
    }
    return !ferror(in);
}

static void print_summary(int mode, const char *label, uint64_t games,
                          const VerifyStats *stats, uint64_t changes)
{
    fprintf(stderr, "plycount: ");
    if (label)
        fprintf(stderr, "%s: ", label);
    if (mode == MODE_VERIFY) {
        if (stats->missing || stats->mismatched ||
            stats->invalid || stats->duplicate) {
            fprintf(stderr, "checked %" PRIu64 " %s: %" PRIu64
                    " correct, %" PRIu64 " missing, %" PRIu64
                    " mismatched, %" PRIu64 " invalid, %" PRIu64
                    " duplicate\n", stats->checked,
                    stats->checked == 1 ? "game" : "games",
                    stats->correct, stats->missing, stats->mismatched,
                    stats->invalid, stats->duplicate);
        } else {
            fprintf(stderr, "verified %" PRIu64 " %s\n", stats->checked,
                    stats->checked == 1 ? "game" : "games");
        }
    } else if (mode == MODE_SCAN || mode == MODE_REWRITE_IN_PLACE) {
        fprintf(stderr, "%" PRIu64 " %s checked, %" PRIu64 " %s\n",
                games, games == 1 ? "game" : "games", changes,
                changes == 1 ? "change" : "changes");
    } else {
        fprintf(stderr, "processed %" PRIu64 " %s\n", games,
                games == 1 ? "game" : "games");
    }
}

static int process_file(const Options *o, const char *input,
                        const char *output, int mode,
                        const struct stat *expected, struct stat *snapshot,
                        uint64_t *changed, const char *label,
                        VerifyStats *reported_stats,
                        uint64_t *reported_games)
{
    FILE *in = NULL, *out = NULL;
    Buffer game = {0, 0, 0};
    char *stage = NULL;
    int stage_owned = 0, rc = 2, c, line_candidate = 0;
    int limit_reached = 0;
    size_t line_start = 0;
    uint64_t line_start_line = 1, game_start_line = 1, current_line = 1;
    uint64_t games = 0, bytes = 0, next_progress = 64u * 1024u * 1024u;
    uint64_t changes = 0;
    VerifyStats verify_stats;
    time_t last_progress = time(NULL);
    struct stat st, path_stat;
    int fd = -1;
    memset(&verify_stats, 0, sizeof(verify_stats));
    if (mode == MODE_SCAN || mode == MODE_REWRITE_IN_PLACE) {
        if (lstat(input, &path_stat) || !S_ISREG(path_stat.st_mode) ||
            path_stat.st_nlink != 1) {
            fprintf(stderr, "plycount: %s: --in-place requires a regular "
                    "file (not a symlink or hard link)\n", input);
            goto done;
        }
    }
    in = fopen(input, "rb");
    if (!in) {
        fprintf(stderr, "plycount: %s: cannot open INPUT: %s\n",
                input, strerror(errno));
        goto done;
    }
    if (fstat(fileno(in), &st) || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "plycount: %s: INPUT must be a regular file\n",
                input);
        goto done;
    }
    if (mode == MODE_SCAN || mode == MODE_REWRITE_IN_PLACE) {
        if (!unchanged_file(&st, &path_stat)) {
            fprintf(stderr, "plycount: %s: input changed during opening\n",
                    input);
            goto done;
        }
        if (expected && !unchanged_file(expected, &st)) {
            fprintf(stderr, "plycount: %s: input changed since inspection\n",
                    input);
            goto done;
        }
        if (st.st_uid != geteuid()) {
            fprintf(stderr, "plycount: %s: --in-place requires an "
                    "input owned by the current user\n", input);
            goto done;
        }
    }
    if (mode == MODE_REWRITE || mode == MODE_REWRITE_IN_PLACE) {
        struct stat ost;
        if (mode == MODE_REWRITE && !o->force &&
            stat(output, &ost) == 0) {
            fputs("plycount: OUTPUT already exists (use --force to "
                  "replace it)\n", stderr);
            goto done;
        }
        stage = make_stage_template(output);
        if (!stage) {
            fprintf(stderr, "plycount: cannot construct staging path: %s\n",
                    strerror(errno));
            goto done;
        }
        fd = mkstemp(stage);
        if (fd < 0) {
            fprintf(stderr, "plycount: cannot create staging file: %s\n",
                    strerror(errno));
            goto done;
        }
        stage_owned = 1;
        if (mode == MODE_REWRITE_IN_PLACE) {
            if (fchmod(fd, st.st_mode & 0777) ||
                (st.st_gid != (gid_t)-1 && fchown(fd, (uid_t)-1, st.st_gid))) {
                fprintf(stderr, "plycount: %s: cannot preserve file "
                        "permissions or group: %s\n", input,
                        strerror(errno));
                goto done;
            }
        }
        out = fdopen(fd, "wb");
        if (!out) {
            fprintf(stderr, "plycount: cannot open staging stream: %s\n",
                    strerror(errno));
            goto done;
        }
        fd = -1;
    }
    while ((c = fgetc(in)) != EOF) {
        char ch = (char)c;
        if (game.len == 0 ||
            (game.len && game.data[game.len - 1] == '\n')) {
            line_start = game.len;
            line_start_line = current_line;
            line_candidate = (ch == '[');
        }
        if (!append(&game, &ch, 1)) {
            fprintf(stderr, "plycount: %s: game exceeds 64 MiB or "
                    "memory allocation failed\n", input);
            goto done;
        }
        ++bytes;
        if (ch == '\n') {
            if (line_candidate && line_start > 0 &&
                valid_tag_candidate(game.data + line_start,
                                    game.len - line_start)) {
                uint64_t p;
                int res;
                PlyTagInfo tag;
                if (!parse_game(game.data, line_start, game_start_line,
                                games == 0, &p, &res, &tag)) {
                    fprintf(stderr, "plycount: %s: cannot reliably "
                            "parse game boundary\n", input);
                    goto done;
                }
                if (res) {
                    size_t tail = game.len - line_start;
                    Buffer next = {0, 0, 0};
                    if (!append(&next, game.data + line_start, tail)) {
                        free(next.data);
                        goto done;
                    }
                    game.len = line_start;
                    if (game.len && !process_record(mode, out, &game,
                                     games + 1, game_start_line,
                                     games == 0, &verify_stats,
                                     &changes, label, o->verbose)) {
                        free(next.data);
                        goto done;
                    }
                    ++games;
                    if (o->have_limit && games >= o->limit) {
                        if (mode == MODE_REWRITE_IN_PLACE &&
                            !copy_remaining(in, out, &next)) {
                            free(next.data);
                            fprintf(stderr, "plycount: %s: cannot copy "
                                    "unselected games\n", input);
                            goto done;
                        }
                        free(next.data);
                        game.len = 0;
                        limit_reached = 1;
                        break;
                    }
                    free(game.data);
                    game = next;
                    game_start_line = line_start_line;
                }
            }
            if (current_line < UINT64_MAX)
                ++current_line;
            line_candidate = 0;
        }
        if (bytes >= next_progress) {
            report_progress(games, bytes, &last_progress);
            if (UINT64_MAX - bytes < 64u * 1024u * 1024u)
                next_progress = UINT64_MAX;
            else
                next_progress = bytes + 64u * 1024u * 1024u;
        }
    }
    if (ferror(in)) {
        fprintf(stderr, "plycount: %s: input read error: %s\n",
                input, strerror(errno));
        goto done;
    }
    if (game.len && !limit_reached) {
        if (!process_record(mode, out, &game, games + 1,
                            game_start_line, games == 0,
                            &verify_stats, &changes, label,
                            o->verbose)) {
            fprintf(stderr, "plycount: %s: malformed game or "
                    "processing failure\n", input);
            goto done;
        }
        ++games;
    }
    if (!games) {
        fprintf(stderr, "plycount: %s: INPUT contains no PGN games\n",
                input);
        goto done;
    }
    if (mode == MODE_SCAN || mode == MODE_REWRITE_IN_PLACE) {
        struct stat now;
        if (fstat(fileno(in), &now) || !unchanged_file(&st, &now) ||
            lstat(input, &now) || !unchanged_file(&st, &now)) {
            fprintf(stderr, "plycount: %s: INPUT changed while "
                    "processing\n", input);
            goto done;
        }
    }
    if (mode == MODE_REWRITE || mode == MODE_REWRITE_IN_PLACE) {
        int e = 0;
        if (fflush(out))
            e = errno;
        else if (fsync(fileno(out)))
            e = errno;
        if (fclose(out) && !e)
            e = errno;
        out = NULL;
        if (e) {
            fprintf(stderr, "plycount: %s: staging write/close failed: %s\n",
                    input, strerror(e));
            goto done;
        }
        if (mode == MODE_REWRITE) {
            if (!o->force && lstat(output, &st) == 0) {
                fputs("plycount: OUTPUT appeared during processing\n",
                      stderr);
                goto done;
            }
        } else {
            struct stat now;
            if (lstat(input, &now) || !unchanged_file(&st, &now) ||
                (expected && changes != *changed)) {
                fprintf(stderr, "plycount: %s: input or expected "
                        "changes altered before publication\n", input);
                goto done;
            }
        }
        if (rename(stage, output)) {
            fprintf(stderr, "plycount: %s: cannot publish output: %s\n",
                    input, strerror(errno));
            goto done;
        }
        stage_owned = 0;
    }
    if (mode == MODE_VERIFY &&
        (verify_stats.missing || verify_stats.mismatched ||
         verify_stats.invalid || verify_stats.duplicate))
        rc = 1;
    else
        rc = 0;
    if (mode != MODE_SCAN &&
        (o->verbose || mode == MODE_REWRITE))
        print_summary(mode, label, games, &verify_stats, changes);
    if (reported_stats)
        *reported_stats = verify_stats;
    if (reported_games)
        *reported_games = games;
    if (snapshot)
        *snapshot = st;
    if (changed)
        *changed = changes;
done:
    if (out)
        fclose(out);
    if (fd >= 0)
        close(fd);
    if (stage_owned)
        unlink(stage);
    free(stage);
    if (in)
        fclose(in);
    free(game.data);
    return rc;
}

/* Keep a directory heading only when it changes. Avoid repeating long
 * path prefixes when several files from the same directory are checked. */
static void compact_directory(const char *path, const char **previous,
                              size_t *previous_len)
{
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path + 1) : 0;
    if (!*previous || *previous_len != n ||
        (n && memcmp(path, *previous, n) != 0)) {
        if (n)
            fprintf(stderr, "%.*s\n", (int)n, path);
        else
            fputs("./\n", stderr);
    }
    *previous = path;
    *previous_len = n;
}

static void compact_verify(const char *file, int multiple,
                           const VerifyStats *v)
{
    const char *base = multiple && strrchr(file, '/') ?
                       strrchr(file, '/') + 1 : file;
    int bad = v->missing || v->mismatched || v->invalid || v->duplicate;
    fprintf(stderr, "%s  %s: %" PRIu64 " %s", bad ? "FAIL" : "OK  ",
            base, v->checked, v->checked == 1 ? "game" : "games");
    if (!bad) {
        fputs(" verified\n", stderr);
        return;
    }
    fputs(";", stderr);
    if (v->missing)
        fprintf(stderr, " %" PRIu64 " missing", v->missing);
    if (v->mismatched)
        fprintf(stderr, " %" PRIu64 " mismatched", v->mismatched);
    if (v->invalid)
        fprintf(stderr, " %" PRIu64 " invalid", v->invalid);
    if (v->duplicate)
        fprintf(stderr, " %" PRIu64 " duplicate", v->duplicate);
    fputc('\n', stderr);
}

static void compact_in_place(const char *file, int multiple,
                             uint64_t games, uint64_t changes)
{
    const char *base = multiple && strrchr(file, '/') ?
                       strrchr(file, '/') + 1 : file;
    fprintf(stderr, "%s  %s: %" PRIu64 " %s; %" PRIu64 " %s\n",
            changes ? "UPDATED" : "OK     ", base, games,
            games == 1 ? "game" : "games", changes,
            changes == 1 ? "change" : "changes");
}

static void compact_total(int files, int errors,
                          const VerifyStats *v, uint64_t games,
                          uint64_t changes, int is_verify)
{
    fprintf(stderr, "Total: %d %s", files, files == 1 ? "file" : "files");
    if (is_verify) {
        fprintf(stderr, ", %" PRIu64 " games; %" PRIu64 " correct",
                v->checked, v->correct);
        if (v->missing)
            fprintf(stderr, ", %" PRIu64 " missing", v->missing);
        if (v->mismatched)
            fprintf(stderr, ", %" PRIu64 " mismatched", v->mismatched);
        if (v->invalid)
            fprintf(stderr, ", %" PRIu64 " invalid", v->invalid);
        if (v->duplicate)
            fprintf(stderr, ", %" PRIu64 " duplicate", v->duplicate);
    } else
        fprintf(stderr, ", %" PRIu64 " games; %" PRIu64 " changes",
                games, changes);
    if (errors)
        fprintf(stderr, "; %d %s failed to process", errors,
                errors == 1 ? "file" : "files");
    fputc('\n', stderr);
}

int main(int argc, char **argv)
{
    Options o;
    int i, overall = 0, errors = 0;
    const char *last_dir = NULL;
    size_t last_dir_len = 0;
    uint64_t total_games = 0, total_changes = 0;
    VerifyStats total_stats;
    memset(&total_stats, 0, sizeof(total_stats));
    /* Help takes precedence over all operands and option errors. */
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h") ||
            !strcmp(argv[i], "-?")) {
            usage(stdout);
            return 0;
        }
    }
    if (!parse_options(argc, argv, &o)) {
        fputs("Try 'plycount --help' for usage.\n", stderr);
        free(o.files);
        return 2;
    }
    if (o.show_version) {
        puts("plycount 1.3");
        free(o.files);
        return 0;
    }
    if (!o.verify && !o.in_place && same_file(o.files[0], o.files[1])) {
        fputs("plycount: INPUT and OUTPUT refer to the same file\n",
              stderr);
        free(o.files);
        return 2;
    }
    if (!o.verify && !o.in_place) {
        overall = process_file(&o, o.files[0], o.files[1], MODE_REWRITE,
                               NULL, NULL, NULL, NULL, NULL, NULL);
    } else {
        for (i = 0; i < o.file_count; ++i) {
            int r;
            uint64_t games = 0;
            const char *name = o.files[i];
            if (!o.verbose && o.file_count > 1)
                compact_directory(name, &last_dir, &last_dir_len);
            if (o.verify) {
                VerifyStats v;
                memset(&v, 0, sizeof(v));
                r = process_file(&o, name, NULL, MODE_VERIFY,
                                 NULL, NULL, NULL,
                                 o.file_count > 1 ? name : NULL,
                                 &v, &games);
                if (r != 2 && !o.verbose)
                    compact_verify(name, o.file_count > 1, &v);
                if (r != 2) {
                    total_stats.checked += v.checked;
                    total_stats.correct += v.correct;
                    total_stats.missing += v.missing;
                    total_stats.mismatched += v.mismatched;
                    total_stats.invalid += v.invalid;
                    total_stats.duplicate += v.duplicate;
                }
            } else {
                struct stat snapshot;
                uint64_t changes = 0;
                r = process_file(&o, name, NULL, MODE_SCAN, NULL,
                                 &snapshot, &changes, NULL, NULL, &games);
                if (r == 0) {
                    if (!changes) {
                        if (o.verbose)
                            fprintf(stderr, "plycount: %s: no changes needed\n",
                                    name);
                    } else {
                        r = process_file(&o, name, name,
                                         MODE_REWRITE_IN_PLACE, &snapshot,
                                         NULL, &changes, name, NULL, &games);
                    }
                }
                if (r == 0) {
                    total_games += games;
                    total_changes += changes;
                    if (!o.verbose)
                        compact_in_place(name, o.file_count > 1, games, changes);
                }
            }
            if (r == 2) {
                ++errors;
                overall = 2;
            } else if (r == 1 && overall == 0)
                overall = 1;
        }
        if (o.file_count > 1 && !o.verbose)
            compact_total(o.file_count, errors, &total_stats,
                          total_games, total_changes, o.verify);
    }
    free(o.files);
    return overall;
}
