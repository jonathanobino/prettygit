#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <locale.h>
#include <time.h>
#include <unistd.h>

#include "event_input.h"
#include "git_process.h"
#include "app_internal.h"
#include "config.h"
#include "log_graph.h"
#include "log_model.h"
#include "diff_model.h"
#include "diff_layout.h"
#include "diff_query.h"
#include "diff_worker.h"
#include "highlight.h"
#include "inspect_query.h"
#include "log_query.h"
#include "status_model.h"
#include "status_query.h"
#include "text_util.h"
#include "watch.h"

static int checks = 0;
static int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(condition)) {                                                    \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,            \
                    #condition);                                               \
        }                                                                      \
    } while (0)

#define CHECK_STREQ(actual, expected)                                          \
    do {                                                                       \
        const char *actual_ = (actual);                                        \
        checks++;                                                              \
        if (!actual_ || strcmp(actual_, (expected)) != 0) {                    \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: got [%s] want [%s]\n", __FILE__,       \
                    __LINE__, actual_ ? actual_ : "(null)", (expected));       \
        }                                                                      \
    } while (0)

/* Build one framed record: RS f1 US f2 US ... US f6 US parents (no
 * trailing newline); the parents field stays empty here. */
static void record(char *buffer, size_t size, const char *graph_prefix,
                   const char *full, const char *short_hash,
                   const char *author, const char *timestamp,
                   const char *decorations, const char *subject)
{
    snprintf(buffer, size, "%s\036%s\037%s\037%s\037%s\037%s\037%s\037",
             graph_prefix, full, short_hash, author, timestamp, decorations,
             subject);
}

static void test_parse_plain(void)
{
    char text[4096];
    PgPage page;

    snprintf(text, sizeof(text),
             "\036"
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\037"
             "aaaaaaa\037"
             "Alex \xF0\x9F\xA6\x80\037"
             "1700000000\037"
             "HEAD -> main, tag: v1\037"
             "feat(core): add thing\037\n"
             "\036"
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\037"
             "bbbbbbb\037"
             "\037"
             "1699990000\037"
             "\037"
             "fix: empty author & decorations\037\n");
    pg_page_init(&page);
    CHECK(pg_log_parse_output(text, strlen(text), 0, &page) == 0);
    CHECK(page.commit_count == 2);
    CHECK(page.row_count == 2);
    if (page.commit_count == 2) {
        CHECK_STREQ(page.commits[0].full_hash,
                    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        CHECK_STREQ(page.commits[0].short_hash, "aaaaaaa");
        CHECK_STREQ(page.commits[0].author, "Alex \xF0\x9F\xA6\x80");
        CHECK(page.commits[0].timestamp == 1700000000LL);
        /* TZ is pinned to UTC in main: 2023-11-14 is day 318 (yday 317). */
        CHECK(page.commits[0].date_valid == 1);
        CHECK(page.commits[0].date_year == 2023);
        CHECK(page.commits[0].date_yday == 317);
        CHECK_STREQ(page.commits[0].decorations, "HEAD -> main, tag: v1");
        CHECK_STREQ(page.commits[0].subject, "feat(core): add thing");
        CHECK_STREQ(page.commits[1].author, "");
        CHECK_STREQ(page.commits[1].decorations, "");
        CHECK(page.rows[0].is_commit == 1);
        CHECK(page.rows[0].commit_index == 0);
        CHECK(page.rows[1].commit_index == 1);
    }
    pg_page_free(&page);

    /* Empty output is a valid empty page. */
    pg_page_init(&page);
    CHECK(pg_log_parse_output("", 0, 0, &page) == 0);
    CHECK(page.commit_count == 0 && page.row_count == 0);
    pg_page_free(&page);

    /* SHA-256-length IDs are preserved verbatim. */
    {
        char one[1024];
        record(one, sizeof(one), "",
               "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
               "01234567", "A U Thor", "42", "", "sha256 subject");
        pg_page_init(&page);
        CHECK(pg_log_parse_output(one, strlen(one), 0, &page) == 0);
        CHECK(page.commit_count == 1);
        if (page.commit_count == 1) {
            CHECK(strlen(page.commits[0].full_hash) == 64);
            CHECK(page.commits[0].timestamp == 42);
        }
        pg_page_free(&page);
    }
}

static void test_parse_malformed(void)
{
    PgPage page;
    const char *cases[] = {
        /* missing record separator in plain mode */
        "not a record\n",
        /* too few fields */
        "\036" "abc\037def\037ghi\n",
        "\036" "a\037" "b\037" "c\0371\037\037s\n",
        /* too many fields */
        "\036" "a\037" "b\037" "c\0371\037\037s\037p\037extra\n",
        /* non-numeric timestamp */
        "\036" "aaaa\037" "aaaa\037Author\03712x\037\037subject\037\n",
        /* empty timestamp */
        "\036" "aaaa\037" "aaaa\037Author\037\037\037subject\037\n",
        /* empty full hash */
        "\036\037" "aaaa\037Author\0371\037\037subject\037\n",
        /* blank line in plain mode */
        "\n",
        /* graph prefix without --graph */
        "* \036" "aaaa\037" "aaaa\037Author\0371\037\037subject\037\n",
    };
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pg_page_init(&page);
        CHECK(pg_log_parse_output(cases[i], strlen(cases[i]), 0, &page) != 0);
        pg_page_free(&page);
    }

    /* Negative (pre-epoch) timestamps are accepted. */
    pg_page_init(&page);
    CHECK(pg_log_parse_output("\036" "aaaa\037" "aaaa\037A\037-3600\037\037"
                              "old\037\n",
                              strlen("\036" "aaaa\037" "aaaa\037A\037-3600"
                                     "\037\037" "old\037\n"),
                              0, &page) == 0);
    if (page.commit_count == 1) {
        CHECK(page.commits[0].timestamp == -3600);
        CHECK(page.commits[0].date_valid == 1);
        CHECK(page.commits[0].date_year == 1969);
        CHECK(page.commits[0].date_yday == 364);
    }
    pg_page_free(&page);
}

static void test_parse_graph(void)
{
    char text[4096];
    PgPage page;
    int status;

    snprintf(text, sizeof(text),
             "*   \036"
             "mmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmmm\037"
             "mmmmmmm\037"
             "Alex\037" "1700000300\037HEAD -> main\037merge feature\037\n"
             "|\\\n"
             "| * \036"
             "ffffffffffffffffffffffffffffffffffffffff\037"
             "fffffff\037"
             "Alex\037" "1700000200\037feature\037" "feature work\037\n"
             "* | \036"
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\037"
             "bbbbbbb\037"
             "Alex\037" "1700000100\037\037main work\037\n"
             "|/  \n"
             "   \n"
             "* \036"
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\037"
             "aaaaaaa\037"
             "Alex\037" "1700000000\037\037" "first\037\n");
    pg_page_init(&page);
    status = pg_log_parse_output(text, strlen(text), 1, &page);
    CHECK(status == 0);
    CHECK(page.commit_count == 4);
    /* rows: commit, connector |\ , commit, commit, connector |/, commit.
     * The all-spaces line is skipped. */
    CHECK(page.row_count == 6);
    if (page.row_count == 6) {
        CHECK(page.rows[0].is_commit == 1 && page.rows[0].commit_index == 0);
        CHECK_STREQ(page.rows[0].graph, "*");
        CHECK(page.rows[1].is_commit == 0);
        CHECK_STREQ(page.rows[1].graph, "|\\");
        CHECK(page.rows[2].is_commit == 1 && page.rows[2].commit_index == 1);
        CHECK_STREQ(page.rows[2].graph, "| *");
        CHECK(page.rows[3].is_commit == 1 && page.rows[3].commit_index == 2);
        CHECK_STREQ(page.rows[3].graph, "* |");
        CHECK(page.rows[4].is_commit == 0);
        CHECK_STREQ(page.rows[4].graph, "|/");
        CHECK(page.rows[5].is_commit == 1 && page.rows[5].commit_index == 3);
        CHECK_STREQ(page.rows[5].graph, "*");
    }
    pg_page_free(&page);
}

/* Build a page of commit records (parents included) and lay it out. */
static void build_layout_page(PgPage *page, const char *const *hashes,
                              const char *const *parents, size_t count)
{
    char text[8192];
    size_t i;
    int off = 0;

    text[0] = '\0';
    for (i = 0; i < count && off < (int)sizeof(text) - 4; i++) {
        off += snprintf(text + off, sizeof(text) - (size_t)off,
                        "\036%s\037h%zu\037Author\0371700000000\037\037"
                        "commit %c\037%s\n",
                        hashes[i], i, (char)('A' + (int)i), parents[i]);
    }
    pg_page_init(page);
    CHECK(pg_log_parse_output(text, strlen(text), 1, page) == 0);
    pg_graph_layout_page(page, 0);
}

static void check_graph_cells(const PgPage *page, size_t row, const char *want,
                              const unsigned char *lanes, size_t lanes_len)
{
    size_t i;

    CHECK_STREQ(page->rows[row].graph, want);
    if (!page->rows[row].graph_lanes) {
        CHECK(page->rows[row].graph_lanes != NULL);
        return;
    }
    for (i = 0; i < lanes_len; i++) {
        if (page->rows[row].graph_lanes[i] != lanes[i]) {
            break;
        }
    }
    CHECK(i == lanes_len);
}

static void test_log_graph(void)
{
    /* Linear history: one lane, muted primary slot; the pure-vertical
     * padding rows are skipped, so commits pack two rows apiece. */
    {
        const char *hashes[] = {"hash-a", "hash-b", "hash-c"};
        const char *parents[] = {"hash-b", "hash-c", ""};
        PgPage page;
        build_layout_page(&page, hashes, parents, 3);
        CHECK(page.row_count == 3);
        check_graph_cells(&page, 0, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 1, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 2, "●", (const unsigned char[]){0x81}, 1);
        pg_page_free(&page);
    }

    /* Branch and merge: the second parent spawns on the padding row
     * (kept), the straight padding rows are skipped and both lanes
     * converge on the common parent. */
    {
        const char *hashes[] = {"hash-m", "hash-p", "hash-c", "hash-r"};
        const char *parents[] = {"hash-p hash-c", "hash-r", "hash-r", ""};
        PgPage page;
        build_layout_page(&page, hashes, parents, 4);
        CHECK(page.row_count == 6);
        check_graph_cells(&page, 0, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 1, "├─╮",
                          (const unsigned char[]){1, 2, 2}, 3);
        check_graph_cells(&page, 2, "● │",
                          (const unsigned char[]){0x81, 0, 2}, 3);
        check_graph_cells(&page, 3, "│ ●",
                          (const unsigned char[]){1, 0, 0x82}, 3);
        check_graph_cells(&page, 4, "● │",
                          (const unsigned char[]){0x81, 0, 2}, 3);
        check_graph_cells(&page, 5, "──╯",
                          (const unsigned char[]){2, 2, 2}, 3);
        pg_page_free(&page);
    }

    /* Reattach into an existing lane: the second parent's edge bends
     * left into the column already awaiting it, while the merge's own
     * lane descends through the junction. */
    {
        const char *hashes[] = {"hash-a", "hash-m", "hash-c"};
        const char *parents[] = {"hash-x", "hash-c hash-x", ""};
        PgPage page;
        build_layout_page(&page, hashes, parents, 3);
        CHECK(page.row_count == 4);
        check_graph_cells(&page, 0, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 1, "│ ●",
                          (const unsigned char[]){1, 0, 0x82}, 3);
        check_graph_cells(&page, 2, "├─┤",
                          (const unsigned char[]){1, 1, 2}, 3);
        check_graph_cells(&page, 3, "│ ●",
                          (const unsigned char[]){1, 0, 0x82}, 3);
        pg_page_free(&page);
    }

    /* Octopus merge: the first parent inherits the column, the other
     * two spawn with drops on one padding row; the straight padding
     * rows before each branch commit are skipped, and the merging
     * lanes bend in below the root. */
    {
        const char *hashes[] = {"hash-m", "hash-a", "hash-b", "hash-c",
                                "hash-r"};
        const char *parents[] = {"hash-a hash-b hash-c", "hash-r", "hash-r",
                                 "hash-r", ""};
        PgPage page;
        build_layout_page(&page, hashes, parents, 5);
        CHECK(page.row_count == 7);
        check_graph_cells(&page, 1, "├─┬─╮",
                          (const unsigned char[]){1, 2, 2, 3, 3}, 5);
        check_graph_cells(&page, 6, "──┴─╯",
                          (const unsigned char[]){2, 2, 2, 3, 3}, 5);
        pg_page_free(&page);
    }

    /* --first-parent layout: a single lane, no spawn rows. */
    {
        char text[4096];
        PgPage page;
        int off;

        off = snprintf(text, sizeof(text),
                       "\036hash-a\037ha\037Author\0371700000000\037\037"
                       "one\037hash-b\n"
                       "\036hash-b\037hb\037Author\0371700000000\037\037"
                       "two\037hash-c hash-d\n"
                       "\036hash-c\037hc\037Author\0371700000000\037\037"
                       "three\037\n");
        (void)off;
        pg_page_init(&page);
        CHECK(pg_log_parse_output(text, strlen(text), 1, &page) == 0);
        pg_graph_layout_page(&page, 1);
        CHECK(page.row_count == 3);
        check_graph_cells(&page, 0, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 1, "●", (const unsigned char[]){0x81}, 1);
        check_graph_cells(&page, 2, "●", (const unsigned char[]){0x81}, 1);
        pg_page_free(&page);
    }

    /* Second-line continuation: downward edges stay, the rest goes. */
    {
        char *copy;

        copy = pg_graph_continuation("|\\");
        CHECK_STREQ(copy, "| ");
        free(copy);
        copy = pg_graph_continuation("├─╮");
        CHECK_STREQ(copy, "│ │");
        free(copy);
        copy = pg_graph_continuation("●─┴─╮");
        CHECK_STREQ(copy, "│   │");
        free(copy);
        copy = pg_graph_continuation("├─┼─╯");
        CHECK_STREQ(copy, "│ │  ");
        free(copy);
        copy = pg_graph_continuation(NULL);
        CHECK_STREQ(copy, "");
        free(copy);
    }
}

static void test_matches(void)
{
    PgCommit commit;

    memset(&commit, 0, sizeof(commit));
    commit.subject = "feat(core): Add Responsive Layout";
    commit.author = "Alex Example";
    commit.full_hash = "0123456789abcdef0123456789abcdef01234567";
    commit.short_hash = "0123456";
    commit.decorations = "HEAD -> feature/layout";
    CHECK(pg_commit_matches_query(&commit, "responsive"));
    CHECK(pg_commit_matches_query(&commit, "ALEX"));
    CHECK(pg_commit_matches_query(&commit, "0123456789ab"));
    CHECK(pg_commit_matches_query(&commit, "feature/layout"));
    CHECK(!pg_commit_matches_query(&commit, "missing"));
    CHECK(!pg_commit_matches_query(&commit, ""));
    /* Fields above are string literals; nothing to free. */
}

static void test_relative_time(void)
{
    char buffer[64];
    const long long now = 1700000000LL;
    struct {
        long long ago;
        const char *expected;
    } cases[] = {
        {0, "0 seconds ago"},   {1, "1 second ago"},
        {59, "59 seconds ago"}, {60, "1 minute ago"},
        {119, "1 minute ago"},  {3599, "59 minutes ago"},
        {3600, "1 hour ago"},   {7200, "2 hours ago"},
        {86399, "23 hours ago"}, {86400, "1 day ago"},
        {6 * 86400LL, "6 days ago"}, {7 * 86400LL, "1 week ago"},
        {29 * 86400LL, "4 weeks ago"}, {30 * 86400LL, "1 month ago"},
        {364 * 86400LL, "12 months ago"}, {365 * 86400LL, "1 year ago"},
        {3 * 365 * 86400LL, "3 years ago"},
    };
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pg_format_relative_time(now - cases[i].ago, now, buffer,
                                sizeof(buffer));
        CHECK_STREQ(buffer, cases[i].expected);
    }
    pg_format_relative_time(now + 60, now, buffer, sizeof(buffer));
    CHECK_STREQ(buffer, "in the future");
}

static void test_text(void)
{
    char *result;
    char buffer_ok[32];

    result = pg_text_sanitize("plain");
    CHECK_STREQ(result, "plain");
    free(result);

    /* ESC and other controls become '?'; tab becomes a space. */
    result = pg_text_sanitize("a\x1b[31mb\x07\tc\x7f\x01");
    CHECK_STREQ(result, "a?[31mb? c??");
    free(result);

    /* Invalid UTF-8 bytes become '?'. */
    result = pg_text_sanitize("x\xFF\xFEy");
    CHECK_STREQ(result, "x??y");
    free(result);

    /* Overlong encodings are rejected. */
    result = pg_text_sanitize("\xC0\xAF");
    CHECK_STREQ(result, "??");
    free(result);

    /* Widths: ASCII 1, CJK 2, crab emoji 2, combining mark 0. */
    CHECK(pg_text_width("abc") == 3);
    CHECK(pg_text_width("\xE4\xB8\xAD") == 2);          /* U+4E2D */
    CHECK(pg_text_width("\xF0\x9F\xA6\x80") == 2);      /* U+1F980 */
    CHECK(pg_text_width("e\xCC\x81") == 1);            /* e + U+0301 */
    CHECK(pg_text_width("\x1b[31m") == 5);             /* sanitized */
    CHECK(pg_text_width("") == 0);

    /* Clipping: exact fit is not truncated. */
    result = pg_text_clip("abc", 3);
    CHECK_STREQ(result, "abc");
    free(result);
    result = pg_text_clip("abcdef", 3);
    CHECK_STREQ(result, "ab\xE2\x80\xA6");
    CHECK(pg_text_width(result) == 3);
    free(result);
    result = pg_text_clip("abcdef", 1);
    CHECK_STREQ(result, "\xE2\x80\xA6");
    free(result);
    result = pg_text_clip("abcdef", 0);
    CHECK_STREQ(result, "");
    free(result);
    /* Wide char near the boundary: budget 3, "a" + crab(2) = 3 fits;
     * adding U+4E2D(2) truncates with the crab replaced by ellipsis. */
    result = pg_text_clip("a\xF0\x9F\xA6\x80\xE4\xB8\xAD", 3);
    CHECK_STREQ(result, "a\xE2\x80\xA6");
    free(result);
    /* Control characters are sanitized before clipping. */
    result = pg_text_clip("\x1b[31mred", 4);
    CHECK(pg_text_width(result) <= 4);
    CHECK(strchr(result, '\x1b') == NULL);
    free(result);

    /* Horizontal-scroll clipping: skip cells, wide-char straddle. */
    result = pg_text_clip_offset("abcdefghij", 3, 4);
    CHECK_STREQ(result, "def\xE2\x80\xA6");
    free(result);
    result = pg_text_clip_offset("a\xF0\x9F\xA6\x80" "bcd", 2, 3);
    CHECK_STREQ(result, " b\xE2\x80\xA6");
    free(result);
    result = pg_text_clip_offset("abc", 10, 5);
    CHECK_STREQ(result, "");
    free(result);
    result = pg_text_clip_offset("abcdefghij", 0, 4);
    CHECK_STREQ(result, "abc\xE2\x80\xA6");
    free(result);

    /* Grapheme clusters occupy one glyph's cells, not one per code point. */
    CHECK(pg_text_width("👨‍👩‍👧") == 2);
    CHECK(pg_text_width("👋🏽") == 2);
    CHECK(pg_text_width("🇮🇹") == 2);
    CHECK(pg_text_width("1️⃣") == 2);
    CHECK(pg_text_width("☀️") == 2);
    CHECK(pg_text_width("✨✅") == 4);
    CHECK(pg_text_width("✨️") == 2);
    CHECK(pg_text_width("♻") == 1);
    result = pg_text_clip("a✨b", 3);
    CHECK_STREQ(result, "a…");
    free(result);
    result = pg_text_clip_offset("✅abc", 1, 4);
    CHECK_STREQ(result, " abc");
    free(result);
    result = pg_text_clip("👨‍👩‍👧abc", 4);
    CHECK_STREQ(result, "👨‍👩‍👧a\xE2\x80\xA6");
    free(result);

    /* Search maps raw matches through sanitization and both clip edges. */
    char *mask;
    result = pg_text_clip_search("AbAbaX", 1, 4, NULL, "aba", &mask);
    CHECK_STREQ(result, "bAb…");
    CHECK(mask && !memcmp(mask, "\1\1\1\0\0\0", 6));
    free(mask);
    free(result);
    result = pg_text_clip_search("界Ae\xCC\x81 A", 1, 8, NULL, "a", &mask);
    CHECK_STREQ(result, " Ae\xCC\x81 A");
    CHECK(mask && !memcmp(mask, "\0\1\0\0\0\0\1", 7));
    free(mask);
    free(result);
    result = pg_text_clip_search("e\xCC\x81!", 0, 4, NULL, "\xCC\x81", &mask);
    CHECK(mask && !memcmp(mask, "\1\1\1\0", 4));
    free(mask);
    free(result);
    result = pg_text_clip_search("x\ty\033", 0, 8, NULL, " ", &mask);
    CHECK_STREQ(result, "x y?");
    CHECK(!mask);
    free(mask);
    free(result);

    /* Local readable dates (TZ pinned to UTC in main). */
    pg_format_local_date(1700000000LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "Nov 14, 2023");
    pg_format_local_date(-3600LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "Dec 31, 1969");

    /* Local readable date and time. */
    pg_format_local_datetime(1700000000LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "Nov 14, 2023 22:13");
    pg_format_local_datetime(-3600LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "Dec 31, 1969 23:00");

    /* Case-insensitive contains. */
    CHECK(pg_ascii_case_insensitive_contains("Hello World", "world"));
    CHECK(pg_ascii_case_insensitive_contains("Hello", "HELLO"));
    CHECK(!pg_ascii_case_insensitive_contains("Hello", "bye"));
    CHECK(pg_ascii_case_insensitive_contains("Hello", ""));
}

static PgLogOptions parse_or_fail(const char *argv_text[], int count)
{
    /* Helper builds a mutable argv view over the literal array. */
    static char *storage[32];
    PgLogOptions options;
    char *error = NULL;
    int i;
    int result;

    for (i = 0; i < count; i++) {
        storage[i] = (char *)argv_text[i];
    }
    result = pg_log_parse_options(count, storage, 1, &options, &error);
    CHECK(result == 0);
    free(error);
    return options;
}

static void check_argv(char **argv, size_t argc, const char *expected[],
                       size_t expected_count)
{
    size_t i;

    CHECK(argc == expected_count);
    if (argc == expected_count) {
        for (i = 0; i < expected_count; i++) {
            CHECK_STREQ(argv[i], expected[i]);
        }
    }
    CHECK(argv[argc] == NULL);
}

static void test_options_and_argv(void)
{
    PgLogOptions options;
    char **argv;
    size_t argc = 0;
    size_t requested = 0;

    /* Default: no args -> --all inserted at argv build time. */
    {
        const char *args[] = {"log"};
        options = parse_or_fail(args, 1);
        CHECK(options.graph == 0 && options.all_flag == 0);
        CHECK(options.max_count == -1);
        CHECK(options.group_by_day == 1);
        CHECK(options.revision_count == 0);
        argv = pg_log_build_argv(&options, 0, 500, &argc);
        CHECK(argv != NULL);
        if (argv) {
            int found_all = 0;
            size_t i;
            for (i = 0; i < argc; i++) {
                if (strcmp(argv[i], "--all") == 0) {
                    found_all = 1;
                }
                CHECK(strcmp(argv[i], "--graph") != 0);
            }
            CHECK(found_all);
            pg_log_free_argv(argv, argc);
        }
        pg_log_options_free(&options);
    }

    /* --no-group-by-day starts without headers; display-only and order wins. */
    {
        const char *args[] = {"log", "--no-group-by-day", "HEAD"};
        options = parse_or_fail(args, 3);
        CHECK(options.group_by_day == 0);
        argv = pg_log_build_argv(&options, 0, 500, &argc);
        CHECK(argv != NULL);
        if (argv) {
            size_t i;
            for (i = 0; i < argc; i++) {
                CHECK(strcmp(argv[i], "--group-by-day") != 0);
                CHECK(strcmp(argv[i], "--no-group-by-day") != 0);
            }
            pg_log_free_argv(argv, argc);
        }
        pg_log_options_free(&options);

        {
            const char *both[] = {"log", "--no-group-by-day",
                                  "--group-by-day"};
            options = parse_or_fail(both, 3);
            CHECK(options.group_by_day == 1);
            pg_log_options_free(&options);
        }
        {
            const char *both[] = {"log", "--group-by-day",
                                  "--no-group-by-day"};
            options = parse_or_fail(both, 3);
            CHECK(options.group_by_day == 0);
            pg_log_options_free(&options);
        }
    }

    /* Explicit revision restricts scope: no --all. */
    {
        const char *args[] = {"log", "HEAD"};
        options = parse_or_fail(args, 1 + 1);
        argv = pg_log_build_argv(&options, 0, 500, &argc);
        CHECK(argv != NULL);
        if (argv) {
            int found_all = 0;
            size_t i;
            for (i = 0; i < argc; i++) {
                if (strcmp(argv[i], "--all") == 0) {
                    found_all = 1;
                }
            }
            CHECK(!found_all);
            CHECK_STREQ(argv[argc - 1], "HEAD");
            pg_log_free_argv(argv, argc);
        }
        pg_log_options_free(&options);
    }

    /* All supported flags + range revision + pathspec. */
    {
        const char *args[] = {"log", "--graph", "--all", "--no-merges",
                              "--first-parent", "--group-by-day", "-n",
                              "100", "main..HEAD", "--", "src/", "-weird"};
        const char *expected[] = {
            "git", "--no-pager", "log",
            "--format=%x1e%H%x1f%h%x1f%an%x1f%ct%x1f%D%x1f%s%x1f%P",
            "--color=never", "--no-ext-diff", "--no-textconv",
            "--encoding=UTF-8", "--topo-order", "--max-count=100", "--all",
            "--no-merges", "--first-parent", "main..HEAD", "--", "src/",
            "-weird"};
        options = parse_or_fail(args, (int)(sizeof(args) / sizeof(args[0])));
        CHECK(options.graph == 1 && options.no_merges == 1 &&
              options.first_parent == 1);
        /* Day grouping is display-only: set here, absent from Git argv
         * (the exact expected argv below contains no --group-by-day). */
        CHECK(options.group_by_day == 1);
        CHECK(options.max_count == 100);
        CHECK(options.pathspec_count == 2);
        CHECK_STREQ(options.pathspecs[1], "-weird");
        argv = pg_log_build_argv(&options, 0, 100, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_log_free_argv(argv, argc);
        }
        /* Paging with an explicit limit: skip past the first page. */
        argv = pg_log_build_argv(&options, 100, 0, &argc);
        if (argv) {
            pg_log_free_argv(argv, argc);
        }
        CHECK(pg_log_page_request(&options, 0, &requested) == 1 &&
              requested == 100);
        CHECK(pg_log_page_request(&options, 100, &requested) == 0);
        CHECK(pg_log_page_request(&options, 99, &requested) == 1 &&
              requested == 1);
        pg_log_options_free(&options);
    }

    /* Attached -n and paging offsets. */
    {
        const char *args[] = {"log", "-n25"};
        options = parse_or_fail(args, 2);
        CHECK(options.max_count == 25);
        argv = pg_log_build_argv(&options, 500, 25, &argc);
        CHECK(argv != NULL);
        if (argv) {
            int found_skip = 0;
            size_t i;
            for (i = 0; i < argc; i++) {
                if (strcmp(argv[i], "--skip=500") == 0) {
                    found_skip = 1;
                }
            }
            CHECK(found_skip);
            pg_log_free_argv(argv, argc);
        }
        pg_log_options_free(&options);
    }

    /* Unlimited paging always requests a full page. */
    {
        const char *args[] = {"log"};
        options = parse_or_fail(args, 1);
        CHECK(pg_log_page_request(&options, 999999, &requested) == 1 &&
              requested == PG_LOG_PAGE_SIZE);
        pg_log_options_free(&options);
    }

    /* Count argv mirrors scope flags without format/max/skip/graph. */
    {
        const char *args[] = {"log", "--no-merges", "HEAD"};
        const char *expected[] = {"git", "--no-pager", "rev-list", "--count",
                                  "--no-merges", "HEAD"};
        options = parse_or_fail(args, 3);
        argv = pg_log_build_count_argv(&options, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_log_free_argv(argv, argc);
        }
        pg_log_options_free(&options);
    }
}

static int parse_expect(const char *argv_text[], int count)
{
    static char *storage[32];
    PgLogOptions options;
    char *error = NULL;
    int i;
    int result;

    for (i = 0; i < count; i++) {
        storage[i] = (char *)argv_text[i];
    }
    result = pg_log_parse_options(count, storage, 1, &options, &error);
    free(error);
    if (result == 0) {
        pg_log_options_free(&options);
    }
    return result;
}

static void test_options_rejected(void)
{
    const char *bad_flag[] = {"log", "--pretty=raw"};
    const char *bad_short[] = {"log", "-p"};
    const char *bad_value[] = {"log", "-n", "abc"};
    const char *missing_value[] = {"log", "-n"};
    const char *negative[] = {"log", "--max-count=-1"};
    const char *dash_revision[] = {"log", "-somebranch"};
    const char *ok_help[] = {"log", "--help"};

    CHECK(parse_expect(bad_flag, 2) == -1);
    CHECK(parse_expect(bad_short, 2) == -1);
    CHECK(parse_expect(bad_value, 3) == -1);
    CHECK(parse_expect(missing_value, 2) == -1);
    CHECK(parse_expect(negative, 2) == -1);
    CHECK(parse_expect(dash_revision, 2) == -1);
    CHECK(parse_expect(ok_help, 2) == 1);
}

static void test_diff_worker(void)
{
    PgDiffWorker worker;
    PgDiffOptions options;
    PgDiffFileEntry entry = {.path = "obsolete"};
    char path[] = "/tmp/prettygit-worker-XXXXXX";
    int fd = mkstemp(path);

    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    CHECK(write(fd, "preview\n", 8) == 8);
    close(fd);
    pg_diff_options_for_preview(&options, path);
    pg_diff_worker_init(&worker);
    CHECK(pg_diff_worker_start(&worker, &options, &entry));
    entry.path = "current";
    if (pg_diff_worker_start(&worker, &options, &entry)) {
        struct pollfd ready = {worker.notify[0], POLLIN, 0};
        CHECK(poll(&ready, 1, 2000) == 1);
        PgDiffJob *job = pg_diff_worker_take(&worker);
        CHECK(job && job->result == 0 && job->patch.line_count == 1);
        if (job) {
            CHECK_STREQ(job->path, "current");
            pg_diff_job_free(job);
        }
        CHECK(poll(&ready, 1, 0) == 0);
    } else {
        CHECK(0);
    }
    pg_diff_worker_destroy(&worker);
    pg_diff_options_free(&options);
    unlink(path);
}

static void test_git_process(void)
{
    PgGitResult result;
    int status;
    char *version_argv[] = {"git", "--version", NULL};
    char *missing_argv[] = {"prettygit-nonexistent-program-xyz", NULL};
    char *yes_argv[] = {"yes", NULL};
    char *bad_git_argv[] = {"git", "--no-pager", "log", "--definitely-bogus",
                            NULL};

    atomic_bool cancel;
    atomic_init(&cancel, 1);
    status = pg_git_run_cancelable(yes_argv, 1024, 1024, &result, &cancel);
    CHECK(status == PG_GIT_CANCELLED);
    pg_git_result_free(&result);

    status = pg_git_run(version_argv, 65536, 65536, &result);
    CHECK(status == PG_GIT_OK);
    CHECK(result.exit_code_valid && result.exit_code == 0);
    CHECK(result.output &&
          strncmp(result.output, "git version", 11) == 0);
    pg_git_result_free(&result);

    status = pg_git_run(missing_argv, 65536, 65536, &result);
    CHECK(status == PG_GIT_SPAWN_FAILED);
    pg_git_result_free(&result);

    /* Output bound: a chatty child is killed, not buffered unboundedly. */
    status = pg_git_run(yes_argv, 1024, 1024, &result);
    CHECK(status == PG_GIT_OUTPUT_TOO_LARGE);
    CHECK(result.output == NULL);
    pg_git_result_free(&result);

    /* Nonzero exit and stderr are captured for reporting. */
    status = pg_git_run(bad_git_argv, 65536, 65536, &result);
    CHECK(status == PG_GIT_OK);
    CHECK(result.exit_code_valid && result.exit_code != 0);
    CHECK(result.error_len > 0);
    pg_git_result_free(&result);

    /* Large stdin (> pipe buffer) is fed without blocking output drain. */
    {
        size_t length = 200000;
        char *input = malloc(length);
        char *cat_argv[] = {"cat", NULL};
        char *true_argv[] = {"true", NULL};
        size_t i;

        CHECK(input != NULL);
        if (input) {
            for (i = 0; i < length; i++) {
                input[i] = (char)('a' + (i % 26));
            }
            status = pg_git_run_with_input(cat_argv, input, length,
                                           length + 16, 4096, &result);
            CHECK(status == PG_GIT_OK);
            CHECK(result.exit_code_valid && result.exit_code == 0);
            CHECK(result.output_len == length);
            CHECK(result.output &&
                  memcmp(result.output, input, length) == 0);
            pg_git_result_free(&result);

            status = pg_git_run_with_input(cat_argv, input, length, 1000,
                                           4096, &result);
            CHECK(status == PG_GIT_OUTPUT_TOO_LARGE);
            CHECK(result.output == NULL);
            pg_git_result_free(&result);

            status = pg_git_run_with_input(true_argv, input, length, 4096,
                                           4096, &result);
            CHECK(status == PG_GIT_OK);
            CHECK(result.exit_code_valid && result.exit_code == 0);
            CHECK(result.output_len == 0);
            pg_git_result_free(&result);
            free(input);
        }
    }
}

static const PgStatusEntry *find_entry(const PgStatus *status,
                                       PgStatusGroup group,
                                       const char *path)
{
    size_t i;
    for (i = 0; i < status->entry_count; i++) {
        if (status->entries[i].group == group &&
            strcmp(status->entries[i].path, path) == 0) {
            return &status->entries[i];
        }
    }
    return NULL;
}

static void test_status_parse(void)
{
    static const char data[] =
        "# branch.oid 0123456789abcdef0123456789abcdef01234567\0"
        "# branch.head main\0"
        "# branch.upstream origin/main\0"
        "# branch.ab +2 -1\0"
        "1 .M N... 100644 100644 100644 aaaa bbbb unstaged file.txt\0"
        "1 M. N... 100644 100644 100644 aaaa bbbb staged.txt\0"
        "1 MM N... 100644 100644 100644 aaaa bbbb both.txt\0"
        "1 A. N... 000000 100644 100644 0000 bbbb added.txt\0"
        "2 R. N... 100644 100644 100644 aaaa bbbb R100 new name.txt\0"
        "old name.txt\0"
        "1 .D N... 100644 100644 000000 aaaa 0000 deleted.txt\0"
        "u UU N... 100644 100644 100644 100644 h1 h2 h3 conflicted.txt\0"
        "? untracked-\xC3\xBC.txt\0"
        "! ignored.log\0";
    PgStatus status;
    const PgStatusEntry *entry;

    pg_status_init(&status);
    CHECK(pg_status_parse_output(data, sizeof(data) - 1, &status) == 0);
    CHECK_STREQ(status.oid, "0123456789abcdef0123456789abcdef01234567");
    CHECK_STREQ(status.head, "main");
    CHECK_STREQ(status.upstream, "origin/main");
    CHECK(status.ahead == 2 && status.behind == 1 && status.has_ab);
    CHECK(!status.detached && !status.unborn);
    /* .M, M., MM x2, A., R., .D, u, ? = 9; ignored excluded. */
    CHECK(status.entry_count == 9);

    entry = find_entry(&status, PG_STATUS_GROUP_UNSTAGED, "unstaged file.txt");
    CHECK(entry && entry->code == 'M');
    entry = find_entry(&status, PG_STATUS_GROUP_STAGED, "staged.txt");
    CHECK(entry && entry->code == 'M');
    entry = find_entry(&status, PG_STATUS_GROUP_STAGED, "both.txt");
    CHECK(entry && entry->code == 'M');
    entry = find_entry(&status, PG_STATUS_GROUP_UNSTAGED, "both.txt");
    CHECK(entry && entry->code == 'M');
    entry = find_entry(&status, PG_STATUS_GROUP_STAGED, "added.txt");
    CHECK(entry && entry->code == 'A');
    entry = find_entry(&status, PG_STATUS_GROUP_STAGED, "new name.txt");
    CHECK(entry && entry->code == 'R');
    if (entry) {
        CHECK_STREQ(entry->orig_path, "old name.txt");
    }
    entry = find_entry(&status, PG_STATUS_GROUP_UNSTAGED, "deleted.txt");
    CHECK(entry && entry->code == 'D');
    entry = find_entry(&status, PG_STATUS_GROUP_CONFLICTED, "conflicted.txt");
    CHECK(entry && entry->code == 'U');
    if (entry) {
        CHECK(entry->conflict_x == 'U' && entry->conflict_y == 'U');
    }
    entry = find_entry(&status, PG_STATUS_GROUP_UNTRACKED,
                       "untracked-\xC3\xBC.txt");
    CHECK(entry && entry->code == '?');
    CHECK(find_entry(&status, PG_STATUS_GROUP_UNTRACKED, "ignored.log") ==
          NULL);
    pg_status_free(&status);

    /* Detached HEAD. */
    {
        static const char detached[] =
            "# branch.oid abcdef0123456789\0"
            "# branch.head (detached)\0";
        pg_status_init(&status);
        CHECK(pg_status_parse_output(detached, sizeof(detached) - 1,
                                     &status) == 0);
        CHECK(status.detached);
        CHECK(!status.unborn);
        pg_status_free(&status);
    }

    /* Unborn HEAD. */
    {
        static const char unborn[] =
            "# branch.oid (initial)\0"
            "# branch.head main\0"
            "? new.txt\0";
        pg_status_init(&status);
        CHECK(pg_status_parse_output(unborn, sizeof(unborn) - 1,
                                     &status) == 0);
        CHECK(status.unborn && !status.detached);
        CHECK(status.entry_count == 1);
        pg_status_free(&status);
    }

    /* Empty output parses as a clean status with no headers. */
    pg_status_init(&status);
    CHECK(pg_status_parse_output("", 0, &status) == 0);
    CHECK(status.entry_count == 0 && status.head == NULL);
    pg_status_free(&status);

    /* Matching: path and rename source, case-insensitive. */
    {
        PgStatusEntry manual;
        memset(&manual, 0, sizeof(manual));
        manual.path = "src/New File.txt";
        manual.orig_path = "src/old.txt";
        CHECK(pg_status_entry_matches_query(&manual, "new file"));
        CHECK(pg_status_entry_matches_query(&manual, "OLD.TXT"));
        CHECK(!pg_status_entry_matches_query(&manual, "missing"));
        CHECK(!pg_status_entry_matches_query(&manual, ""));
    }
}

static void test_status_malformed(void)
{
    PgStatus status;
    static const char unknown_kind[] = "9 foo\0";
    static const char bad_xy[] = "1 . N... a b c d e path\0";
    static const char both_dot[] = "1 .. N... a b c d e path\0";
    static const char rename_no_orig[] =
        "2 R. N... 100644 100644 100644 aaaa bbbb R100 new.txt\0";
    static const char bad_ab[] = "# branch.ab +x -1\0";

    pg_status_init(&status);
    CHECK(pg_status_parse_output("1 .M N... a b c d e path",
                                 strlen("1 .M N... a b c d e path"),
                                 &status) != 0);
    pg_status_free(&status);

    pg_status_init(&status);
    CHECK(pg_status_parse_output(unknown_kind, sizeof(unknown_kind) - 1,
                                 &status) != 0);
    pg_status_free(&status);

    pg_status_init(&status);
    CHECK(pg_status_parse_output(bad_xy, sizeof(bad_xy) - 1, &status) != 0);
    pg_status_free(&status);

    pg_status_init(&status);
    CHECK(pg_status_parse_output(both_dot, sizeof(both_dot) - 1,
                                 &status) != 0);
    pg_status_free(&status);

    pg_status_init(&status);
    CHECK(pg_status_parse_output(rename_no_orig,
                                 sizeof(rename_no_orig) - 1, &status) != 0);
    pg_status_free(&status);

    pg_status_init(&status);
    CHECK(pg_status_parse_output(bad_ab, sizeof(bad_ab) - 1, &status) != 0);
    pg_status_free(&status);
}

static void test_status_large_and_argv(void)
{
    PgStatus status;
    char *buffer = NULL;
    size_t len = 0;
    size_t cap = 0;
    int i;

    for (i = 0; i < 5000; i++) {
        char record[64];
        int n = snprintf(record, sizeof(record), "? file-%05d.txt", i);
        if (len + (size_t)n + 1 > cap) {
            size_t new_cap = cap ? cap * 2 : 4096;
            char *new_buffer;
            while (new_cap < len + (size_t)n + 1) {
                new_cap *= 2;
            }
            new_buffer = realloc(buffer, new_cap);
            if (!new_buffer) {
                break;
            }
            buffer = new_buffer;
            cap = new_cap;
        }
        memcpy(buffer + len, record, (size_t)n);
        len += (size_t)n;
        buffer[len++] = '\0';
    }
    CHECK(buffer != NULL);
    pg_status_init(&status);
    CHECK(pg_status_parse_output(buffer, len, &status) == 0);
    CHECK(status.entry_count == 5000);
    if (status.entry_count == 5000) {
        CHECK_STREQ(status.entries[0].path, "file-00000.txt");
        CHECK_STREQ(status.entries[4999].path, "file-04999.txt");
    }
    pg_status_free(&status);
    free(buffer);

    {
        const char *expected[] = {"git", "--no-pager", "status",
                                  "--porcelain=v2", "-z", "--branch",
                                  "--untracked-files=normal", "--renames"};
        size_t argc = 0;
        char **argv = pg_status_build_argv(&argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_status_free_argv(argv, argc);
        }
    }
}

static void test_diff_name_status(void)
{
    static const char data[] =
        "M\0mod.txt\0"
        "A\0added.txt\0"
        "R100\0old name.txt\0new name.txt\0"
        "D\0gone.txt\0"
        "A\0bin.dat\0";
    static const char numstat[] =
        "3\t1\tmod.txt\0"
        "-\t-\tbin.dat\0"
        "3\t0\t\0old name.txt\0new name.txt\0";
    PgDiffMeta meta;
    const PgDiffFileEntry *entry;
    size_t i;
    int found;

    pg_diff_meta_init(&meta);
    CHECK(pg_diff_parse_name_status(data, sizeof(data) - 1, &meta) == 0);
    CHECK(meta.count == 5);
    found = 0;
    for (i = 0; i < meta.count; i++) {
        if (strcmp(meta.files[i].path, "new name.txt") == 0) {
            found = 1;
            CHECK(meta.files[i].code == 'R');
            CHECK(meta.files[i].score == 100);
            CHECK_STREQ(meta.files[i].orig_path, "old name.txt");
        }
    }
    CHECK(found);

    pg_diff_apply_numstat(&meta, numstat, sizeof(numstat) - 1);
    entry = NULL;
    for (i = 0; i < meta.count; i++) {
        if (strcmp(meta.files[i].path, "mod.txt") == 0) {
            entry = &meta.files[i];
        }
    }
    CHECK(entry && entry->has_counts && entry->adds == 3 && entry->dels == 1);
    entry = NULL;
    for (i = 0; i < meta.count; i++) {
        if (strcmp(meta.files[i].path, "bin.dat") == 0) {
            entry = &meta.files[i];
        }
    }
    CHECK(entry && entry->has_counts && entry->binary_counts);
    entry = NULL;
    for (i = 0; i < meta.count; i++) {
        if (strcmp(meta.files[i].path, "new name.txt") == 0) {
            entry = &meta.files[i];
        }
    }
    CHECK(entry && entry->has_counts && entry->adds == 3 && entry->dels == 0);
    pg_diff_meta_free(&meta);

    /* Malformed: unterminated stream and rename missing destination. */
    {
        static const char bad_rename[] = "R100\0old.txt\0";
        pg_diff_meta_init(&meta);
        CHECK(pg_diff_parse_name_status("M\0mod.txt", strlen("M\0mod.txt"),
                                        &meta) != 0);
        pg_diff_meta_free(&meta);
        pg_diff_meta_init(&meta);
        CHECK(pg_diff_parse_name_status(bad_rename, sizeof(bad_rename) - 1,
                                        &meta) != 0);
        pg_diff_meta_free(&meta);
    }

    /* Untracked list parsing + sort merge. */
    {
        static const char untracked[] = "b.txt\0a.txt\0";
        pg_diff_meta_init(&meta);
        CHECK(pg_diff_parse_untracked_list(untracked, sizeof(untracked) - 1,
                                           &meta) == 0);
        CHECK(meta.count == 2);
        if (meta.count == 2) {
            CHECK(meta.files[0].code == '?' && meta.files[1].code == '?');
        }
        pg_diff_sort_meta(&meta);
        if (meta.count == 2) {
            CHECK_STREQ(meta.files[0].path, "a.txt");
            CHECK_STREQ(meta.files[1].path, "b.txt");
        }
        pg_diff_meta_free(&meta);
    }
}

static void load_tree_fixture(App *app, const char *const *paths,
                              const long long *adds, size_t count)
{
    PgDiffMeta meta;
    size_t i;

    pg_diff_meta_free(&app->diff_meta);
    pg_diff_meta_init(&meta);
    meta.files = calloc(count, sizeof(*meta.files));
    CHECK(meta.files != NULL);
    if (!meta.files) {
        return;
    }
    meta.cap = count;
    for (i = 0; i < count; i++) {
        PgDiffFileEntry *entry = &meta.files[i];

        entry->code = 'M';
        entry->path = strdup(paths[i]);
        CHECK(entry->path != NULL);
        entry->has_counts = 1;
        entry->adds = adds[i];
        meta.count++;
    }
    CHECK(reserve_diff_rows(app, &meta));
    app->diff_meta = meta;
    diff_rebuild_rows(app);
}

static int tree_label_equals(const PgDiffListRow *row, const char *expected)
{
    const char *label;
    size_t label_len;

    if (!row->is_header) {
        return 0;
    }
    if (row->dir_len == 0) {
        label = "Root";
        label_len = 4;
    } else if (row->label_off > row->dir_len) {
        return 0;
    } else {
        label = row->dir + row->label_off;
        label_len = row->dir_len - row->label_off;
    }
    return strlen(expected) == label_len &&
           memcmp(label, expected, label_len) == 0;
}

static void test_diff_file_tree(void)
{
    App app;
    size_t i;
#define TREE_FEATURE \
    "apps/lending/src/service/screens/beneficial-owners-identification-experience"

    memset(&app, 0, sizeof(app));

    /* Compressed top node at depth 0, with short child directory labels. */
    {
        static const char *paths[] = {
            TREE_FEATURE "/api/one.ts",
            TREE_FEATURE "/api/two.ts",
            TREE_FEATURE "/hooks/use.ts",
            TREE_FEATURE "/queries/get.ts"
        };
        static const long long adds[] = {2, 3, 1, 4};

        load_tree_fixture(&app, paths, adds, 4);
        CHECK(app.diff_show_headers == 1);
        CHECK(app.diff_row_count == 8);
        if (app.diff_row_count == 8) {
            const PgDiffListRow *rows = app.diff_rows;

            CHECK(rows[0].is_header && rows[0].depth == 0);
            CHECK(tree_label_equals(&rows[0], TREE_FEATURE));
            CHECK(rows[0].dir_len == strlen(TREE_FEATURE));
            CHECK(rows[0].label_off == 0);
            CHECK(rows[0].group_count == 4);
            CHECK(rows[0].group_adds == 10 && rows[0].group_dels == 0);
            CHECK(rows[1].is_header && rows[1].depth == 1);
            CHECK(tree_label_equals(&rows[1], "api"));
            CHECK(rows[1].label_off == strlen(TREE_FEATURE) + 1);
            CHECK(rows[1].group_count == 2 && rows[1].group_adds == 5);
            CHECK(!rows[2].is_header && rows[2].depth == 2 &&
                  rows[2].entry_index == 0);
            CHECK(!rows[3].is_header && rows[3].depth == 2 &&
                  rows[3].entry_index == 1);
            CHECK(rows[4].is_header && rows[4].depth == 1);
            CHECK(tree_label_equals(&rows[4], "hooks"));
            CHECK(rows[4].group_count == 1 && rows[4].group_adds == 1);
            CHECK(!rows[5].is_header && rows[5].depth == 2 &&
                  rows[5].entry_index == 2);
            CHECK(rows[6].is_header && rows[6].depth == 1);
            CHECK(tree_label_equals(&rows[6], "queries"));
            CHECK(rows[6].group_count == 1 && rows[6].group_adds == 4);
            CHECK(!rows[7].is_header && rows[7].depth == 2 &&
                  rows[7].entry_index == 3);
        }

        diff_toggle_directory(&app, app.diff_rows[0].dir,
                              app.diff_rows[0].dir_len);
        CHECK(app.diff_row_count == 1);
        if (app.diff_row_count == 1) {
            CHECK(app.diff_rows[0].is_header);
            CHECK(app.diff_rows[0].depth == 0);
            CHECK(tree_label_equals(&app.diff_rows[0], TREE_FEATURE));
            CHECK(app.diff_rows[0].group_count == 4);
            CHECK(app.diff_rows[0].group_adds == 10);
            CHECK(app.diff_rows[0].group_dels == 0);
        }
        diff_toggle_directory(&app, TREE_FEATURE, strlen(TREE_FEATURE));
        CHECK(app.diff_row_count == 8);
        if (app.diff_row_count == 8) {
            CHECK(app.diff_rows[1].is_header &&
                  tree_label_equals(&app.diff_rows[1], "api"));
        }
    }

    /* Root header, intermediate direct file, and a compressed subtree. */
    {
        static const char *paths[] = {
            "apps/lending/src/direct.ts",
            TREE_FEATURE "/api/one.ts",
            TREE_FEATURE "/api/two.ts",
            TREE_FEATURE "/hooks/use.ts",
            TREE_FEATURE "/queries/get.ts",
            "root.txt"
        };
        static const long long adds[] = {5, 2, 3, 1, 4, 1};

        load_tree_fixture(&app, paths, adds, 6);
        CHECK(app.diff_row_count == 12);
        if (app.diff_row_count == 12) {
            const PgDiffListRow *rows = app.diff_rows;

            CHECK(rows[0].is_header && rows[0].depth == 0);
            CHECK(tree_label_equals(&rows[0], "Root"));
            CHECK(rows[0].dir_len == 0);
            CHECK(rows[0].group_count == 6 && rows[0].group_adds == 16);
            CHECK(rows[1].is_header && rows[1].depth == 1);
            CHECK(tree_label_equals(&rows[1], "apps/lending/src"));
            CHECK(rows[1].label_off == 0);
            CHECK(rows[1].group_count == 5 && rows[1].group_adds == 15);
            CHECK(!rows[2].is_header && rows[2].depth == 2 &&
                  rows[2].entry_index == 0);
            CHECK(rows[3].is_header && rows[3].depth == 2);
            CHECK(tree_label_equals(&rows[3],
                  "service/screens/beneficial-owners-identification-experience"));
            CHECK(rows[3].label_off == strlen("apps/lending/src") + 1);
            CHECK(rows[3].group_count == 4 && rows[3].group_adds == 10);
            CHECK(rows[4].is_header && rows[4].depth == 3);
            CHECK(tree_label_equals(&rows[4], "api"));
            CHECK(!rows[5].is_header && rows[5].depth == 4);
            CHECK(rows[7].is_header && rows[7].depth == 3 &&
                  tree_label_equals(&rows[7], "hooks"));
            CHECK(rows[9].is_header && rows[9].depth == 3 &&
                  tree_label_equals(&rows[9], "queries"));
            CHECK(!rows[11].is_header && rows[11].depth == 1 &&
                  rows[11].entry_index == 5);
        }
    }

    /* 'o' on a direct file whose node contains everything keeps the node
     * collapsed and parks the cursor on its header when there is no
     * visible fallback entry. */
    {
        static const char *paths[] = {
            "top/a/one.ts",
            "top/b/two.ts",
            "top/rootfile.ts"
        };
        static const long long adds[] = {1, 2, 3};

        load_tree_fixture(&app, paths, adds, 3);
        CHECK(app.diff_row_count == 6);
        if (app.diff_row_count == 6) {
            CHECK(app.diff_rows[0].is_header &&
                  tree_label_equals(&app.diff_rows[0], "top"));
            app.diff_has_selection = 1;
            app.diff_selected = 2;
            app.diff_cursor_row = diff_row_for_entry(&app, 2);
            CHECK(app.diff_cursor_row == 5);
            diff_toggle_directory(&app, "top", 3);
            CHECK(diff_dir_is_collapsed(&app, "top", 3));
            CHECK(app.diff_row_count == 1);
            CHECK(app.diff_rows[0].is_header &&
                  tree_label_equals(&app.diff_rows[0], "top"));
            CHECK(diff_row_for_entry(&app, 2) < 0);
            CHECK(app.diff_cursor_row == 0);
            app.diff_has_selection = 0;
        }
    }

    /* One immediate-parent run emits plain file rows without headers. */
    {
        static const char *paths[] = {"sub/one.ts", "sub/two.ts"};
        static const long long adds[] = {1, 2};

        load_tree_fixture(&app, paths, adds, 2);
        CHECK(app.diff_show_headers == 0);
        CHECK(app.diff_row_count == 2);
        if (app.diff_row_count == 2) {
            CHECK(!app.diff_rows[0].is_header);
            CHECK(app.diff_rows[0].depth == 0);
            CHECK(app.diff_rows[0].entry_index == 0);
            CHECK(app.diff_rows[0].dir_len == 3);
            CHECK(memcmp(app.diff_rows[0].dir, "sub", 3) == 0);
            CHECK(!app.diff_rows[1].is_header &&
                  app.diff_rows[1].depth == 0 &&
                  app.diff_rows[1].entry_index == 1);
        }
    }

    for (i = 0; i < app.diff_collapsed_count; i++) {
        free(app.diff_collapsed_dirs[i]);
    }
    free(app.diff_collapsed_dirs);
    free(app.diff_rows);
    pg_diff_meta_free(&app.diff_meta);
#undef TREE_FEATURE
}

static void test_diff_layout(void)
{
    PgDiffLayout layout = {0};
    PgDiffLine lines[] = {
        {.kind = ' '}, {.kind = '-'}, {.kind = '-'}, {.kind = '\\'},
        {.kind = '+'}, {.kind = '\\'}, {.kind = ' '}
    };
    PgDiffPatch patch = {.lines = lines};
    PgDiffHunk hunk = {.line_count = sizeof(lines) / sizeof(lines[0])};
    size_t expected[] = {0, 1, 2, 2, 1, 1, 3};

    for (size_t i = 0; i < hunk.line_count; i++) {
        CHECK(pg_diff_layout_step(&layout, lines[i].kind) == expected[i]);
    }
    CHECK(pg_diff_sbs_rows(&patch, &hunk) == 4);
}

static void test_diff_layout_cache(void)
{
    enum { COUNT = 80 };
    static PgDiffLine lines[COUNT];
    static char text[COUNT][32];
    PgDiffPatch patch;
    PgDiffHunk hunk;
    PgLexState state;
    PgLexState old_state;
    PgLexState new_state;
    PgDiffLayout layout;
    size_t i;
    size_t line_index = 999;

    memset(&patch, 0, sizeof(patch));
    memset(&hunk, 0, sizeof(hunk));
    for (i = 0; i < COUNT; i++) {
        if (i == 0) {
            snprintf(text[i], sizeof(text[i]), "int main(void) {");
        } else if (i == 1) {
            snprintf(text[i], sizeof(text[i]), "/* block start");
        } else if (i == 61) {
            snprintf(text[i], sizeof(text[i]), "end */");
        } else if (i < 61) {
            snprintf(text[i], sizeof(text[i]), "inside comment");
        } else {
            snprintf(text[i], sizeof(text[i]), "int value = %zu;", i);
        }
        lines[i].kind = PG_DIFF_LINE_CONTEXT;
        lines[i].text = text[i];
    }
    hunk.old_start = 1;
    hunk.old_count = COUNT;
    hunk.new_start = 1;
    hunk.new_count = COUNT;
    hunk.first_line = 0;
    hunk.line_count = COUNT;
    patch.lines = lines;
    patch.line_count = COUNT;
    patch.hunks = &hunk;
    patch.hunk_count = 1;

    pg_diff_prepare_patch(&patch, PG_LANG_C);
    CHECK(patch.layout_ready == 1);
    CHECK(patch.unified_old_width == 2 && patch.unified_new_width == 2);
    CHECK(patch.sbs_num_width == 2);
    CHECK(hunk.unified_offset == 0 && hunk.sbs_offset == 0);
    CHECK(hunk.sbs_rows == COUNT);
    CHECK(hunk.sbs_rows == pg_diff_sbs_rows(&patch, &hunk));
    CHECK(patch.unified_rows == COUNT + 1);
    CHECK(patch.sbs_rows == COUNT + 1);
    CHECK(patch.lex_checkpoint_count == 2);
    CHECK(patch.lex_checkpoint_interval ==
          PG_DIFF_MIN_LEX_CHECKPOINT_INTERVAL);
    CHECK(patch.lex_checkpoint_count <= PG_DIFF_MAX_LEX_CHECKPOINTS);
    if (patch.lex_checkpoint_count == 2) {
        CHECK(patch.lex_checkpoints[0].line_index == 32);
        CHECK(patch.lex_checkpoints[1].line_index == 64);
    }

    /* A comment spanning checkpoint boundaries keeps its lexer state. */
    pg_diff_unified_state_at(&patch, 0, COUNT, 40, PG_LANG_C, &state);
    CHECK(state.state == PG_LEX_BLOCK_COMMENT);
    pg_diff_unified_state_at(&patch, 0, COUNT, 61, PG_LANG_C, &state);
    CHECK(state.state == PG_LEX_BLOCK_COMMENT);
    pg_diff_unified_state_at(&patch, 0, COUNT, 62, PG_LANG_C, &state);
    CHECK(state.state == PG_LEX_NONE);
    pg_diff_unified_state_at(&patch, 0, COUNT, 70, PG_LANG_C, &state);
    CHECK(state.state == PG_LEX_NONE);

    pg_diff_sbs_state_at(&patch, &hunk, 40, PG_LANG_C, &layout, &old_state,
                         &new_state);
    CHECK(layout.old_next == 40 && layout.new_next == 40);
    CHECK(old_state.state == PG_LEX_BLOCK_COMMENT);
    CHECK(new_state.state == PG_LEX_BLOCK_COMMENT);
    pg_diff_sbs_state_at(&patch, &hunk, 62, PG_LANG_C, &layout, &old_state,
                         &new_state);
    CHECK(old_state.state == PG_LEX_NONE && new_state.state == PG_LEX_NONE);

    pg_diff_sbs_state_for_row(&patch, &hunk, 40, &line_index, &layout,
                              &old_state, &new_state);
    CHECK(line_index == 32);
    CHECK(layout.old_next == 32 && layout.new_next == 32);
    CHECK(old_state.state == PG_LEX_BLOCK_COMMENT);
    pg_diff_sbs_state_for_row(&patch, &hunk, 0, &line_index, &layout,
                              &old_state, &new_state);
    CHECK(line_index == 0 && layout.old_next == 0 && layout.new_next == 0);
    pg_diff_sbs_state_for_row(&patch, &hunk, 70, &line_index, &layout,
                              &old_state, &new_state);
    CHECK(line_index == 64 && layout.old_next == 64);

    free(patch.lex_checkpoints);
}

static void test_inline_changes(void)
{
    PgDiffLine lines[129] = {
        {.kind = '-', .text = "aé!"},
        {.kind = '-', .text = "extra"},
        {.kind = '\\'},
        {.kind = '+', .text = "aè!"}
    };
    PgDiffPatch patch = {.lines = lines};
    PgDiffHunk hunk = {.line_count = 4};
    PgTextSpan span = pg_diff_change_span(&patch, &hunk, lines);
    CHECK(span.start == 1 && span.end == 3);
    span = pg_diff_change_span(&patch, &hunk, lines + 1);
    CHECK(span.start == span.end);
    span = pg_diff_change_span(&patch, &hunk, lines + 3);
    CHECK(span.start == 1 && span.end == 3);

    lines[0].text = "ab";
    lines[3].text = "a123b";
    span = pg_diff_change_span(&patch, &hunk, lines);
    CHECK(span.start == span.end);
    span = pg_diff_change_span(&patch, &hunk, lines + 3);
    CHECK(span.start == 1 && span.end == 4);
    char *clip = pg_text_clip_span(lines[3].text, 2, 2, &span);
    CHECK_STREQ(clip, "2…");
    CHECK(span.start == 0 && span.end == 1);
    free(clip);

    span = (PgTextSpan){1, 3};
    clip = pg_text_clip_span("e\xCC\x81!", 0, 4, &span);
    CHECK(span.start == 0 && span.end == 3);
    free(clip);

    char long_line[4098];
    memset(long_line, 'x', sizeof(long_line) - 1);
    long_line[sizeof(long_line) - 1] = '\0';
    lines[0].text = long_line;
    span = pg_diff_change_span(&patch, &hunk, lines + 3);
    CHECK(span.start == span.end);
    lines[0].text = "ab";
    for (size_t i = 4; i < 129; i++) {
        lines[i] = lines[3];
    }
    hunk.line_count = 129;
    span = pg_diff_change_span(&patch, &hunk, lines);
    CHECK(span.start == span.end);
    hunk.line_count = 128;
    span = pg_diff_change_span(&patch, &hunk, lines + 3);
    CHECK(span.start == 1 && span.end == 4);
}

static void test_diff_patch_parse(void)
{
    static const char patch[] =
        "diff --git a/code.ts b/code.ts\n"
        "index 1111111..2222222 100644\n"
        "--- a/code.ts\n"
        "+++ b/code.ts\n"
        "@@ -1,3 +1,4 @@ const x\n"
        " one\n"
        "-old line\n"
        "+new line\n"
        "+extra\n"
        "\\ No newline at end of file\n"
        "@@ -10,2 +11,3 @@\n"
        " ctx\n"
        "-gone\n"
        "+fresh\n";
    PgDiffPatch parsed;

    pg_diff_patch_init(&parsed);
    CHECK(pg_diff_parse_patch(patch, strlen(patch), &parsed) == 0);
    CHECK(parsed.header_count == 4);
    CHECK(parsed.hunk_count == 2);
    CHECK(parsed.line_count == 8);
    if (parsed.hunk_count == 2) {
        CHECK(parsed.hunks[0].old_start == 1 && parsed.hunks[0].old_count == 3);
        CHECK(parsed.hunks[0].new_start == 1 && parsed.hunks[0].new_count == 4);
        CHECK(parsed.hunks[0].first_line == 0);
        CHECK(parsed.hunks[0].line_count == 5);
        CHECK(parsed.hunks[1].old_start == 10);
        CHECK(parsed.hunks[1].new_start == 11);
        CHECK(parsed.hunks[1].first_line == 5);
        CHECK(parsed.hunks[1].line_count == 3);
    }
    if (parsed.line_count == 8) {
        CHECK(parsed.lines[0].kind == ' ' && parsed.lines[0].old_no == 1 &&
              parsed.lines[0].new_no == 1);
        CHECK_STREQ(parsed.lines[0].text, "one");
        CHECK(parsed.lines[1].kind == '-' && parsed.lines[1].old_no == 2 &&
              parsed.lines[1].new_no == 0);
        CHECK(parsed.lines[2].kind == '+' && parsed.lines[2].new_no == 2 &&
              parsed.lines[2].old_no == 0);
        CHECK(parsed.lines[3].kind == '+' && parsed.lines[3].new_no == 3);
        CHECK(parsed.lines[4].kind == '\\');
        CHECK_STREQ(parsed.lines[4].text, " No newline at end of file");
        CHECK(parsed.lines[5].kind == ' ' && parsed.lines[5].old_no == 10 &&
              parsed.lines[5].new_no == 11);
        CHECK_STREQ(parsed.lines[7].text, "fresh");
    }
    pg_diff_prepare_patch(&parsed, PG_LANG_PLAIN);
    CHECK(parsed.layout_ready == 1);
    CHECK(parsed.unified_old_width == 2 && parsed.unified_new_width == 2);
    CHECK(parsed.sbs_num_width == 2);
    if (parsed.hunk_count == 2) {
        CHECK(parsed.hunks[0].unified_offset == 0);
        CHECK(parsed.hunks[0].sbs_rows == 3);
        CHECK(parsed.hunks[1].unified_offset == 6);
        CHECK(parsed.hunks[1].sbs_offset == 4);
        CHECK(parsed.hunks[1].sbs_rows == 2);
        CHECK(parsed.hunks[0].sbs_rows ==
              pg_diff_sbs_rows(&parsed, &parsed.hunks[0]));
        CHECK(parsed.hunks[1].sbs_rows ==
              pg_diff_sbs_rows(&parsed, &parsed.hunks[1]));
    }
    CHECK(parsed.unified_rows == 10 && parsed.sbs_rows == 7);
    CHECK(parsed.lex_checkpoint_count == 0);
    pg_diff_patch_free(&parsed);

    /* Binary patch: headers only. */
    {
        static const char binary_patch[] =
            "diff --git a/bin.dat b/bin.dat\n"
            "index 1111111..2222222 100644\n"
            "Binary files a/bin.dat and b/bin.dat differ\n";
        pg_diff_patch_init(&parsed);
        CHECK(pg_diff_parse_patch(binary_patch, strlen(binary_patch),
                                  &parsed) == 0);
        CHECK(parsed.binary == 1 && parsed.hunk_count == 0);
        CHECK(parsed.header_count == 3);
        pg_diff_patch_free(&parsed);
    }

    /* Combined (merge) diff is flagged, not misparsed. */
    {
        static const char combined[] =
            "diff --cc f.txt\n"
            "index 1111111,2222222..3333333\n"
            "@@@ -1,1 -1,1 +1,1 @@@\n"
            " ++merged\n";
        pg_diff_patch_init(&parsed);
        CHECK(pg_diff_parse_patch(combined, strlen(combined), &parsed) == 0);
        CHECK(parsed.unsupported_combined == 1);
        pg_diff_patch_free(&parsed);
    }

    /* Empty patch and malformed hunk header. */
    pg_diff_patch_init(&parsed);
    CHECK(pg_diff_parse_patch("", 0, &parsed) == 0);
    CHECK(parsed.line_count == 0);
    pg_diff_patch_free(&parsed);
    pg_diff_patch_init(&parsed);
    CHECK(pg_diff_parse_patch("diff --git a/x b/x\n@@ nonsense\n", 28,
                              &parsed) != 0);
    pg_diff_patch_free(&parsed);

    /* A line longer than the storage cap is truncated, not fatal. */
    {
        size_t big_len = 70000;
        char *big = malloc(big_len + 64);
        int n;
        CHECK(big != NULL);
        if (big) {
            n = snprintf(big, big_len + 64,
                         "diff --git a/x b/x\n@@ -0,0 +1 @@\n+");
            memset(big + n, 'x', big_len);
            big[n + big_len] = '\n';
            big[n + big_len + 1] = '\0';
            pg_diff_patch_init(&parsed);
            CHECK(pg_diff_parse_patch(big, (size_t)n + big_len + 1,
                                      &parsed) == 0);
            CHECK(parsed.truncated_line == 1);
            if (parsed.line_count == 1) {
                CHECK(strlen(parsed.lines[0].text) ==
                      PG_DIFF_MAX_LINE_STORAGE_BYTES);
            }
            pg_diff_patch_free(&parsed);
            free(big);
        }
    }
}

static PgDiffOptions parse_diff_or_fail(const char *argv_text[], int count)
{
    static char *storage[32];
    PgDiffOptions options;
    char *error = NULL;
    int i;
    int result;

    for (i = 0; i < count; i++) {
        storage[i] = (char *)argv_text[i];
    }
    result = pg_diff_parse_options(count, storage, 1, &options, &error);
    CHECK(result == 0);
    free(error);
    return options;
}

static void test_diff_options_and_argv(void)
{
    PgDiffOptions options;
    char **argv;
    size_t argc = 0;

    {
        const char *args[] = {"diff"};
        const char *expected[] = {"git", "--no-pager", "ls-files", "--others",
                                  "--exclude-standard", "--full-name", "-z",
                                  "--", ":(top)"};
        options = parse_diff_or_fail(args, 1);
        CHECK(options.mode == PG_DIFF_UNSTAGED);
        CHECK(options.revision_count == 0 && options.no_highlight == 0);
        CHECK(options.include_untracked == 1);
        argv = pg_diff_build_untracked_argv(&options, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        const char *args[] = {"diff", "--no-untracked"};
        const char *expected[] = {"git", "--no-pager", "ls-files", "--others",
                                  "--exclude-standard", "--full-name", "-z",
                                  "--", ":(top)"};
        options = parse_diff_or_fail(args, 2);
        CHECK(options.mode == PG_DIFF_UNSTAGED);
        CHECK(options.include_untracked == 0);
        argv = pg_diff_build_untracked_argv(&options, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        const char *args[] = {"diff", "--", "src/"};
        const char *expected[] = {"git", "--no-pager", "ls-files", "--others",
                                  "--exclude-standard", "--full-name", "-z",
                                  "--", "src/"};
        options = parse_diff_or_fail(args, 3);
        CHECK(options.pathspec_count == 1);
        argv = pg_diff_build_untracked_argv(&options, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        const char *args[] = {"diff", "--staged"};
        options = parse_diff_or_fail(args, 2);
        CHECK(options.mode == PG_DIFF_STAGED);
        pg_diff_options_free(&options);
    }
    {
        const char *args[] = {"diff", "--cached", "HEAD", "--no-highlight"};
        options = parse_diff_or_fail(args, 4);
        CHECK(options.mode == PG_DIFF_STAGED_REVISION);
        CHECK(options.no_highlight == 1);
        argv = pg_diff_build_patch_argv(&options, "src/x.c", NULL, &argc);
        CHECK(argv != NULL);
        if (argv) {
            const char *patch_expected[] = {
                "git", "--no-pager", "-c", "diff.relative=false", "diff",
                "--no-ext-diff", "--no-textconv", "--color=never",
                "--find-renames", "-U3", "--cached", "HEAD", "--",
                ":(top,literal)src/x.c"};
            check_argv(argv, argc, patch_expected,
                       sizeof(patch_expected) / sizeof(patch_expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        const char *args[] = {"diff", "main...HEAD", "--", "src/"};
        const char *expected[] = {
            "git", "--no-pager", "-c", "diff.relative=false", "diff",
            "--no-ext-diff", "--no-textconv", "--color=never",
            "--find-renames", "--name-status", "-z", "main...HEAD", "--",
            "src/"};
        options = parse_diff_or_fail(args, 4);
        CHECK(options.mode == PG_DIFF_REVISIONS);
        CHECK(options.pathspec_count == 1);
        argv = pg_diff_build_name_status_argv(&options, &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        /* Rename patch: both literal paths so Git detects the rename. */
        const char *args[] = {"diff", "--staged"};
        const char *expected[] = {
            "git", "--no-pager", "-c", "diff.relative=false", "diff",
            "--no-ext-diff", "--no-textconv", "--color=never",
            "--find-renames", "-U3", "--cached", "--",
            ":(top,literal)old name.txt", ":(top,literal)new name.txt"};
        options = parse_diff_or_fail(args, 2);
        argv = pg_diff_build_patch_argv(&options, "new name.txt",
                                        "old name.txt", &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected,
                       sizeof(expected) / sizeof(expected[0]));
            pg_diff_free_argv(argv, argc);
        }
        pg_diff_options_free(&options);
    }
    {
        const char *bad_staged[] = {"diff", "--staged", "A", "B"};
        const char *bad_color[] = {"diff", "--color=always"};
        const char *bad_rev[] = {"diff", "-n", "5"};
        PgDiffOptions bad;
        char *error = NULL;
        static char *storage[8];
        int i;

        for (i = 0; i < 4; i++) {
            storage[i] = (char *)bad_staged[i];
        }
        CHECK(pg_diff_parse_options(4, storage, 1, &bad, &error) == -1);
        free(error);
        error = NULL;
        storage[0] = (char *)bad_color[0];
        storage[1] = (char *)bad_color[1];
        CHECK(pg_diff_parse_options(2, storage, 1, &bad, &error) == -1);
        free(error);
        error = NULL;
        storage[0] = (char *)bad_rev[0];
        storage[1] = (char *)bad_rev[1];
        storage[2] = (char *)bad_rev[2];
        CHECK(pg_diff_parse_options(3, storage, 1, &bad, &error) == -1);
        free(error);
        error = NULL;
        storage[0] = (char *)"diff";
        storage[1] = (char *)"--no-untracked";
        storage[2] = (char *)"--staged";
        CHECK(pg_diff_parse_options(3, storage, 1, &bad, &error) == -1);
        free(error);
        error = NULL;
        storage[0] = (char *)"diff";
        storage[1] = (char *)"--untracked";
        CHECK(pg_diff_parse_options(2, storage, 1, &bad, &error) == 0);
        CHECK(bad.include_untracked == 1);
        pg_diff_options_free(&bad);
        free(error);
        error = NULL;
        storage[0] = (char *)"diff";
        storage[1] = (char *)"--untracked";
        storage[2] = (char *)"--staged";
        CHECK(pg_diff_parse_options(3, storage, 1, &bad, &error) == -1);
        CHECK(error != NULL && strstr(error, "--untracked only applies") != NULL);
        free(error);
    }
}

static int token_has(PgToken *tokens, size_t count, const char *line,
                     const char *word, PgTokenKind kind)
{
    size_t i;
    size_t word_len = strlen(word);

    for (i = 0; i < count; i++) {
        if (tokens[i].kind == kind &&
            tokens[i].end - tokens[i].start == word_len &&
            memcmp(line + tokens[i].start, word, word_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static void test_highlight(void)
{
    PgToken tokens[PG_HIGHLIGHT_MAX_TOKENS_PER_LINE];
    PgLexState state;
    size_t count;

    CHECK(pg_highlight_detect("src/x.TSX", NULL) == PG_LANG_JS);
    CHECK(pg_highlight_detect("a/b.py", NULL) == PG_LANG_PYTHON);
    CHECK(pg_highlight_detect("x.css", NULL) == PG_LANG_CSS);
    CHECK(pg_highlight_detect("x.yaml", NULL) == PG_LANG_YAML);
    CHECK(pg_highlight_detect("README.md", NULL) == PG_LANG_MARKDOWN);
    CHECK(pg_highlight_detect("Makefile", "#!/bin/sh") == PG_LANG_SHELL);
    CHECK(pg_highlight_detect("tool", "#!/usr/bin/env python3") ==
          PG_LANG_PYTHON);
    CHECK(pg_highlight_detect("x.unknown", "plain") == PG_LANG_PLAIN);

    /* C: preprocessor, keywords, callable, number, block comment state. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("#include <stdio.h>", PG_LANG_C, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(count >= 1 && tokens[0].kind == PG_TOK_TYPE &&
          tokens[0].start == 0);
    count = pg_highlight_line("int main(void) { return 0; }", PG_LANG_C,
                              &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "int main(void) { return 0; }", "int",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "int main(void) { return 0; }", "main",
                    PG_TOK_TYPE));
    CHECK(token_has(tokens, count, "int main(void) { return 0; }", "return",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "int main(void) { return 0; }", "0",
                    PG_TOK_NUMBER));
    count = pg_highlight_line("int x; /* start", PG_LANG_C, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "int x; /* start", "/* start",
                    PG_TOK_COMMENT));
    count = pg_highlight_line("middle */ int y;", PG_LANG_C, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "middle */ int y;", "middle */",
                    PG_TOK_COMMENT));
    CHECK(token_has(tokens, count, "middle */ int y;", "int",
                    PG_TOK_KEYWORD));

    /* JavaScript/TS: template literal remains one string token. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("const s = `hi ${name}`;", PG_LANG_JS, &state,
                              tokens, PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "const s = `hi ${name}`;", "const",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "const s = `hi ${name}`;",
                    "`hi ${name}`", PG_TOK_STRING));
    count = pg_highlight_line("const t = `open", PG_LANG_JS, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(state.state == PG_LEX_TEMPLATE_STRING);
    count = pg_highlight_line("close`; call();", PG_LANG_JS, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "close`; call();", "close`",
                    PG_TOK_STRING));
    CHECK(token_has(tokens, count, "close`; call();", "call", PG_TOK_TYPE));

    /* Python: def keyword, comment, triple-string state. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("def f(): # comment", PG_LANG_PYTHON, &state,
                              tokens, PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "def f(): # comment", "def",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "def f(): # comment", "f", PG_TOK_TYPE));
    CHECK(token_has(tokens, count, "def f(): # comment", "# comment",
                    PG_TOK_COMMENT));
    count = pg_highlight_line("s = '''start", PG_LANG_PYTHON, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(state.state == PG_LEX_TRIPLE_STRING);
    count = pg_highlight_line("end''' + x", PG_LANG_PYTHON, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "end''' + x", "end'''", PG_TOK_STRING));
    CHECK(state.state == PG_LEX_NONE);

    /* Shell variables and keywords. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("if [ -n \"$HOME\" ]; then # go", PG_LANG_SHELL,
                              &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "if [ -n \"$HOME\" ]; then # go", "if",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "if [ -n \"$HOME\" ]; then # go", "$HOME",
                    PG_TOK_TYPE));
    CHECK(token_has(tokens, count, "if [ -n \"$HOME\" ]; then # go", "# go",
                    PG_TOK_COMMENT));

    /* JSON keys are keyword-colored, numbers and literals distinct. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("{\"key\": 42, \"ok\": true}", PG_LANG_JSON,
                              &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "{\"key\": 42, \"ok\": true}", "\"key\"",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "{\"key\": 42, \"ok\": true}", "42",
                    PG_TOK_NUMBER));
    CHECK(token_has(tokens, count, "{\"key\": 42, \"ok\": true}", "true",
                    PG_TOK_KEYWORD));

    /* HTML tags, attributes, strings. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("<div class=\"x\">hi</div>", PG_LANG_HTML,
                              &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "<div class=\"x\">hi</div>", "<div",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "<div class=\"x\">hi</div>", "class",
                    PG_TOK_TYPE));
    CHECK(token_has(tokens, count, "<div class=\"x\">hi</div>", "\"x\"",
                    PG_TOK_STRING));

    /* CSS properties and dimensions. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line(".a { color: red; width: 12px; }", PG_LANG_CSS,
                              &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, ".a { color: red; width: 12px; }", "color",
                    PG_TOK_TYPE));
    CHECK(token_has(tokens, count, ".a { color: red; width: 12px; }", "12px",
                    PG_TOK_NUMBER));

    /* YAML keys, booleans, comments; Markdown headings and code. */
    pg_highlight_init_state(&state);
    count = pg_highlight_line("enabled: true # on", PG_LANG_YAML, &state,
                              tokens, PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "enabled: true # on", "enabled",
                    PG_TOK_TYPE));
    CHECK(token_has(tokens, count, "enabled: true # on", "true",
                    PG_TOK_KEYWORD));
    CHECK(token_has(tokens, count, "enabled: true # on", "# on",
                    PG_TOK_COMMENT));
    count = pg_highlight_line("# Heading", PG_LANG_MARKDOWN, &state, tokens,
                              PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(count >= 1 && tokens[0].kind == PG_TOK_KEYWORD);
    count = pg_highlight_line("text `code` end", PG_LANG_MARKDOWN, &state,
                              tokens, PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    CHECK(token_has(tokens, count, "text `code` end", "`code`",
                    PG_TOK_STRING));

    /* Plain language and the per-line token cap. */
    pg_highlight_init_state(&state);
    CHECK(pg_highlight_line("int x;", PG_LANG_PLAIN, &state, tokens, 8) == 0);
    count = pg_highlight_line("1 2 3 4 5", PG_LANG_JSON, &state, tokens, 2);
    CHECK(count == 2);
}

static void test_commit_info_parse(void)
{
    static const char data[] =
        "abc123abc123abc123abc123abc123abc123abcd\037"
        "parent1111111111111111111111111111111111 "
        "parent2222222222222222222222222222222222\037"
        "A U Thor\037a@example.com\0371700000000\037"
        "HEAD -> main, tag: v1\037subject here\037"
        "subject here\n\nbody with\037separator\nlast line\036\n";
    PgCommitInfo info;

    pg_commit_info_init(&info);
    CHECK(pg_commit_info_parse_output(data, sizeof(data) - 1, &info) == 0);
    CHECK_STREQ(info.full_hash, "abc123abc123abc123abc123abc123abc123abcd");
    CHECK_STREQ(info.author, "A U Thor");
    CHECK_STREQ(info.email, "a@example.com");
    CHECK(info.timestamp == 1700000000LL);
    CHECK_STREQ(info.decorations, "HEAD -> main, tag: v1");
    CHECK_STREQ(info.subject, "subject here");
    CHECK_STREQ(info.message,
                "subject here\n\nbody with\037separator\nlast line");
    CHECK(info.parent_count == 2);
    if (info.parent_count == 2) {
        CHECK_STREQ(info.parents[0], "parent1111111111111111111111111111111111");
        CHECK_STREQ(info.parents[1], "parent2222222222222222222222222222222222");
    }
    pg_commit_info_free(&info);

    /* Root commit: empty parent field. */
    {
        static const char root_data[] =
            "abc123\037\037A\037a@e\03742\037\037root subject\037"
            "root subject\036\n";
        pg_commit_info_init(&info);
        CHECK(pg_commit_info_parse_output(root_data, sizeof(root_data) - 1,
                                          &info) == 0);
        CHECK(info.parent_count == 0);
        CHECK(info.timestamp == 42);
        pg_commit_info_free(&info);
    }

    /* Missing RS terminator and bad timestamp are malformed. */
    pg_commit_info_init(&info);
    CHECK(pg_commit_info_parse_output("abc\037p\037A\037a@e\0371\037\037s\037m",
                                      strlen("abc\037p\037A\037a@e\0371\037"
                                              "\037s\037m"),
                                      &info) != 0);
    pg_commit_info_free(&info);
    pg_commit_info_init(&info);
    CHECK(pg_commit_info_parse_output("abc\037\037A\037a@e\037x\037\037s\037m\036",
                                      strlen("abc\037\037A\037a@e\037x\037"
                                              "\037s\037m\036"),
                                      &info) != 0);
    pg_commit_info_free(&info);

    /* Argv builders are exact and shell-free. */
    {
        const char *expected_rev[] = {"git", "--no-pager", "rev-parse",
                                      "--verify", "--quiet",
                                      "HEAD^{commit}"};
        const char *expected_show[] = {
            "git", "--no-pager", "show", "-s", "--no-ext-diff",
            "--no-textconv", "--color=never",
            "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%ct%x1f%D%x1f%s%x1f%B%x1e",
            "abc123"};
        size_t argc = 0;
        char **argv = pg_inspect_build_revparse_argv("HEAD", &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected_rev,
                       sizeof(expected_rev) / sizeof(expected_rev[0]));
            pg_inspect_free_argv(argv, argc);
        }
        argv = pg_inspect_build_show_argv("abc123", &argc);
        CHECK(argv != NULL);
        if (argv) {
            check_argv(argv, argc, expected_show,
                       sizeof(expected_show) / sizeof(expected_show[0]));
            pg_inspect_free_argv(argv, argc);
        }
    }
}

static void test_process_write_stdin_and_clipboard(void)
{
    char path_template[] = "/tmp/pg-tee-XXXXXX";
    int fd = mkstemp(path_template);
    int exit_code = -1;
    int status;
    char *tee_argv[] = {"tee", path_template, NULL};
    char buffer[64];
    FILE *file;
    size_t got;

    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    close(fd);
    status = pg_process_write_stdin(tee_argv, "hello-stdin", 11, &exit_code);
    CHECK(status == PG_PROCESS_OK);
    CHECK(exit_code == 0);
    file = fopen(path_template, "rb");
    CHECK(file != NULL);
    if (file) {
        got = fread(buffer, 1, sizeof(buffer) - 1, file);
        buffer[got] = '\0';
        fclose(file);
        CHECK_STREQ(buffer, "hello-stdin");
    }
    unlink(path_template);

    /* A missing program is a spawn failure, not a crash. */
    {
        char *missing_argv[] = {"pg-nonexistent-program-xyz", NULL};
        CHECK(pg_process_write_stdin(missing_argv, "x", 1, &exit_code) ==
              PG_PROCESS_SPAWN_FAILED);
    }

    /* PATH shims record stdin instead of touching the system clipboard. */
    {
        char root_template[] = "/tmp/pg-clip-XXXXXX";
        char bin_dir[PATH_MAX];
        char empty_dir[PATH_MAX];
        char clip_file[PATH_MAX];
        char *root = mkdtemp(root_template);
        const char *tools[] = {"pbcopy", "wl-copy", "xclip", "xsel"};
        const char *saved_path = getenv("PATH");
        char *saved_path_copy = saved_path ? strdup(saved_path) : NULL;
        char *shim_path = NULL;
        size_t i;
        int clipboard_status;

        CHECK(root != NULL);
        if (!root) {
            free(saved_path_copy);
            return;
        }
        snprintf(bin_dir, sizeof(bin_dir), "%s/bin", root);
        snprintf(empty_dir, sizeof(empty_dir), "%s/empty", root);
        snprintf(clip_file, sizeof(clip_file), "%s/clip.txt", root);
        CHECK(mkdir(bin_dir, 0700) == 0);
        CHECK(mkdir(empty_dir, 0700) == 0);
        for (i = 0; i < sizeof(tools) / sizeof(tools[0]); i++) {
            char path[PATH_MAX + 2]; /* bin_dir + '/' + tool name + NUL */
            FILE *script;
            snprintf(path, sizeof(path), "%s/%s", bin_dir, tools[i]);
            script = fopen(path, "w");
            CHECK(script != NULL);
            if (script) {
                fputs("#!/bin/sh\ncat > \"$PG_CLIPBOARD_FILE\"\n", script);
                fclose(script);
                CHECK(chmod(path, 0755) == 0);
            }
        }
        if (saved_path_copy) {
            size_t len = strlen(bin_dir) + 1 + strlen(saved_path_copy) + 1;
            shim_path = malloc(len);
            if (shim_path) {
                snprintf(shim_path, len, "%s:%s", bin_dir, saved_path_copy);
            }
        }
        CHECK(shim_path != NULL);
        CHECK(setenv("PG_CLIPBOARD_FILE", clip_file, 1) == 0);
        if (shim_path) {
            CHECK(setenv("PATH", shim_path, 1) == 0);
            clipboard_status = pg_clipboard_copy("pg-clip-test-123");
            CHECK(clipboard_status == 0);
            file = fopen(clip_file, "rb");
            CHECK(file != NULL);
            if (file) {
                got = fread(buffer, 1, sizeof(buffer) - 1, file);
                buffer[got] = '\0';
                fclose(file);
                CHECK_STREQ(buffer, "pg-clip-test-123");
            }
            unlink(clip_file);
            /* With no clipboard tool on PATH, copy fails cleanly. */
            CHECK(setenv("PATH", empty_dir, 1) == 0);
            CHECK(pg_clipboard_copy("pg-clip-test-123") != 0);
            CHECK(setenv("PATH", saved_path_copy, 1) == 0);
        }
        unsetenv("PG_CLIPBOARD_FILE");
        for (i = 0; i < sizeof(tools) / sizeof(tools[0]); i++) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", bin_dir, tools[i]);
            unlink(path);
        }
        rmdir(bin_dir);
        rmdir(empty_dir);
        rmdir(root);
        free(shim_path);
        free(saved_path_copy);
    }
}

static void test_watch_classify(void)
{
    const PgWatchPaths main_paths = {
        "/repo", "/repo/.git", "/repo/.git", "/repo/.git/index"};
    const PgWatchPaths linked = {
        "/wt", "/main/.git/worktrees/wt", "/main/.git",
        "/main/.git/worktrees/wt/index"};
    const PgWatchPaths custom_index = {
        "/wt", "/wt/.git", "/wt/.git", "/tmp/custom-index"};

    CHECK(pg_watch_classify_path(&main_paths, "/repo/src/a.c") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo") == PG_WATCH_WORKTREE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo2/src/a.c") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/outside/a.c") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "relative/a.c") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/index") ==
          PG_WATCH_INDEX);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/index.lock") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/HEAD") ==
          PG_WATCH_HEAD);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/logs/HEAD") ==
          PG_WATCH_HEAD);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/packed-refs") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/refs") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/refs/heads/main") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&main_paths,
                                 "/repo/.git/logs/refs/heads/main") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/objects") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/objects/ab/cdef") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/config") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/refs2/heads/main") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/objects2/x") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/HEADX") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/Cargo.lock") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/notes.lock") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/HEAD.lock") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/index.lock") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths,
                                 "/repo/.git/refs/heads/main.lock") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/packed-refs.lock") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git") ==
          PG_WATCH_METADATA);
    CHECK(pg_watch_classify_path(&main_paths, "/repo/.git/HEAD/") ==
          PG_WATCH_HEAD);

    CHECK(pg_watch_classify_path(&linked, "/wt/file.txt") == PG_WATCH_WORKTREE);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/worktrees/wt/HEAD") ==
          PG_WATCH_HEAD);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/worktrees/wt/index") ==
          PG_WATCH_INDEX);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/worktrees/wt/logs/HEAD") ==
          PG_WATCH_HEAD);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/refs/heads/main") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/packed-refs") ==
          PG_WATCH_REFS);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/objects/aa") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_classify_path(&linked, "/main/.git/worktrees/wt/other") ==
          PG_WATCH_NONE);

    CHECK(pg_watch_classify_path(&custom_index, "/tmp/custom-index") ==
          PG_WATCH_INDEX);
    CHECK(pg_watch_classify_path(&custom_index, "/tmp/other") ==
          PG_WATCH_NONE);
}

