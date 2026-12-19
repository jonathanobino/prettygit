#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "draw.h"
#include "log_graph.h"
#include "text_util.h"
#include "version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *const help_lines_log[] = {
    "PrettyGit " PRETTYGIT_VERSION " - log view",
    "",
    "Navigation",
    "  j / k, Up / Down        Next / previous commit",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last commit",
    "  Mouse wheel             Scroll (click selects a commit)",
    "  Tab / Shift-Tab         Pane focus (single pane in this view)",
    "",
    "Log",
    "  g                       Toggle graph",
    "  d                       Toggle day grouping (on by default)",
    "  r                       Refresh from local Git state (no fetch)",
    "  Enter                   Commit inspector",
    "  m                       Full commit message (inspector)",
    "",
    "Search (loaded commits only)",
    "  /                       Start search of loaded metadata",
    "  Enter                   Confirm search",
    "  n / N                   Next / previous match",
    "  Esc                     Cancel search / clear query",
    "",
    "Views",
    "  1                       Log",
    "  2                       Status",
    "  3                       Diff",
    "",
    "  ?                       Toggle help (Esc closes it)",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Default: all refs, newest first, graph off, day grouping on.",
    "  --group-by-day / --no-group-by-day set the startup grouping.",
    "  A revision restricts the scope; --all unions all refs.",
    "  Loads 500 commits at a time; keeps at most 4 pages (2000 commits).",
    "  Further history loads on demand unless -n limits it.",
    "  Search covers loaded metadata only (subject, author, hash, refs).",
    "  Graph connectors at a page boundary are drawn for that page.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_status[] = {
    "PrettyGit " PRETTYGIT_VERSION " - status view",
    "",
    "Navigation",
    "  j / k, Up / Down        Next / previous row",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last row",
    "  Mouse wheel             Scroll (click selects a row)",
    "  Tab / Shift-Tab         Pane focus (single pane in this view)",
    "",
    "Groups and files",
    "  Enter on a group header Collapse / expand the group",
    "  Enter on a file         Open its diff (untracked: preview)",
    "  r                       Refresh (read-only: never stages,",
    "                            writes the index, or fetches)",
    "",
    "Search (loaded status entries only)",
    "  /                       Start search of loaded paths",
    "  Enter                   Confirm search",
    "  n / N                   Next / previous match",
    "  Esc                     Cancel search / clear query",
    "",
    "Views",
    "  1                       Log",
    "  2                       Status",
    "  3                       Diff",
    "",
    "  ?                       Toggle help (Esc closes it)",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Branch, upstream and ahead/behind counts are shown when available.",
    "  A file can appear under both Staged and Unstaged changes.",
    "  Ignored files are excluded. Search covers loaded paths only.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_diff[] = {
    "PrettyGit " PRETTYGIT_VERSION " - diff view",
    "",
    "Panes",
    "  Tab / Shift-Tab         Toggle focus: file list / diff",
    "  t                       Show or hide the file list",
    "  + / -                   Widen / narrow the file list",
    "  s                       Toggle unified / side-by-side",
    "  Mouse click             Select a file, toggle a group, or focus",
    "  Mouse wheel             Scroll the pane under the pointer",
    "",
    "Diff pane",
    "  j / k, Up / Down        Scroll one line",
    "  PgUp / PgDn             Previous / next hunk",
    "  [ / ]                   Previous / next hunk",
    "  Home / End, G           First file top / last file bottom",
    "  Left / Right            Scroll long lines horizontally",
    "  Scroll past either end  Move to the adjacent file",
    "  b / Space               Page up / down",
    "",
    "File list",
    "  j / k, Up / Down        Previous / next row (header or file)",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last file",
    "  Enter                   Toggle group (header) / focus diff (file)",
    "  o                       Toggle the current directory in the file list",
    "",
    "Common",
    "  H / h                   Toggle syntax highlighting",
    "  r                       Refresh from local Git state (no fetch)",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match (or hunk in diff)",
    "  Esc                     Cancel search / clear query",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       Toggle help (Esc closes it)",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Only the selected file's patch is loaded (on demand, cancellable).",
    "  Patches are capped at 16 MiB; binary files show metadata only.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_inspector[] = {
    "PrettyGit " PRETTYGIT_VERSION " - commit inspector",
    "",
    "Header",
    "  Click the hash          Copy the full hash to the clipboard",
    "  y                       Copy the full hash to the clipboard",
    "  m                       Toggle the full commit message",
    "  Esc                     Back to the previous view",
    "",
    "Diff (same keys as the diff view)",
    "  Tab / Shift-Tab         Toggle focus: file list / diff",
    "  o                       Toggle the current directory in the file list",
    "  t                       Show or hide the file list",
    "  s                       Toggle unified / side-by-side",
    "  + / -                   Widen / narrow the file list",
    "  H / h                   Toggle syntax highlighting",
    "  Left / Right            Scroll long lines horizontally",
    "  PgUp / PgDn             Page files or jump between diff hunks",
    "  [ / ]                   Previous / next hunk in the diff pane",
    "  j / k, b / Space        Scroll the focused pane",
    "  r                       Refresh files and patch from Git",
    "",
    "Common",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       Toggle help (Esc closes it)",
    "  q                       Quit",
    "",
    "Merges diff against the first parent; root commits against the",
    "empty tree (via Git's own root handling).",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

