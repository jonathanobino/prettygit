#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "event_input.h"
#include "git_process.h"
#include "log_model.h"
#include "log_query.h"
#include "text_util.h"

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

/* Build one framed record: RS f1 US f2 US ... US f6 (no trailing newline). */
static void record(char *buffer, size_t size, const char *graph_prefix,
                   const char *full, const char *short_hash,
                   const char *author, const char *timestamp,
                   const char *decorations, const char *subject)
{
    snprintf(buffer, size, "%s\036%s\037%s\037%s\037%s\037%s\037%s",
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
             "feat(core): add thing\n"
             "\036"
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\037"
             "bbbbbbb\037"
             "\037"
             "1699990000\037"
             "\037"
             "fix: empty author & decorations\n");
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
        /* too many fields */
        "\036" "a\037" "b\037" "c\0371\037\037s\037extra\n",
        /* non-numeric timestamp */
        "\036" "aaaa\037" "aaaa\037Author\03712x\037\037subject\n",
        /* empty timestamp */
        "\036" "aaaa\037" "aaaa\037Author\037\037\037subject\n",
        /* empty full hash */
        "\036\037" "aaaa\037Author\0371\037\037subject\n",
        /* blank line in plain mode */
        "\n",
        /* graph prefix without --graph */
        "* \036" "aaaa\037" "aaaa\037Author\0371\037\037subject\n",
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
                              "old\n",
                              strlen("\036" "aaaa\037" "aaaa\037A\037-3600"
                                     "\037\037" "old\n"),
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
             "Alex\037" "1700000300\037HEAD -> main\037merge feature\n"
             "|\\\n"
             "| * \036"
             "ffffffffffffffffffffffffffffffffffffffff\037"
             "fffffff\037"
             "Alex\037" "1700000200\037feature\037" "feature work\n"
             "* | \036"
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\037"
             "bbbbbbb\037"
             "Alex\037" "1700000100\037\037main work\n"
             "|/  \n"
             "   \n"
             "* \036"
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\037"
             "aaaaaaa\037"
             "Alex\037" "1700000000\037\037" "first\n");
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

    /* Local ISO dates (TZ pinned to UTC in main). */
    pg_format_local_date(1700000000LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "2023-11-14");
    pg_format_local_date(-3600LL, buffer_ok, sizeof(buffer_ok));
    CHECK_STREQ(buffer_ok, "1969-12-31");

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
            "--format=%x1e%H%x1f%h%x1f%an%x1f%ct%x1f%D%x1f%s",
            "--color=never", "--no-ext-diff", "--no-textconv",
            "--encoding=UTF-8", "--graph", "--max-count=100", "--all",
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

static void test_git_process(void)
{
    PgGitResult result;
    int status;
    char *version_argv[] = {"git", "--version", NULL};
    char *missing_argv[] = {"prettygit-nonexistent-program-xyz", NULL};
    char *yes_argv[] = {"yes", NULL};
    char *bad_git_argv[] = {"git", "--no-pager", "log", "--definitely-bogus",
                            NULL};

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

int main(void)
{
    /* Pin the timezone so local-date expectations are deterministic. */
    setenv("TZ", "UTC0", 1);
    tzset();
    test_parse_plain();
    test_parse_malformed();
    test_parse_graph();
    test_matches();
    test_relative_time();
    test_text();
    test_options_and_argv();
    test_options_rejected();
    test_git_process();
    test_input_parser();

    if (failures != 0) {
        fprintf(stderr, "%d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("all %d checks passed\n", checks);
    return 0;
}