static void test_watch_mapping(void)
{
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_LOG, PG_DIFF_COMMIT, 0) ==
          (PG_WATCH_HEAD | PG_WATCH_REFS));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_STATUS, PG_DIFF_COMMIT, 0) ==
          PG_WATCH_ALL);
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_INSPECTOR, PG_DIFF_UNSTAGED,
                                0) == PG_WATCH_NONE);
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_UNSTAGED, 0) ==
          (PG_WATCH_WORKTREE | PG_WATCH_INDEX));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_STAGED, 0) ==
          (PG_WATCH_INDEX | PG_WATCH_HEAD | PG_WATCH_REFS));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_REVISIONS, 1) ==
          (PG_WATCH_HEAD | PG_WATCH_REFS | PG_WATCH_WORKTREE));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_REVISIONS, 2) ==
          (PG_WATCH_HEAD | PG_WATCH_REFS));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF,
                                PG_DIFF_STAGED_REVISION, 1) ==
          (PG_WATCH_INDEX | PG_WATCH_HEAD | PG_WATCH_REFS));
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_PREVIEW, 0) ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_refresh_mask(PG_WATCH_TARGET_DIFF, PG_DIFF_COMMIT, 1) ==
          PG_WATCH_NONE);
}

static void test_watch_coalescer(void)
{
    PgWatchCoalescer coalescer;

    pg_watch_coalescer_init(&coalescer);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1000) == -1);
    CHECK(pg_watch_coalescer_take(&coalescer, 1000) == PG_WATCH_NONE);

    /* A burst coalesces to one batch and the timer trails the latest
     * relevant event by a fixed 500 ms. */
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_WORKTREE, 1000);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1000) == 500);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_INDEX, 1100);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1100) == 500);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_HEAD, 1200);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1200) == 500);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1500) == 200);
    CHECK(pg_watch_coalescer_take(&coalescer, 1699) == PG_WATCH_NONE);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1699) == 1);
    CHECK(pg_watch_coalescer_take(&coalescer, 1700) ==
          (PG_WATCH_WORKTREE | PG_WATCH_INDEX | PG_WATCH_HEAD));
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 1700) == -1);
    CHECK(pg_watch_coalescer_take(&coalescer, 1700) == PG_WATCH_NONE);

    /* Continuous events keep deferring until the stream goes quiet; there
     * is no shorter batch-age cap. */
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_WORKTREE, 2000);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_INDEX, 2400);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_HEAD, 2800);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_REFS, 3200);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 3200) == 500);
    CHECK(pg_watch_coalescer_take(&coalescer, 3600) == PG_WATCH_NONE);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 3600) == 100);
    CHECK(pg_watch_coalescer_take(&coalescer, 3700) ==
          (PG_WATCH_WORKTREE | PG_WATCH_INDEX | PG_WATCH_HEAD |
           PG_WATCH_REFS));
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 3700) == -1);

    /* Taking a due batch (as a synchronous refresh begins) and then
     * receiving events during that refresh forms a fresh trailing batch. */
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_WORKTREE, 5000);
    CHECK(pg_watch_coalescer_take(&coalescer, 5500) == PG_WATCH_WORKTREE);
    pg_watch_coalescer_offer(&coalescer, PG_WATCH_INDEX, 5500);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 5500) == 500);
    CHECK(pg_watch_coalescer_take(&coalescer, 5999) == PG_WATCH_NONE);
    CHECK(pg_watch_coalescer_take(&coalescer, 6000) == PG_WATCH_INDEX);

    pg_watch_coalescer_offer(&coalescer, PG_WATCH_NONE, 7000);
    CHECK(pg_watch_coalescer_timeout_ms(&coalescer, 7000) == -1);
}