typedef struct {
    const char *key;
    const char *action;
} FooterHint;

static int draw_hints(int y, int x, const FooterHint *hints, attr_t key_attr,
                      attr_t description)
{
    for (; hints->key; hints++) {
        /* Only static ASCII labels here. Leave out incomplete shortcuts. */
        int start = x ? x + 2 : 0;
        int width = (int)(strlen(hints->key) + 1 + strlen(hints->action));

        if (start + width > COLS) {
            continue;
        }
        x = draw_segment(y, start, COLS - start, hints->key, key_attr);
        x = draw_segment(y, x + 1, COLS - x - 1, hints->action, description);
    }
    return x;
}

void draw_footer(App *app)
{
    static const FooterHint common[] = {
        {"?", "help"}, {"q", "quit"}, {NULL, NULL}
    };
    static const FooterHint help[] = {
        {"j/k", "scroll"}, {"Esc", "back"}, {"q", "quit"}, {NULL, NULL}
    };
    static const FooterHint search[] = {
        {"n/N", "match"}, {"Esc", "clear"}, {NULL, NULL}
    };
    static const FooterHint navigate[] = {
        {"j/k", "move"}, {"/", "search"}, {"PgUp/PgDn", "page"},
        {NULL, NULL}
    };
    static const FooterHint log[] = {
        {"m", "message"}, {"g", "graph"}, {"d", "days"}, {NULL, NULL}
    };
    static const FooterHint inspector[] = {
        {"m", "message"}, {"y", "copy hash"}, {"Esc", "back"}, {NULL, NULL}
    };
    static const FooterHint message[] = {
        {"m", "diff"}, {"j/k", "scroll message"}, {"PgUp/PgDn", "page"},
        {"y", "copy hash"}, {"Esc", "back"}, {NULL, NULL}
    };
    int y = LINES - 1;
    int x = 0;
    attr_t key = A_BOLD;
    attr_t attr = app->theme.diff_light_theme ? muted_light_attr(&app->theme)
                                              : A_DIM;

    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    if (app->theme.selection_custom) {
        key |= pair_attr(&app->theme, PG_PAIR_HASH);
    }
    fill_line(y, COLS, attr);
    if (app->search_editing) {
        const char *scope = (app->view == PG_VIEW_DIFF ||
                             app->view == PG_VIEW_INSPECTOR)
                                ? "loaded diff"
                            : app->view == PG_VIEW_STATUS
                                  ? "loaded status entries"
                                  : "loaded metadata";
        char *prompt = dup_printf("/%s (%s)", app->edit_buffer, scope);
        x = draw_segment(y, 0, COLS, prompt, A_NORMAL);
        free(prompt);
        draw_hints(y, x, (FooterHint[]){{"Esc", "cancel"}, {NULL, NULL}},
                   key, attr);
        return;
    }
    if (app->help_mode) {
        x = draw_segment(y, 0, COLS, "Help", A_BOLD);
        draw_hints(y, x, help, key, attr);
        return;
    }
    if (app->status_message) {
        if (app->status_is_error) {
            attr = app->theme.colors_ready ? pair_attr(&app->theme, PG_PAIR_ERROR)
                                           : (attr_t)A_REVERSE;
            fill_line(y, COLS, attr);
            draw_segment(y, 0, COLS, app->status_message, attr);
            return;
        }
        x = draw_segment(y, 0, COLS, app->status_message, A_NORMAL);
    } else if (app->confirmed_query) {
        int diff = app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR;
        int status = app->view == PG_VIEW_STATUS;
        char *footer = dup_printf("Search \"%s\": %zu in loaded%s",
                                  app->confirmed_query,
                                  diff ? app->diff_match_count
                                  : status ? app->status_match_count
                                           : app->match_count,
                                  diff ? " diff" : status ? " status" : "");
        x = draw_segment(y, 0, COLS, footer, A_NORMAL);
        free(footer);
        x = draw_hints(y, x, search, key, attr);
    } else if (app->view == PG_VIEW_INSPECTOR && app->message_mode) {
        x = draw_segment(y, 0, COLS, "[Message]", A_BOLD);
        x = draw_hints(y, x, message, key, attr);
    } else if (app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR) {
        int sidebar_w, diff_x, diff_w, tree_visible, sbs;
        int files;

        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
        files = tree_visible && app->diff_focus_file;
        x = draw_segment(y, 0, COLS, files ? "[Files]" : "[Diff]", A_BOLD);
        if (app->view == PG_VIEW_INSPECTOR) {
            x = draw_hints(y, x, inspector, key, attr);
        }
        const FooterHint diff[] = {
            {"Tab", "pane"}, {"j/k", "move"}, {"PgDn", files ? "page" : "hunk"},
            {"s", "layout"}, {"t", "tree"}, {"H", "highlight"}, {NULL, NULL}
        };
        x = draw_hints(y, x, diff, key, attr);
    } else {
        if (app->view == PG_VIEW_LOG && app->options.graph) {
            x = draw_segment(y, 0, COLS, "graph on", attr);
        }
        x = draw_hints(y, x, navigate, key, attr);
        if (app->view == PG_VIEW_STATUS) {
            const FooterHint status[] = {{"Enter", "open/toggle"}, {NULL, NULL}};
            x = draw_hints(y, x, status, key, attr);
        } else {
            x = draw_hints(y, x, log, key, attr);
        }
    }
    x = draw_hints(y, x, common, key, attr);
    if (!app->status_message && !app->confirmed_query &&
        !(app->view == PG_VIEW_INSPECTOR && app->message_mode)) {
        draw_hints(y, x, (FooterHint[]){{"r", "refresh"}, {NULL, NULL}},
                   key, attr);
    }
}

