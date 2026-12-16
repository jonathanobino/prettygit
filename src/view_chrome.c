#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "draw.h"
#include "text_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *const help_lines_log[] = {
    "PrettyGit 0.5.0 - log view",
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
    "  d                       Toggle day grouping (local-date headers)",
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
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Default: all refs, newest first, graph off.",
    "  A revision restricts the scope; --all unions all refs.",
    "  Loads 500 commits at a time; keeps at most 4 pages (2000 commits).",
    "  Further history loads on demand unless -n limits it.",
    "  Search covers loaded metadata only (subject, author, hash, refs).",
    "  Graph connectors at a page boundary are drawn for that page.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_status[] = {
    "PrettyGit 0.5.0 - status view",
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
    "  ?                       This help",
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
    "PrettyGit 0.5.0 - diff view",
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
    "  Enter / o               Toggle group (header) / focus diff (file)",
    "",
    "Common",
    "  H / h                   Toggle syntax highlighting",
    "  r                       Refresh from local Git state (no fetch)",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match (or hunk in diff)",
    "  Esc                     Cancel search / clear query",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Only the selected file's patch is loaded (on demand, cancellable).",
    "  Patches are capped at 16 MiB; binary files show metadata only.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_inspector[] = {
    "PrettyGit 0.5.0 - commit inspector",
    "",
    "Header",
    "  Click the hash          Copy the full hash to the clipboard",
    "  y                       Copy the full hash to the clipboard",
    "  m                       Toggle the full commit message",
    "  Esc                     Back to the previous view",
    "",
    "Diff (same keys as the diff view)",
    "  Tab / Shift-Tab         Toggle focus: file list / diff",
    "  t                       Show or hide the file list",
    "  s                       Toggle unified / side-by-side",
    "  + / -                   Widen / narrow the file list",
    "  H / h                   Toggle syntax highlighting",
    "  Left / Right            Scroll long lines horizontally",
    "  PgUp / PgDn, [ / ]      Previous / next hunk",
    "  j / k, b / Space        Scroll the focused pane",
    "  r                       Refresh files and patch from Git",
    "",
    "Common",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Merges diff against the first parent; root commits against the",
    "empty tree (via Git's own root handling).",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

void draw_footer(App *app)
{
    int y;
    attr_t attr;

    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    y = LINES - 1;
    if (app->status_message && app->status_is_error) {
        attr = app->theme.colors_ready ? pair_attr(&app->theme, PG_PAIR_ERROR)
                                 : (attr_t)A_REVERSE;
    } else {
        attr = app->theme.diff_light_theme
                   ? muted_light_attr(&app->theme)
                   : A_DIM;
    }
    fill_line(y, COLS, attr);
    if (app->search_editing) {
        const char *scope = (app->view == PG_VIEW_DIFF ||
                             app->view == PG_VIEW_INSPECTOR)
                                ? "loaded diff"
                            : app->view == PG_VIEW_STATUS
                                  ? "loaded status entries"
                                  : "loaded metadata";
        char *prompt = dup_printf("/%s (%s)  Esc cancel", app->edit_buffer,
                                  scope);
        draw_segment(y, 0, COLS, prompt, attr);
        free(prompt);
    } else if (app->help_mode) {
        draw_segment(y, 0, COLS, "Help - j/k scroll - Esc back - q quit",
                     attr);
    } else if (app->status_message) {
        if (app->status_is_error) {
            draw_segment(y, 0, COLS, app->status_message, attr);
        } else {
            /* Transient info stays visible without hiding the
             * persistent help/quit hints. */
            int x = draw_segment(y, 0, COLS, app->status_message, attr);

            if (x < COLS) {
                draw_segment(y, x, COLS - x, " · ? help · q quit", attr);
            }
        }
    } else if (app->confirmed_query) {
        char *footer;
        if (app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR) {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded diff - n/N - Esc clear - "
                "? help - q",
                app->confirmed_query, app->diff_match_count);
        } else if (app->view == PG_VIEW_STATUS) {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded status - n/N - Esc clear - "
                "? help - q",
                app->confirmed_query, app->status_match_count);
        } else {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded - n/N - Esc clear - ? help - q",
                app->confirmed_query, app->match_count);
        }
        draw_segment(y, 0, COLS, footer, attr);
        free(footer);
    } else if (app->view == PG_VIEW_STATUS) {
        draw_segment(y, 0, COLS,
                     "j/k navigate - PgUp/PgDn page - / search - Enter "
                     "group - r refresh - ? help - q quit",
                     attr);
    } else if (app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR) {
        int sidebar_w;
        int diff_x;
        int diff_w;
        int tree_visible;
        int sbs;
        int focus_x;
        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
        focus_x = draw_segment(
            y, 0, COLS,
            app->view == PG_VIEW_INSPECTOR && app->message_mode
                ? "[Message] "
                : tree_visible && app->diff_focus_file ? "[Files] "
                                                       : "[Diff] ",
            (attr_t)A_BOLD);
        if (focus_x < COLS) {
            const char *hints =
                app->view == PG_VIEW_INSPECTOR && app->message_mode
                    ? "m diff - j/k scroll message - PgUp/PgDn page - "
                      "y copy hash - Esc back - ? help - q quit"
                    : app->view == PG_VIEW_INSPECTOR
                          ? "m message - y copy hash - Esc back - "
                            "Tab pane - j/k move - PgDn hunk - s layout - "
                            "t tree - H highlight - r refresh - ? help - "
                            "q quit"
                          : "Tab pane - j/k move - PgDn hunk - s layout - "
                            "t tree - H highlight - r refresh - ? help - "
                            "q quit";

            draw_segment(y, focus_x, COLS - focus_x, hints, attr);
        }
    } else if (app->options.graph) {
        draw_segment(y, 0, COLS,
                     "graph on - j/k navigate - PgUp/PgDn page - / search "
                     "- m message - g graph - r refresh - ? help - q quit",
                     attr);
    } else {
        draw_segment(y, 0, COLS,
                     "j/k navigate - PgUp/PgDn page - / search - m message - "
                     "g graph - r refresh - ? help - q quit",
                     attr);
    }
}

void draw_empty(App *app)
{
    int visible = content_height();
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
    draw_segment(0, 0, COLS, "No commits found", A_BOLD);
    if (visible > 1) {
        draw_segment(1, 0, COLS, detail, (attr_t)A_DIM);
    }
    if (visible > 2) {
        draw_segment(2, 0, COLS, "Press r to refresh, or q to quit.",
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