static void test_watch_pruning_decisions(void)
{
    const PgWatchPaths main_paths = {
        "/repo", "/repo/.git", "/repo/.git", "/repo/.git/index"};
    const PgWatchPaths linked = {
        "/wt", "/main/.git/worktrees/wt", "/main/.git",
        "/main/.git/worktrees/wt/index"};
    const char *prefixes[] = {"/repo/a", "/repo/c/d"};

    CHECK(pg_watch_dir_is_prunable(1, 0) == 1);
    CHECK(pg_watch_dir_is_prunable(1, 1) == 0);
    CHECK(pg_watch_dir_is_prunable(0, 0) == 0);
    CHECK(pg_watch_dir_is_prunable(0, 1) == 0);

    CHECK(pg_watch_path_matches_prefix("/repo/build", "/repo/build") == 1);
    CHECK(pg_watch_path_matches_prefix("/repo/build/file", "/repo/build") ==
          1);
    CHECK(pg_watch_path_matches_prefix("/repo/build2/file", "/repo/build") ==
          0);
    CHECK(pg_watch_path_matches_prefix("/repo/buil", "/repo/build") == 0);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/a") == 1);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/a/x") == 1);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/c/d/x") == 1);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/c/other") == 0);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/c") == 0);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/b") == 0);
    CHECK(pg_watch_path_in_prefixes(prefixes, 2, "/repo/z") == 0);
    CHECK(pg_watch_path_in_prefixes(NULL, 0, "/repo/a") == 0);

    /* A sibling ignored prefix sorting between an ignored ancestor and its
     * descendants ("-" < "/") must not hide the ancestor match. */
    {
        const char *neighbors[] = {"/repo/out", "/repo/out-old"};

        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out/") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out/x") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out/a/b") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out-old") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2,
                                        "/repo/out-old/y") == 1);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out2") == 0);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2,
                                        "/repo/out2/file") == 0);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/out-") == 0);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/repo/ou") == 0);
        CHECK(pg_watch_path_in_prefixes(neighbors, 2, "/") == 0);
    }

    CHECK(pg_watch_rebuild_trigger_mask(&main_paths, "/repo/.gitignore") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths,
                                        "/repo/sub/.gitignore") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths,
                                        "/repo/.git/info/exclude") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths, "/repo/.git/index") ==
          PG_WATCH_INDEX);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths, "/repo/notes.txt") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths,
                                        "/repo/not.gitignore") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths,
                                        "/repo/.gitignore.bak") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_rebuild_trigger_mask(&main_paths,
                                        "/repo/.git/.gitignore") ==
          PG_WATCH_NONE);
    CHECK(pg_watch_rebuild_trigger_mask(&linked,
                                        "/main/.git/info/exclude") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(
              &linked, "/main/.git/worktrees/wt/info/exclude") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(&linked, "/wt/.gitignore") ==
          PG_WATCH_WORKTREE);
    CHECK(pg_watch_rebuild_trigger_mask(&linked,
                                        "/main/.git/worktrees/wt/HEAD") ==
          PG_WATCH_NONE);
}