/* One-line toast anchored one row above the footer, right-aligned.
 * Rounded borders in UTF-8 locales; a reverse-video pill elsewhere. */
void draw_toast(const App *app)
{
    static const char check_mark[] = "\xE2\x9C\x93"; /* U+2713 ✓ */
    static const char top_left[] = "\xE2\x95\xAD";   /* ╭ */
    static const char top_right[] = "\xE2\x95\xAE";  /* ╮ */
    static const char bottom_left[] = "\xE2\x95\xB0"; /* ╰ */
    static const char bottom_right[] = "\xE2\x95\xAF"; /* ╯ */
    static const char hbar[] = "\xE2\x94\x80";       /* ─ */
    static const char vbar[] = "\xE2\x94\x82";       /* │ */
    const int unicode = pg_graph_unicode_supported();
    char *inner;
    char *border_line;
    size_t inner_width;
    size_t bar_count;
    int box_width;
    int x;
    int top = LINES - 4;
    int middle = LINES - 3;
    int bottom = LINES - 2;
    attr_t border = A_DIM;
    attr_t text_attr = A_BOLD;

    if (!app->toast_message || LINES < 5) {
        return;
    }
    inner = unicode ? dup_printf("%s %s", check_mark, app->toast_message)
                    : dup_printf("%s", app->toast_message);
    if (!inner) {
        return;
    }
    inner_width = pg_text_width(inner);
    box_width = (int)inner_width + 4; /* side borders plus one space each */
    x = COLS - box_width - 1;
    if (x < 0) {
        free(inner);
        return;
    }
    if (app->theme.colors_ready) {
        text_attr |= pair_attr(&app->theme, PG_PAIR_ADD);
    }
    if (!unicode) {
        /* Non-UTF-8 terminals: one reverse-video pill, no box glyphs. */
        fill_span(bottom, x, box_width, text_attr | A_REVERSE);
        draw_segment(bottom, x + 1, box_width - 2, inner, text_attr);
        free(inner);
        return;
    }
    bar_count = (size_t)(box_width - 2);
    border_line = malloc(strlen(top_left) + strlen(top_right) +
                         bar_count * strlen(hbar) + 1);
    if (!border_line) {
        free(inner);
        return;
    }
    strcpy(border_line, top_left);
    for (size_t i = 0; i < bar_count; i++) {
        strcat(border_line, hbar);
    }
    strcat(border_line, top_right);
    draw_segment(top, x, COLS - x, border_line, border);
    border_line[0] = '\0';
    strcat(border_line, bottom_left);
    for (size_t i = 0; i < bar_count; i++) {
        strcat(border_line, hbar);
    }
    strcat(border_line, bottom_right);
    draw_segment(bottom, x, COLS - x, border_line, border);
    free(border_line);
    draw_segment(middle, x, COLS - x, vbar, border);
    draw_segment(middle, x + box_width - 1, COLS - x - box_width + 1, vbar,
                 border);
    draw_segment(middle, x + 1, box_width - 2, inner, text_attr);
    free(inner);
}