static void remove_tree(const char *path)
{
    struct stat st;
    DIR *dir;
    struct dirent *entry;

    if (lstat(path, &st) != 0) {
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    dir = opendir(path);
    if (dir) {
        while ((entry = readdir(dir)) != NULL) {
            char child[PATH_MAX];
            int length;

            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            length = snprintf(child, sizeof(child), "%s/%s", path,
                              entry->d_name);
            if (length > 0 && (size_t)length < sizeof(child)) {
                remove_tree(child);
            }
        }
        closedir(dir);
    }
    rmdir(path);
}

static void test_watch_open_cleanup(void)
{
    const char *saved = getenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE");
    char *saved_copy = saved ? strdup(saved) : NULL;
    char cwd[PATH_MAX];
    char temp_template[] = "/tmp/pg-watch-XXXXXX";
    char *temp_dir = NULL;
    PgWatch *watch;
    int cwd_ok;
    int i;

    unsetenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE");
    cwd_ok = getcwd(cwd, sizeof(cwd)) != NULL;
    CHECK(cwd_ok);
    if (cwd_ok) {
        temp_dir = mkdtemp(temp_template);
        CHECK(temp_dir != NULL);
    }
    if (temp_dir) {
        int chdir_ok = chdir(temp_dir) == 0;

        CHECK(chdir_ok);
        if (chdir_ok) {
            char *init_argv[] = {"git", "init", "-q", ".", NULL};
            PgGitResult init_result;
            int init_status = pg_git_run(init_argv, 4096, 4096, &init_result);

            CHECK(init_status == PG_GIT_OK);
            CHECK(init_result.exit_code_valid && init_result.exit_code == 0);
            pg_git_result_free(&init_result);

            for (i = 0; i < 2; i++) {
                int fd;

                watch = pg_watch_open();
                CHECK(watch != NULL);
                if (!watch) {
                    continue;
                }
                fd = pg_watch_fd(watch);
#if defined(__APPLE__) || defined(__linux__)
                if (fd < 0) {
                    fprintf(stderr, "pg_watch_open failed: %s\n",
                            pg_watch_last_error(watch)
                                ? pg_watch_last_error(watch)
                                : "(no error)");
                }
                CHECK(fd >= 0);
                if (fd >= 0) {
                    CHECK((pg_watch_drain(watch) & ~PG_WATCH_ALL) == 0);
                }
#else
                CHECK(fd < 0);
                CHECK(pg_watch_last_error(watch) != NULL);
#endif
                pg_watch_destroy(watch);
                if (fd >= 0) {
                    errno = 0;
                    CHECK(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
                }
            }
            CHECK(chdir(cwd) == 0);
        }
    }

    CHECK(setenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE", "1", 1) == 0);
    watch = pg_watch_open();
    CHECK(watch != NULL);
    if (watch) {
        CHECK(pg_watch_fd(watch) < 0);
        CHECK(pg_watch_last_error(watch) != NULL);
        if (pg_watch_last_error(watch)) {
            CHECK(strstr(pg_watch_last_error(watch), "unavailable") != NULL);
        }
        CHECK(pg_watch_drain(watch) == PG_WATCH_NONE);
        pg_watch_destroy(watch);
    }
    if (saved_copy) {
        CHECK(setenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE", saved_copy, 1) == 0);
    } else {
        unsetenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE");
    }
    free(saved_copy);
    if (temp_dir) {
        remove_tree(temp_dir);
    }
}

static PgInputEvent feed_one(const char *text)
{
    PgInputParser parser;
    PgInputEvent event;

    pg_input_parser_init(&parser);
    pg_input_feed(&parser, (const unsigned char *)text, strlen(text));
    memset(&event, 0, sizeof(event));
    if (!pg_input_next(&parser, &event)) {
        event.type = PG_INPUT_NONE;
    }
    return event;
}

static void test_input_parser(void)
{
    PgInputEvent event;
    PgInputParser parser;

    event = feed_one("\x1b[B");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_DOWN);
    event = feed_one("\x1bOA");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_UP);
    event = feed_one("\x1b[5~");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_PAGE_UP);
    event = feed_one("\x1b[6~");
    CHECK(event.type == PG_SPECIAL &&
          event.special == PG_SPECIAL_PAGE_DOWN);
    event = feed_one("\x1b[H");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_HOME);
    event = feed_one("\x1b[4~");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_END);
    event = feed_one("\x1b[Z");
    CHECK(event.type == PG_SPECIAL && event.special == PG_SPECIAL_BACKTAB);
    event = feed_one("q");
    CHECK(event.type == PG_INPUT_CHAR && event.codepoint == 'q');
    event = feed_one("\x07");
    CHECK(event.type == PG_INPUT_CHAR && event.codepoint == 7);

    /* SGR mouse: wheel up (64) / down (65), click press/release. */
    event = feed_one("\x1b[<64;10;5M");
    CHECK(event.type == PG_INPUT_MOUSE && event.mouse_wheel == -1 &&
          event.mouse_button == 4 && event.mouse_x == 9 && event.mouse_y == 4);
    event = feed_one("\x1b[<65;10;5M");
    CHECK(event.type == PG_INPUT_MOUSE && event.mouse_wheel == 1 &&
          event.mouse_button == 5);
    event = feed_one("\x1b[<0;3;4M");
    CHECK(event.type == PG_INPUT_MOUSE && event.mouse_button == 1 &&
          event.mouse_pressed == 1 && event.mouse_x == 2 &&
          event.mouse_y == 3);
    event = feed_one("\x1b[<0;3;4m");
    CHECK(event.type == PG_INPUT_MOUSE && event.mouse_pressed == 0);

    /* Legacy X10 mouse: ESC[M + 3 bytes (button+32, x+32, y+32).
     * Wheel up at (10,5): bytes 96, 42, 37. Wheel down: 97, 42, 37. */
    {
        const char legacy[] = "\x1b[M" "\x60" "\x2A" "\x25";
        event = feed_one(legacy);
        CHECK(event.type == PG_INPUT_MOUSE && event.mouse_wheel == -1 &&
              event.mouse_button == 4 && event.mouse_x == 9 &&
              event.mouse_y == 4);
    }
    {
        const char legacy[] = "\x1b[M" "\x61" "\x2A" "\x25";
        event = feed_one(legacy);
        CHECK(event.type == PG_INPUT_MOUSE && event.mouse_wheel == 1 &&
              event.mouse_button == 5);
    }

    /* Split sequences are reassembled across feeds. */
    pg_input_parser_init(&parser);
    pg_input_feed(&parser, (const unsigned char *)"\x1b[", 2);
    CHECK(pg_input_next(&parser, &event) == 0);
    CHECK(pg_input_has_pending(&parser) == 1);
    pg_input_feed(&parser, (const unsigned char *)"6", 1);
    CHECK(pg_input_next(&parser, &event) == 0);
    pg_input_feed(&parser, (const unsigned char *)"~", 1);
    CHECK(pg_input_next(&parser, &event) == 1 &&
          event.special == PG_SPECIAL_PAGE_DOWN);

    /* A lone ESC becomes an Esc key only after an idle flush. */
    pg_input_parser_init(&parser);
    pg_input_feed(&parser, (const unsigned char *)"\x1b", 1);
    CHECK(pg_input_next(&parser, &event) == 0);
    pg_input_flush_timeout(&parser);
    CHECK(pg_input_next(&parser, &event) == 1 &&
          event.type == PG_INPUT_CHAR && event.codepoint == 27);

    /* A partial CSI is discarded on flush, following input still works. */
    pg_input_parser_init(&parser);
    pg_input_feed(&parser, (const unsigned char *)"\x1b[5", 3);
    pg_input_flush_timeout(&parser);
    CHECK(pg_input_next(&parser, &event) == 0);
    pg_input_feed(&parser, (const unsigned char *)"j", 1);
    CHECK(pg_input_next(&parser, &event) == 1 && event.codepoint == 'j');

    /* UTF-8 characters arrive as single code points. */
    event = feed_one("\xF0\x9F\xA6\x80");
    CHECK(event.type == PG_INPUT_CHAR && event.codepoint == 0x1F980);

    /* Unknown CSI finals are ignored without swallowing the next key. */
    pg_input_parser_init(&parser);
    pg_input_feed(&parser, (const unsigned char *)"\x1b[2~j", 5);
    CHECK(pg_input_next(&parser, &event) == 1 && event.codepoint == 'j');
}

static void test_config_path(void)
{
    char path[256];

    CHECK(pg_config_resolve_path("/tmp/xdg", "/home/u", path, sizeof(path)) ==
          1);
    CHECK_STREQ(path, "/tmp/xdg/prettygit/config");
    CHECK(pg_config_resolve_path("/tmp/xdg/", "/home/u", path,
                                 sizeof(path)) == 1);
    CHECK_STREQ(path, "/tmp/xdg/prettygit/config");
    CHECK(pg_config_resolve_path("/", "/home/u", path, sizeof(path)) == 1);
    CHECK_STREQ(path, "/prettygit/config");

    CHECK(pg_config_resolve_path("", "/home/u", path, sizeof(path)) == 1);
    CHECK_STREQ(path, "/home/u/.config/prettygit/config");
    CHECK(pg_config_resolve_path("relative/xdg", "/home/u", path,
                                 sizeof(path)) == 1);
    CHECK_STREQ(path, "/home/u/.config/prettygit/config");
    CHECK(pg_config_resolve_path(NULL, "/home/u/", path, sizeof(path)) == 1);
    CHECK_STREQ(path, "/home/u/.config/prettygit/config");
    CHECK(pg_config_resolve_path(NULL, "/", path, sizeof(path)) == 1);
    CHECK_STREQ(path, "/.config/prettygit/config");

    CHECK(pg_config_resolve_path(NULL, NULL, path, sizeof(path)) == 0);
    CHECK_STREQ(path, "");
    CHECK(pg_config_resolve_path("", "", path, sizeof(path)) == 0);
    CHECK(pg_config_resolve_path("rel", "rel-home", path, sizeof(path)) == 0);
    CHECK(pg_config_resolve_path(NULL, "", path, sizeof(path)) == 0);
    CHECK(pg_config_resolve_path(NULL, "home", path, sizeof(path)) == 0);
    CHECK(pg_config_resolve_path("/tmp/xdg", "/home/u", path, 8) == -1);
    CHECK_STREQ(path, "");
}