void draw_empty(App *app)
{
    int visible = log_height();
    int y = branch_rows();
    const char *detail;

    if (visible <= 0) {
        return;
    }
    if (app->empty_repository) {
        detail = "This repository has no commits yet (unborn HEAD).";
    } else if (app->options.max_count == 0) {
        detail = "No commits were requested (-n 0).";
    } else {
        detail = "No commits match the current revision or pathspec.";
    }
    draw_segment(y, 0, COLS, "No commits found", A_BOLD);
    if (visible > 1) {
        draw_segment(y + 1, 0, COLS, detail, (attr_t)A_DIM);
    }
    if (visible > 2) {
        draw_segment(y + 2, 0, COLS, "Press r to refresh, or q to quit.",
                     (attr_t)A_DIM);
    }
}

size_t help_line_count(const App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        return sizeof(help_lines_status) / sizeof(help_lines_status[0]);
    }
    if (app->view == PG_VIEW_DIFF) {
        return sizeof(help_lines_diff) / sizeof(help_lines_diff[0]);
    }
    if (app->view == PG_VIEW_INSPECTOR) {
        return sizeof(help_lines_inspector) /
               sizeof(help_lines_inspector[0]);
    }
    return sizeof(help_lines_log) / sizeof(help_lines_log[0]);
}

void draw_help(App *app)
{
    int visible = content_height();
    long long maximum;
    const char *const *lines = app->view == PG_VIEW_STATUS
                                   ? help_lines_status
                                   : app->view == PG_VIEW_DIFF
                                         ? help_lines_diff
                                         : app->view == PG_VIEW_INSPECTOR
                                               ? help_lines_inspector
                                               : help_lines_log;
    size_t count = help_line_count(app);
    long long index;
    int right = COLS;

    maximum = (long long)count - visible;
    if (maximum < 0) {
        maximum = 0;
    }
    if (app->help_scroll > maximum) {
        app->help_scroll = maximum;
    }
    if (app->help_scroll < 0) {
        app->help_scroll = 0;
    }
    if (COLS > 1 &&
        scrollbar_metrics((long long)count, visible, app->help_scroll,
                          NULL, NULL)) {
        right = COLS - 1;
    }
    for (index = 0; index < visible; index++) {
        long long line_index = app->help_scroll + index;
        attr_t attr = 0;
        if (line_index >= (long long)count) {
            break;
        }
        if (line_index == 0 ||
            (lines[line_index][0] != '\0' &&
             lines[line_index][0] != ' ')) {
            /* Title and section headings (unindented lines) are bold;
             * indented key/scope lines stay plain. */
            attr = (attr_t)A_BOLD;
        }
        draw_segment((int)index, 0, right, lines[line_index], attr);
    }
    draw_scrollbar_at(right, 0, visible, (long long)count, visible,
                      app->help_scroll);
}