static void test_config_parser(void)
{
    PgConfig config;
    const char *full =
        "\xEF\xBB\xBF# comment\r\n"
        "; another comment\r\n"
        "\r\n"
        "[general]\r\n"
        " watch = false \r\n"
        "[log]\n"
        "graph=true\n"
        "group_by_day = false\n"
        "[diff]\n"
        "highlight = false\n"
        "untracked=true\n";

    pg_config_init(&config);
    CHECK(config.watch == 0 && config.watch_set == 0);
    CHECK(config.graph == 0 && config.graph_set == 0);
    CHECK(config.group_by_day == 1 && config.group_by_day_set == 0);
    CHECK(config.highlight == 1 && config.highlight_set == 0);
    CHECK(config.untracked == 1 && config.untracked_set == 0);
    CHECK(config.warning == NULL);
    pg_config_parse_text(&config, full, strlen(full));
    CHECK(config.watch == 0 && config.watch_set == 1);
    CHECK(config.graph == 1 && config.graph_set == 1);
    CHECK(config.group_by_day == 0 && config.group_by_day_set == 1);
    CHECK(config.highlight == 0 && config.highlight_set == 1);
    CHECK(config.untracked == 1 && config.untracked_set == 1);
    CHECK(config.warning == NULL);
    pg_config_free(&config);

    /* Duplicate sections merge; the last valid value wins, while a later
     * invalid value is warned and leaves the valid value in place. */
    pg_config_init(&config);
    pg_config_parse_text(
        &config,
        "[log]\ngraph = true\n"
        "[general]\nwatch = true\n"
        "[log]\ngroup_by_day = false\ngraph = maybe\n",
        strlen("[log]\ngraph = true\n"
               "[general]\nwatch = true\n"
               "[log]\ngroup_by_day = false\ngraph = maybe\n"));
    CHECK(config.watch == 1 && config.watch_set == 1);
    CHECK(config.graph == 1);
    CHECK(config.group_by_day == 0);
    CHECK(config.warning != NULL &&
          strstr(config.warning, "line 7") != NULL &&
          strstr(config.warning, "invalid value") != NULL);
    pg_config_free(&config);

    /* Every malformed class produces a warning and continues. */
    {
        struct {
            const char *text;
            const char *needle;
        } cases[] = {
            {"log\n", "expected key = value"},
            {"= true\n", "missing key"},
            {"[log\ngraph = true\n", "unterminated section"},
            {"[log] junk\n", "unexpected text after section header"},
            {"[log]\ngraph = yes\n", "invalid value"},
            {"[log]\ngraph =\n", "empty value"},
            {"[log]\nunknown = true\n", "unknown key"},
            {"[nope]\ngraph = true\n", "unknown section"},
            {"[general]\ngraph = true\n", "unknown key"},
            {"graph = true\n", "outside a section"},
        };
        size_t i;

        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            pg_config_init(&config);
            pg_config_parse_text(&config, cases[i].text,
                                 strlen(cases[i].text));
            CHECK(config.warning != NULL &&
                  strstr(config.warning, cases[i].needle) != NULL);
            CHECK(config.graph_set == 0 && config.watch_set == 0);
            pg_config_free(&config);
        }
    }

    /* Unknown/misplaced keys never apply; values are strict lowercase. */
    pg_config_init(&config);
    pg_config_parse_text(&config, "[log]\ngraph = True\n",
                         strlen("[log]\ngraph = True\n"));
    CHECK(config.graph_set == 0 && config.graph == 0);
    CHECK(config.warning && strstr(config.warning, "line 2"));
    pg_config_free(&config);

    /* Control bytes from the file are sanitized in warnings. */
    pg_config_init(&config);
    {
        const char bad[] = "[log]\ngraph = tr\x01ue\n";
        pg_config_parse_text(&config, bad, sizeof(bad) - 1);
        CHECK(config.warning != NULL);
        if (config.warning) {
            CHECK(strchr(config.warning, '\x01') == NULL);
        }
    }
    pg_config_free(&config);

    /* Valid UTF-8 key text is preserved; invalid bytes become '?'. */
    pg_config_init(&config);
    {
        const char invalid_key[] = "[log]\nfoo\xff" "bar = true\n";
        pg_config_parse_text(&config, invalid_key, sizeof(invalid_key) - 1);
        CHECK(config.warning != NULL);
        if (config.warning) {
            CHECK(strstr(config.warning, "foo?bar") != NULL);
            CHECK(memchr(config.warning, 0xff,
                         strlen(config.warning)) == NULL);
        }
    }
    pg_config_free(&config);
    pg_config_init(&config);
    {
        const char invalid_tail[] = "[log]\nbad\xc3" " = true\n";
        pg_config_parse_text(&config, invalid_tail, sizeof(invalid_tail) - 1);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "bad?") != NULL);
    }
    pg_config_free(&config);
    pg_config_init(&config);
    {
        const char valid_key[] = "[log]\ncaf\xc3\xa9 = true\n";
        pg_config_parse_text(&config, valid_key, sizeof(valid_key) - 1);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "caf\xc3\xa9") != NULL);
    }
    pg_config_free(&config);

    /* Warnings stay bounded when many lines are malformed. */
    {
        char *many = malloc(200 * 9);
        size_t i;

        CHECK(many != NULL);
        if (many) {
            for (i = 0; i < 200; i++) {
                memcpy(many + i * 9, "bad line\n", 9);
            }
            pg_config_init(&config);
            pg_config_parse_text(&config, many, 200 * 9);
            CHECK(config.warning != NULL);
            if (config.warning) {
                CHECK(strlen(config.warning) < PG_CONFIG_WARNING_MAX);
            }
            pg_config_free(&config);
            free(many);
        }
    }
}

static void test_config_loader(void)
{
    PgConfig config;
    char temp_template[] = "/tmp/pg-config-XXXXXX";
    char *temp_dir;
    int fd = -1;

    pg_config_init(&config);
    pg_config_load_file(&config, "/nonexistent/pg-config-missing");
    CHECK(config.warning == NULL);
    CHECK(config.group_by_day == 1 && config.highlight == 1 &&
          config.untracked == 1);
    pg_config_free(&config);

    /* A valid file applies values and leaves no warning. */
    fd = mkstemp(temp_template);
    CHECK(fd >= 0);
    if (fd >= 0) {
        const char *text = "[log]\ngraph = true\n[general]\nwatch = true\n";
        CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
        close(fd);
        pg_config_init(&config);
        pg_config_load_file(&config, temp_template);
        CHECK(config.warning == NULL);
        CHECK(config.graph == 1 && config.graph_set == 1);
        CHECK(config.watch == 1 && config.watch_set == 1);
        CHECK(config.group_by_day == 1);
        pg_config_free(&config);
        unlink(temp_template);
    }

    /* An oversize file warns and applies no values. */
    strcpy(temp_template, "/tmp/pg-config-XXXXXX");
    fd = mkstemp(temp_template);
    CHECK(fd >= 0);
    if (fd >= 0) {
        const char *prefix = "[log]\ngraph = true\n";
        char fill[1024];
        size_t remaining = PG_CONFIG_MAX_BYTES + 1 - strlen(prefix);

        memset(fill, '#', sizeof(fill));
        fill[sizeof(fill) - 1] = '\n';
        CHECK(write(fd, prefix, strlen(prefix)) == (ssize_t)strlen(prefix));
        while (remaining > 0) {
            size_t chunk = remaining < sizeof(fill) ? remaining : sizeof(fill);
            CHECK(write(fd, fill, chunk) == (ssize_t)chunk);
            remaining -= chunk;
        }
        close(fd);
        pg_config_init(&config);
        pg_config_load_file(&config, temp_template);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "exceeds") != NULL);
        CHECK(config.graph_set == 0 && config.graph == 0);
        pg_config_free(&config);
        unlink(temp_template);
    }

    /* A directory path warns and keeps defaults. */
    {
        char dir_template[] = "/tmp/pg-config-dir-XXXXXX";
        temp_dir = mkdtemp(dir_template);
        CHECK(temp_dir != NULL);
        if (temp_dir) {
            pg_config_init(&config);
            pg_config_load_file(&config, temp_dir);
            CHECK(config.warning != NULL &&
                  strstr(config.warning, "directory") != NULL);
            CHECK(config.group_by_day == 1);
            pg_config_free(&config);
            rmdir(temp_dir);
        }
    }

    /* ENOTDIR is reported, unlike a missing file. */
    strcpy(temp_template, "/tmp/pg-config-XXXXXX");
    fd = mkstemp(temp_template);
    CHECK(fd >= 0);
    if (fd >= 0) {
        char not_dir_path[sizeof(temp_template) + 16];

        close(fd);
        snprintf(not_dir_path, sizeof(not_dir_path), "%s/config",
                 temp_template);
        pg_config_init(&config);
        pg_config_load_file(&config, not_dir_path);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "directory") != NULL);
        CHECK(config.group_by_day == 1 && config.graph_set == 0);
        pg_config_free(&config);
        unlink(temp_template);
    }

    /* An overlong resolved path warns instead of failing silently. */
    {
        const char *saved = getenv("XDG_CONFIG_HOME");
        char *saved_copy = saved ? strdup(saved) : NULL;
        char *long_xdg = malloc(5000);

        CHECK(long_xdg != NULL);
        if (long_xdg) {
            memset(long_xdg, 'x', 4999);
            long_xdg[0] = '/';
            long_xdg[4999] = '\0';
            CHECK(setenv("XDG_CONFIG_HOME", long_xdg, 1) == 0);
            pg_config_init(&config);
            pg_config_load(&config);
            CHECK(config.warning != NULL &&
                  strstr(config.warning, "too long") != NULL);
            CHECK(config.watch_set == 0 && config.graph_set == 0 &&
                  config.group_by_day_set == 0 &&
                  config.highlight_set == 0 &&
                  config.untracked_set == 0);
            CHECK(config.watch == 0 && config.graph == 0 &&
                  config.group_by_day == 1 && config.highlight == 1 &&
                  config.untracked == 1);
            pg_config_free(&config);
            if (saved_copy) {
                CHECK(setenv("XDG_CONFIG_HOME", saved_copy, 1) == 0);
            } else {
                unsetenv("XDG_CONFIG_HOME");
            }
            free(long_xdg);
        }
        free(saved_copy);
    }
}

static void test_config_precedence(void)
{
    PgConfig config;
    PgLogOptions log;
    PgDiffOptions diff;
    char *error = NULL;
    static char *args[8];

    pg_config_init(&config);
    config.graph = 1;
    config.graph_set = 1;
    config.group_by_day = 0;
    config.group_by_day_set = 1;
    config.watch = 1;
    config.watch_set = 1;
    config.highlight = 0;
    config.highlight_set = 1;
    config.untracked = 0;
    config.untracked_set = 1;

    /* Config alone. */
    args[0] = (char *)"log";
    CHECK(pg_log_parse_options_with_config(1, args, 1, &log, &error,
                                           &config) == 0);
    CHECK(log.graph == 1 && log.group_by_day == 0 && log.watch == 1);
    pg_log_options_free(&log);

    /* Config false + explicit enabling CLI flag. */
    args[0] = (char *)"log";
    args[1] = (char *)"--group-by-day";
    args[2] = (char *)"--graph";
    CHECK(pg_log_parse_options_with_config(3, args, 1, &log, &error,
                                           &config) == 0);
    CHECK(log.graph == 1 && log.group_by_day == 1);
    pg_log_options_free(&log);

    /* Config true + explicit disabling CLI flags. */
    pg_config_init(&config);
    config.graph = 1;
    config.graph_set = 1;
    config.group_by_day = 1;
    config.group_by_day_set = 1;
    config.watch = 1;
    config.watch_set = 1;
    args[0] = (char *)"log";
    args[1] = (char *)"--no-graph";
    args[2] = (char *)"--no-group-by-day";
    args[3] = (char *)"--no-watch";
    CHECK(pg_log_parse_options_with_config(4, args, 1, &log, &error,
                                           &config) == 0);
    CHECK(log.graph == 0 && log.group_by_day == 0 && log.watch == 0);
    pg_log_options_free(&log);

    /* Config graph false + explicit --graph. */
    pg_config_init(&config);
    config.graph = 0;
    config.graph_set = 1;
    args[0] = (char *)"log";
    args[1] = (char *)"--graph";
    CHECK(pg_log_parse_options_with_config(2, args, 1, &log, &error,
                                           &config) == 0);
    CHECK(log.graph == 1);
    pg_log_options_free(&log);

    /* Diff config defaults and complementary overrides. */
    pg_config_init(&config);
    config.highlight = 0;
    config.highlight_set = 1;
    config.untracked = 0;
    config.untracked_set = 1;
    config.watch = 1;
    config.watch_set = 1;

    args[0] = (char *)"diff";
    CHECK(pg_diff_parse_options_with_config(1, args, 1, &diff, &error,
                                            &config) == 0);
    CHECK(diff.no_highlight == 1 && diff.include_untracked == 0 &&
          diff.watch == 1);
    pg_diff_options_free(&diff);

    args[0] = (char *)"diff";
    args[1] = (char *)"--highlight";
    args[2] = (char *)"--untracked";
    args[3] = (char *)"--no-watch";
    CHECK(pg_diff_parse_options_with_config(4, args, 1, &diff, &error,
                                            &config) == 0);
    CHECK(diff.no_highlight == 0 && diff.include_untracked == 1 &&
          diff.watch == 0);
    pg_diff_options_free(&diff);

    pg_config_init(&config);
    config.highlight = 1;
    config.highlight_set = 1;
    config.untracked = 1;
    config.untracked_set = 1;
    config.watch = 0;
    config.watch_set = 1;
    args[0] = (char *)"diff";
    args[1] = (char *)"--no-highlight";
    args[2] = (char *)"--no-untracked";
    args[3] = (char *)"--watch";
    CHECK(pg_diff_parse_options_with_config(4, args, 1, &diff, &error,
                                            &config) == 0);
    CHECK(diff.no_highlight == 1 && diff.include_untracked == 0 &&
          diff.watch == 1);
    pg_diff_options_free(&diff);
    /* Config untracked false alone must not trigger the CLI conflict rule. */
    pg_config_init(&config);
    config.untracked = 0;
    config.untracked_set = 1;
    args[0] = (char *)"diff";
    args[1] = (char *)"--staged";
    CHECK(pg_diff_parse_options_with_config(2, args, 1, &diff, &error,
                                            &config) == 0);
    CHECK(diff.mode == PG_DIFF_STAGED && diff.include_untracked == 0);
    pg_diff_options_free(&diff);
    free(error);
}

static void test_config_explicit_loader(void)
{
    PgConfig config;
    char temp_template[] = "/tmp/pg-config-exp-XXXXXX";
    char *temp_dir;
    char *error = NULL;
    int fd;

    /* Missing explicit file is an I/O failure, not a silent default. */
    pg_config_init(&config);
    CHECK(pg_config_load_explicit(
              &config, "/nonexistent/pg-config-explicit-missing",
              &error) == -1);
    CHECK(error != NULL &&
          strstr(error, "/nonexistent/pg-config-explicit-missing") != NULL);
    CHECK(config.warning == NULL && config.group_by_day == 1 &&
          config.graph_set == 0 && config.watch_set == 0);
    free(error);
    error = NULL;
    pg_config_free(&config);

    /* Path bytes in explicit errors are sanitized like config warnings. */
    pg_config_init(&config);
    CHECK(pg_config_load_explicit(&config, "/tmp/pg-no\x01" "such",
                                  &error) == -1);
    CHECK(error != NULL && strstr(error, "pg-no?such") != NULL &&
          memchr(error, 0x01, strlen(error)) == NULL);
    free(error);
    error = NULL;
    pg_config_free(&config);

    fd = mkstemp(temp_template);
    CHECK(fd >= 0);
    if (fd >= 0) {
        const char *valid =
            "[log]\ngraph = true\n[diff]\nuntracked = false\n";

        CHECK(write(fd, valid, strlen(valid)) == (ssize_t)strlen(valid));
        close(fd);
        pg_config_init(&config);
        CHECK(pg_config_load_explicit(&config, temp_template, &error) == 0);
        CHECK(error == NULL && config.warning == NULL);
        CHECK(config.graph == 1 && config.graph_set == 1);
        CHECK(config.untracked == 0 && config.untracked_set == 1);
        pg_config_free(&config);

        /* Malformed content succeeds with a warning and keeps defaults. */
        {
            const char *malformed = "[log]\ngroup_by_day = maybe\n";
            int wfd = open(temp_template, O_WRONLY | O_TRUNC);
            CHECK(wfd >= 0);
            if (wfd >= 0) {
                CHECK(write(wfd, malformed, strlen(malformed)) ==
                      (ssize_t)strlen(malformed));
                close(wfd);
            }
        }
        pg_config_init(&config);
        CHECK(pg_config_load_explicit(&config, temp_template, &error) == 0);
        CHECK(error == NULL && config.warning != NULL &&
              strstr(config.warning, "line 2") != NULL &&
              strstr(config.warning, "invalid value") != NULL);
        CHECK(config.group_by_day == 1 && config.group_by_day_set == 0);
        pg_config_free(&config);

        /* Oversize explicit content warns but still lets the session run. */
        {
            const char *prefix = "[log]\ngraph = true\n";
            char fill[1024];
            size_t remaining = PG_CONFIG_MAX_BYTES + 1 - strlen(prefix);
            int wfd = open(temp_template, O_WRONLY | O_TRUNC);

            memset(fill, '#', sizeof(fill));
            fill[sizeof(fill) - 1] = '\n';
            CHECK(wfd >= 0);
            if (wfd >= 0) {
                CHECK(write(wfd, prefix, strlen(prefix)) ==
                      (ssize_t)strlen(prefix));
                while (remaining > 0) {
                    size_t chunk =
                        remaining < sizeof(fill) ? remaining : sizeof(fill);
                    CHECK(write(wfd, fill, chunk) == (ssize_t)chunk);
                    remaining -= chunk;
                }
                close(wfd);
            }
        }
        pg_config_init(&config);
        CHECK(pg_config_load_explicit(&config, temp_template, &error) == 0);
        CHECK(error == NULL && config.warning != NULL &&
              strstr(config.warning, "exceeds") != NULL);
        CHECK(config.graph == 0 && config.graph_set == 0);
        pg_config_free(&config);
        unlink(temp_template);
    }

    /* An explicit directory is an I/O failure up front. */
    {
        char dir_template[] = "/tmp/pg-config-expdir-XXXXXX";

        temp_dir = mkdtemp(dir_template);
        CHECK(temp_dir != NULL);
        if (temp_dir) {
            pg_config_init(&config);
            CHECK(pg_config_load_explicit(&config, temp_dir, &error) == -1);
            CHECK(error != NULL &&
                  strstr(error, "directory") != NULL &&
                  strstr(error, temp_dir) != NULL);
            CHECK(config.warning == NULL && config.group_by_day == 1 &&
                  config.graph_set == 0);
            free(error);
            error = NULL;
            pg_config_free(&config);
            rmdir(temp_dir);
        }
    }

    /* A FIFO must not block open(): explicit fails, default warns. */
    {
        char fifo_dir_template[] = "/tmp/pg-config-fifo-XXXXXX";
        char fifo_path[64];

        temp_dir = mkdtemp(fifo_dir_template);
        CHECK(temp_dir != NULL);
        if (temp_dir) {
            snprintf(fifo_path, sizeof(fifo_path), "%s/config", temp_dir);
            CHECK(mkfifo(fifo_path, 0600) == 0);

            pg_config_init(&config);
            CHECK(pg_config_load_explicit(&config, fifo_path, &error) == -1);
            CHECK(error != NULL &&
                  strstr(error, "not a regular file") != NULL &&
                  strstr(error, fifo_path) != NULL);
            CHECK(config.warning == NULL && config.group_by_day == 1 &&
                  config.graph_set == 0 && config.watch_set == 0);
            free(error);
            error = NULL;
            pg_config_free(&config);

            pg_config_init(&config);
            pg_config_load_file(&config, fifo_path);
            CHECK(config.warning != NULL &&
                  strstr(config.warning, "not a regular file") != NULL &&
                  strstr(config.warning, fifo_path) != NULL);
            CHECK(config.group_by_day == 1 && config.graph_set == 0);
            pg_config_free(&config);

            unlink(fifo_path);
            rmdir(temp_dir);
        }
    }
}

static void test_config_option_parsing(void)
{
    PgLogOptions log;
    PgDiffOptions diff;
    char *error = NULL;
    static char *argv[8];
    int i;

    for (i = 0; i < 8; i++) {
        argv[i] = NULL;
    }

    /* Log: separate and = forms; last one wins; works after a revision. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--config";
    argv[2] = (char *)"first.cfg";
    CHECK(pg_log_parse_options(3, argv, 1, &log, &error) == 0);
    CHECK_STREQ(log.config_path, "first.cfg");
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--config=second.cfg";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == 0);
    CHECK_STREQ(log.config_path, "second.cfg");
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--config";
    argv[2] = (char *)"first.cfg";
    argv[3] = (char *)"--config=second.cfg";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 0);
    CHECK_STREQ(log.config_path, "second.cfg");
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"HEAD";
    argv[2] = (char *)"--config";
    argv[3] = (char *)"after-rev.cfg";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 0);
    CHECK(log.revision_count == 1);
    CHECK_STREQ(log.revisions[0], "HEAD");
    CHECK_STREQ(log.config_path, "after-rev.cfg");
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    /* After -- the token is a pathspec, never --config. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--";
    argv[2] = (char *)"--config";
    argv[3] = (char *)"path.cfg";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 0);
    CHECK(log.config_path == NULL);
    CHECK(log.pathspec_count == 2);
    CHECK_STREQ(log.pathspecs[0], "--config");
    CHECK_STREQ(log.pathspecs[1], "path.cfg");
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    /* Missing or empty values are parse errors. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--config";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--config") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--config=";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--config") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--config";
    argv[2] = (char *)"";
    CHECK(pg_log_parse_options(3, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--config") != NULL);
    free(error);
    error = NULL;

    /* --help wins before any config loading. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--config";
    argv[2] = (char *)"missing.cfg";
    argv[3] = (char *)"--help";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 1);
    free(error);
    error = NULL;

    /* Diff: same extraction and errors; after -- is a pathspec. */
    argv[0] = (char *)"diff";
    argv[1] = (char *)"--config=diff.cfg";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == 0);
    CHECK_STREQ(diff.config_path, "diff.cfg");
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"HEAD";
    argv[2] = (char *)"--config";
    argv[3] = (char *)"diff-two.cfg";
    CHECK(pg_diff_parse_options(4, argv, 1, &diff, &error) == 0);
    CHECK(diff.revision_count == 1 && diff.config_path != NULL);
    CHECK_STREQ(diff.config_path, "diff-two.cfg");
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--";
    argv[2] = (char *)"--config";
    argv[3] = (char *)"path.cfg";
    CHECK(pg_diff_parse_options(4, argv, 1, &diff, &error) == 0);
    CHECK(diff.config_path == NULL && diff.pathspec_count == 2);
    CHECK_STREQ(diff.pathspecs[0], "--config");
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--config";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == -1);
    CHECK(error != NULL && strstr(error, "--config") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--config=";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == -1);
    CHECK(error != NULL && strstr(error, "--config") != NULL);
    free(error);
}

static int theme_luminance(const short rgb[3])
{
    return 2126 * rgb[0] + 7152 * rgb[1] + 722 * rgb[2];
}

static void test_theme_names(void)
{
    PgThemeName name;
    PgThemeId id;
    static const PgThemeName latte = {0, PG_THEME_CATPPUCCIN_LATTE};
    static const PgThemeName mocha = {0, PG_THEME_CATPPUCCIN_MOCHA};
    static const PgThemeName sol_fam = {1, PG_THEME_FAMILY_SOLARIZED};
    static const PgThemeName gruv_fam = {1, PG_THEME_FAMILY_GRUVBOX};

    CHECK(pg_theme_parse_name("system", &name) == 1);
    CHECK(name.is_family && name.value == PG_THEME_FAMILY_SYSTEM);
    CHECK(pg_theme_parse_name("catppuccin", &name) == 1);
    CHECK(name.is_family && name.value == PG_THEME_FAMILY_CATPPUCCIN);
    CHECK(pg_theme_parse_name("solarized", &name) == 1);
    CHECK(name.is_family && name.value == PG_THEME_FAMILY_SOLARIZED);
    CHECK(pg_theme_parse_name("gruvbox", &name) == 1);
    CHECK(name.is_family && name.value == PG_THEME_FAMILY_GRUVBOX);

    CHECK(pg_theme_parse_name("catppuccin-latte", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_CATPPUCCIN_LATTE);
    CHECK(pg_theme_parse_name("catppuccin-mocha", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(pg_theme_parse_name("solarized-light", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_SOLARIZED_LIGHT);
    CHECK(pg_theme_parse_name("solarized-dark", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_SOLARIZED_DARK);
    CHECK(pg_theme_parse_name("gruvbox-light", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_GRUVBOX_LIGHT);
    CHECK(pg_theme_parse_name("gruvbox-dark", &name) == 1);
    CHECK(!name.is_family && name.value == PG_THEME_GRUVBOX_DARK);

    CHECK(pg_theme_parse_name("", &name) == 0);
    CHECK(pg_theme_parse_name(NULL, &name) == 0);
    CHECK(pg_theme_parse_name("system-light", &name) == 0);
    CHECK(pg_theme_parse_name("system-dark", &name) == 0);
    CHECK(pg_theme_parse_name("Catppuccin", &name) == 0);
    CHECK(pg_theme_parse_name("catppuccin_latte", &name) == 0);
    CHECK(pg_theme_parse_name("solarized-light ", &name) == 0);
    CHECK(pg_theme_parse_name("night", &name) == 0);

    CHECK(pg_theme_name_for_side(&latte, 1, &id) && id == PG_THEME_CATPPUCCIN_LATTE);
    CHECK(pg_theme_name_valid_for_side(&latte, 1) == 1);
    CHECK(pg_theme_name_valid_for_side(&latte, 0) == 0);
    CHECK(pg_theme_name_valid_for_side(&mocha, 0) == 1);
    CHECK(pg_theme_name_valid_for_side(&mocha, 1) == 0);
    CHECK(pg_theme_name_for_side(&sol_fam, 1, &id) &&
          id == PG_THEME_SOLARIZED_LIGHT);
    CHECK(pg_theme_name_for_side(&sol_fam, 0, &id) &&
          id == PG_THEME_SOLARIZED_DARK);
    CHECK(pg_theme_name_valid_for_side(&gruv_fam, 0) == 1);
    CHECK(pg_theme_is_light(PG_THEME_SYSTEM_LIGHT) == 1);
    CHECK(pg_theme_is_light(PG_THEME_SYSTEM_DARK) == 0);
    CHECK(pg_theme_is_light(PG_THEME_CATPPUCCIN_LATTE) == 1);
    CHECK(pg_theme_is_light(PG_THEME_CATPPUCCIN_MOCHA) == 0);
    CHECK(pg_theme_is_light(PG_THEME_SOLARIZED_LIGHT) == 1);
    CHECK(pg_theme_is_light(PG_THEME_SOLARIZED_DARK) == 0);
    CHECK(pg_theme_is_light(PG_THEME_GRUVBOX_LIGHT) == 1);
    CHECK(pg_theme_is_light(PG_THEME_GRUVBOX_DARK) == 0);
}

static void test_theme_resolve(void)
{
    PgThemePlan plan;
    PgThemeName system = {1, PG_THEME_FAMILY_SYSTEM};
    PgThemeName ctp = {1, PG_THEME_FAMILY_CATPPUCCIN};
    PgThemeName sol = {1, PG_THEME_FAMILY_SOLARIZED};
    PgThemeName gruv = {1, PG_THEME_FAMILY_GRUVBOX};
    PgThemeName latte = {0, PG_THEME_CATPPUCCIN_LATTE};
    PgThemeName mocha = {0, PG_THEME_CATPPUCCIN_MOCHA};
    PgThemeName sol_light = {0, PG_THEME_SOLARIZED_LIGHT};
    PgThemeName sol_dark = {0, PG_THEME_SOLARIZED_DARK};
    PgThemeName gruv_light = {0, PG_THEME_GRUVBOX_LIGHT};
    PgThemeName gruv_dark = {0, PG_THEME_GRUVBOX_DARK};

    /* Defaults: System follows both sides. */
    pg_theme_resolve(NULL, 0, NULL, 0, NULL, 0, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_SYSTEM_LIGHT);
    CHECK(plan.dark_id == PG_THEME_SYSTEM_DARK);
    CHECK(plan.pinned == 0);

    /* CLI family replaces config entirely; config overrides ignored. */
    pg_theme_resolve(&ctp, 1, &sol, 1, &gruv_light, 1, &sol_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_CATPPUCCIN_LATTE);
    CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.pinned == 0);

    /* CLI variant pins both sides and ignores config. */
    pg_theme_resolve(&gruv_dark, 1, &ctp, 1, &latte, 1, &sol_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.dark_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.pinned == 1);

    /* Config family follows both sides. */
    pg_theme_resolve(NULL, 0, &ctp, 1, NULL, 0, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_CATPPUCCIN_LATTE);
    CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.pinned == 0);

    /* Config variant alone pins both sides. */
    pg_theme_resolve(NULL, 0, &mocha, 1, NULL, 0, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.pinned == 1);

    /* Side overrides win over theme and disable global pinning. */
    pg_theme_resolve(NULL, 0, &mocha, 1, &sol_light, 1, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_SOLARIZED_LIGHT);
    CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.pinned == 0);
    pg_theme_resolve(NULL, 0, &mocha, 1, NULL, 0, &gruv_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.dark_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.pinned == 0);

    /* Mixed families on both sides, theme ignored. */
    pg_theme_resolve(NULL, 0, &ctp, 1, &gruv_light, 1, &sol_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_GRUVBOX_LIGHT);
    CHECK(plan.dark_id == PG_THEME_SOLARIZED_DARK);
    CHECK(plan.pinned == 0);

    /* Families on sides resolve per side; System side applies. */
    pg_theme_resolve(NULL, 0, NULL, 0, &sol, 1, &system, 1, &plan);
    CHECK(plan.light_id == PG_THEME_SOLARIZED_LIGHT);
    CHECK(plan.dark_id == PG_THEME_SYSTEM_DARK);
    CHECK(plan.pinned == 0);
    pg_theme_resolve(NULL, 0, &gruv, 1, &system, 1, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_SYSTEM_LIGHT);
    CHECK(plan.dark_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.pinned == 0);

    /* Only one side set: the other falls back to System or theme. */
    pg_theme_resolve(NULL, 0, NULL, 0, &gruv_light, 1, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_GRUVBOX_LIGHT);
    CHECK(plan.dark_id == PG_THEME_SYSTEM_DARK);
    CHECK(plan.pinned == 0);
    pg_theme_resolve(NULL, 0, NULL, 0, NULL, 0, &gruv_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_SYSTEM_LIGHT);
    CHECK(plan.dark_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.pinned == 0);
    pg_theme_resolve(NULL, 0, &sol, 1, NULL, 0, &gruv_dark, 1, &plan);
    CHECK(plan.light_id == PG_THEME_SOLARIZED_LIGHT);
    CHECK(plan.dark_id == PG_THEME_GRUVBOX_DARK);
    CHECK(plan.pinned == 0);
    pg_theme_resolve(NULL, 0, &latte, 1, &mocha, 1, NULL, 0, &plan);
    CHECK(plan.light_id == PG_THEME_CATPPUCCIN_MOCHA);
    CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_LATTE);
    CHECK(plan.pinned == 0);
}

static void test_theme_config_parser(void)
{
    PgConfig config;
    const char *valid =
        "[general]\n"
        "theme = catppuccin\n"
        "theme_light = gruvbox-light\n"
        "theme_dark = solarized-dark\n";

    pg_config_init(&config);
    CHECK(config.theme_set == 0 && config.theme_light_set == 0 &&
          config.theme_dark_set == 0);
    pg_config_parse_text(&config, valid, strlen(valid));
    CHECK(config.warning == NULL);
    CHECK(config.theme_set == 1 && config.theme.is_family &&
          config.theme.value == PG_THEME_FAMILY_CATPPUCCIN);
    CHECK(config.theme_light_set == 1 && !config.theme_light.is_family &&
          config.theme_light.value == PG_THEME_GRUVBOX_LIGHT);
    CHECK(config.theme_dark_set == 1 && !config.theme_dark.is_family &&
          config.theme_dark.value == PG_THEME_SOLARIZED_DARK);
    pg_config_free(&config);

    /* Families accepted per side; repeated keys use the last value. */
    {
        const char *text =
            "[general]\n"
            "theme = solarized\n"
            "theme = gruvbox\n"
            "theme_light = system\n"
            "theme_dark = catppuccin\n";
        PgThemePlan plan;

        pg_config_init(&config);
        pg_config_parse_text(&config, text, strlen(text));
        CHECK(config.warning == NULL);
        CHECK(config.theme_set && config.theme.is_family &&
              config.theme.value == PG_THEME_FAMILY_GRUVBOX);
        CHECK(config.theme_light_set && config.theme_light.is_family &&
              config.theme_light.value == PG_THEME_FAMILY_SYSTEM);
        CHECK(config.theme_dark_set && config.theme_dark.is_family &&
              config.theme_dark.value == PG_THEME_FAMILY_CATPPUCCIN);
        pg_theme_resolve(NULL, 0, &config.theme, config.theme_set,
                         &config.theme_light, config.theme_light_set,
                         &config.theme_dark, config.theme_dark_set, &plan);
        CHECK(plan.light_id == PG_THEME_SYSTEM_LIGHT);
        CHECK(plan.dark_id == PG_THEME_CATPPUCCIN_MOCHA);
        CHECK(plan.pinned == 0);
        pg_config_free(&config);
    }

    /* Invalid values warn per key, are ignored, and valid keys still apply. */
    {
        const char *ascii =
            "[general]\n"
            "theme = system-light\n"
            "theme_light = catppuccin-mocha\n"
            "theme_dark = gruvbox-light\n"
            "theme_dark = SOLARIZED_DARK\n";

        pg_config_init(&config);
        pg_config_parse_text(&config, ascii, strlen(ascii));
        CHECK(config.theme_set == 0 && config.theme_light_set == 0 &&
              config.theme_dark_set == 0);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "line 2") != NULL &&
              strstr(config.warning, "invalid value for [general] theme") !=
                  NULL &&
              strstr(config.warning, "theme_light") != NULL &&
              strstr(config.warning, "theme_dark") != NULL);
        pg_config_free(&config);
    }

    /* Wrong section, empty value and non-general section are rejected. */
    {
        const char *text =
            "[log]\n"
            "theme = catppuccin\n"
            "[general]\n"
            "theme =\n";
        pg_config_init(&config);
        pg_config_parse_text(&config, text, strlen(text));
        CHECK(config.theme_set == 0);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "unknown key 'theme'") != NULL &&
              strstr(config.warning, "empty value") != NULL);
        pg_config_free(&config);
    }

    /* Invalid later value leaves an earlier valid value intact. */
    {
        const char *text =
            "[general]\n"
            "theme_light = gruvbox-light\n"
            "theme_light = catppuccin-mocha\n";
        pg_config_init(&config);
        pg_config_parse_text(&config, text, strlen(text));
        CHECK(config.theme_light_set == 1 &&
              config.theme_light.value == PG_THEME_GRUVBOX_LIGHT);
        CHECK(config.warning != NULL &&
              strstr(config.warning, "line 3") != NULL);
        pg_config_free(&config);
    }
}

static void test_theme_cli_options(void)
{
    PgLogOptions log;
    PgDiffOptions diff;
    char *error = NULL;
    static char *argv[8];
    int i;

    for (i = 0; i < 8; i++) {
        argv[i] = NULL;
    }

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme";
    argv[2] = (char *)"catppuccin-latte";
    CHECK(pg_log_parse_options(3, argv, 1, &log, &error) == 0);
    CHECK(log.theme_set == 1 && !log.theme.is_family &&
          log.theme.value == PG_THEME_CATPPUCCIN_LATTE);
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme=gruvbox";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == 0);
    CHECK(log.theme_set == 1 && log.theme.is_family &&
          log.theme.value == PG_THEME_FAMILY_GRUVBOX);
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    /* Repeated options: last valid wins. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme";
    argv[2] = (char *)"solarized";
    argv[3] = (char *)"--theme=gruvbox-dark";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 0);
    CHECK(log.theme_set == 1 && !log.theme.is_family &&
          log.theme.value == PG_THEME_GRUVBOX_DARK);
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    /* After -- it is a pathspec, not an option. */
    argv[0] = (char *)"log";
    argv[1] = (char *)"--";
    argv[2] = (char *)"--theme";
    argv[3] = (char *)"catppuccin";
    CHECK(pg_log_parse_options(4, argv, 1, &log, &error) == 0);
    CHECK(log.theme_set == 0 && log.pathspec_count == 2);
    pg_log_options_free(&log);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--theme") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme=";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--theme") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme";
    argv[2] = (char *)"";
    CHECK(pg_log_parse_options(3, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "--theme") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"log";
    argv[1] = (char *)"--theme=system-light";
    CHECK(pg_log_parse_options(2, argv, 1, &log, &error) == -1);
    CHECK(error != NULL && strstr(error, "invalid theme") != NULL);
    free(error);
    error = NULL;

    /* Diff parser: same forms and errors. */
    argv[0] = (char *)"diff";
    argv[1] = (char *)"--theme=catppuccin-mocha";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == 0);
    CHECK(diff.theme_set == 1 && !diff.theme.is_family &&
          diff.theme.value == PG_THEME_CATPPUCCIN_MOCHA);
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"HEAD";
    argv[2] = (char *)"--theme";
    argv[3] = (char *)"solarized";
    CHECK(pg_diff_parse_options(4, argv, 1, &diff, &error) == 0);
    CHECK(diff.revision_count == 1 && diff.theme_set == 1 &&
          diff.theme.is_family &&
          diff.theme.value == PG_THEME_FAMILY_SOLARIZED);
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--";
    argv[2] = (char *)"--theme";
    argv[3] = (char *)"catppuccin";
    CHECK(pg_diff_parse_options(4, argv, 1, &diff, &error) == 0);
    CHECK(diff.theme_set == 0 && diff.pathspec_count == 2);
    pg_diff_options_free(&diff);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--theme";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == -1);
    CHECK(error != NULL && strstr(error, "--theme") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--theme=";
    CHECK(pg_diff_parse_options(2, argv, 1, &diff, &error) == -1);
    CHECK(error != NULL && strstr(error, "--theme") != NULL);
    free(error);
    error = NULL;

    argv[0] = (char *)"diff";
    argv[1] = (char *)"--theme";
    argv[2] = (char *)"Catppuccin";
    CHECK(pg_diff_parse_options(3, argv, 1, &diff, &error) == -1);
    CHECK(error != NULL && strstr(error, "invalid theme") != NULL);
    free(error);
    error = NULL;
}

static void test_theme_palettes(void)
{
    short rgb[3];
    int id;
    int role;
    int a;
    int b;

    pg_theme_palette_entry(PG_THEME_SYSTEM_LIGHT, PG_ROLE_ADD_BG, rgb);
    CHECK(rgb[0] == 865 && rgb[1] == 945 && rgb[2] == 885);
    pg_theme_palette_entry(PG_THEME_SYSTEM_DARK, PG_ROLE_ADD_BG, rgb);
    CHECK(rgb[0] == 126 && rgb[1] == 220 && rgb[2] == 177);
    pg_theme_palette_entry(PG_THEME_SYSTEM_LIGHT, PG_ROLE_SELECT_BG, rgb);
    CHECK(rgb[0] == 840 && rgb[1] == 867 && rgb[2] == 961);

    for (id = 0; id < PG_THEME_COUNT; id++) {
        short add[3];
        short del[3];
        short sel_bg[3];
        short sel_fg[3];
        short lanes[PG_GRAPH_HUES][3];

        pg_theme_palette_entry(id, PG_ROLE_ADD_BG, add);
        pg_theme_palette_entry(id, PG_ROLE_DEL_BG, del);
        CHECK(memcmp(add, del, sizeof(add)) != 0);

        for (role = 0; role < PG_ROLE_COUNT; role++) {
            pg_theme_palette_entry(id, (PgRole)role, rgb);
            CHECK(rgb[0] != 0 || rgb[1] != 0 || rgb[2] != 0);
        }
        for (a = 0; a < PG_GRAPH_HUES; a++) {
            pg_theme_palette_entry(id,
                                   (PgRole)(PG_ROLE_LANE_0 + a), lanes[a]);
            for (b = 0; b < a; b++) {
                CHECK(memcmp(lanes[a], lanes[b], sizeof(lanes[a])) != 0);
            }
        }
        pg_theme_palette_entry(id, PG_ROLE_SELECT_BG, sel_bg);
        pg_theme_palette_entry(id, PG_ROLE_SELECT_FG, sel_fg);
        if (pg_theme_is_light((PgThemeId)id)) {
            CHECK(theme_luminance(sel_fg) < theme_luminance(sel_bg));
        } else {
            CHECK(theme_luminance(sel_fg) > theme_luminance(sel_bg));
        }
    }
}

static void test_theme_quantize(void)
{
    CHECK(pg_theme_quantize_256(1000, 0, 0) == 196);
    CHECK(pg_theme_quantize_256(0, 0, 0) == 16);
    CHECK(pg_theme_quantize_256(0, 1000, 0) == 46);
    CHECK(pg_theme_quantize_256(0, 0, 1000) == 21);
    CHECK(pg_theme_quantize_256(1000, 1000, 1000) == 231);

    CHECK(pg_theme_quantize_16(1000, 0, 0) == 9);
    CHECK(pg_theme_quantize_16(0, 0, 0) == 0);
    CHECK(pg_theme_quantize_16(0, 1000, 0) == 10);
    CHECK(pg_theme_quantize_16(0, 0, 1000) == 12);
    CHECK(pg_theme_quantize_16(1000, 1000, 1000) == 15);
}

int main(void)
{
    setlocale(LC_ALL, "");
    /* Pin the timezone so local-date expectations are deterministic. */
    setenv("TZ", "UTC0", 1);
    tzset();
    test_parse_plain();
    test_parse_malformed();
    test_parse_graph();
    test_log_graph();
    test_matches();
    test_relative_time();
    test_text();
    test_options_and_argv();
    test_options_rejected();
    test_status_parse();
    test_status_malformed();
    test_status_large_and_argv();
    test_diff_name_status();
    test_diff_file_tree();
    test_diff_layout();
    test_diff_layout_cache();
    test_inline_changes();
    test_diff_patch_parse();
    test_diff_options_and_argv();
    test_highlight();
    test_commit_info_parse();
    test_process_write_stdin_and_clipboard();
    test_diff_worker();
    test_git_process();
    test_watch_classify();
    test_watch_mapping();
    test_watch_coalescer();
    test_watch_pruning_decisions();
    test_watch_open_cleanup();
    test_input_parser();
    test_config_path();
    test_config_parser();
    test_config_loader();
    test_config_explicit_loader();
    test_config_precedence();
    test_config_option_parsing();
    test_theme_names();
    test_theme_resolve();
    test_theme_config_parser();
    test_theme_cli_options();
    test_theme_palettes();
    test_theme_quantize();

    if (failures != 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("all %d checks passed\n", checks);
    return 0;
}
