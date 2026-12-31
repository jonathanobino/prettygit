#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Palette table: one entry per theme and semantic role (RGB 0..1000)  */
/* ------------------------------------------------------------------ */

#define RGB(r, g, b) { (r), (g), (b) }

static const short PG_PALETTES[PG_THEME_COUNT][PG_ROLE_COUNT][3] = {
    [PG_THEME_SYSTEM_LIGHT] = {
        [PG_ROLE_FG_PLAIN] = RGB(160, 160, 160),
        [PG_ROLE_FG_KEYWORD] = RGB(670, 0, 670),
        [PG_ROLE_FG_STRING] = RGB(590, 450, 0),
        [PG_ROLE_FG_NUMBER] = RGB(0, 510, 510),
        [PG_ROLE_FG_TYPE] = RGB(0, 275, 705),
        [PG_ROLE_ADD_BG] = RGB(865, 945, 885),
        [PG_ROLE_DEL_BG] = RGB(990, 890, 910),
        [PG_ROLE_INLINE_ADD_BG] = RGB(650, 880, 720),
        [PG_ROLE_INLINE_DEL_BG] = RGB(985, 745, 775),
        [PG_ROLE_HASH_FG] = RGB(0, 412, 627),
        [PG_ROLE_SELECT_BG] = RGB(840, 867, 961),
        [PG_ROLE_SELECT_FG] = RGB(78, 94, 149),
        [PG_ROLE_SELECT_META] = RGB(275, 314, 431),
        [PG_ROLE_GRAPH_LOG] = RGB(353, 392, 549),
        [PG_ROLE_HUNK_BG] = RGB(885, 910, 960),
        [PG_ROLE_MISSING_BG] = RGB(955, 960, 975),
        [PG_ROLE_INSERT_FG] = RGB(45, 395, 195),
        [PG_ROLE_REMOVE_FG] = RGB(685, 130, 245),
        [PG_ROLE_LANE_0] = RGB(740, 160, 200),
        [PG_ROLE_LANE_1] = RGB(160, 560, 300),
        [PG_ROLE_LANE_2] = RGB(800, 620, 120),
        [PG_ROLE_LANE_3] = RGB(220, 420, 780),
        [PG_ROLE_LANE_4] = RGB(700, 300, 720),
    },
    [PG_THEME_SYSTEM_DARK] = {
        [PG_ROLE_FG_PLAIN] = RGB(950, 950, 950),
        [PG_ROLE_FG_KEYWORD] = RGB(1000, 550, 1000),
        [PG_ROLE_FG_STRING] = RGB(1000, 1000, 550),
        [PG_ROLE_FG_NUMBER] = RGB(950, 950, 950),
        [PG_ROLE_FG_TYPE] = RGB(550, 780, 1000),
        [PG_ROLE_ADD_BG] = RGB(126, 220, 177),
        [PG_ROLE_DEL_BG] = RGB(251, 146, 181),
        [PG_ROLE_INLINE_ADD_BG] = RGB(170, 350, 245),
        [PG_ROLE_INLINE_DEL_BG] = RGB(415, 185, 225),
        [PG_ROLE_HASH_FG] = RGB(490, 827, 988),
        [PG_ROLE_SELECT_BG] = RGB(169, 200, 302),
        [PG_ROLE_SELECT_FG] = RGB(1000, 1000, 1000),
        [PG_ROLE_SELECT_META] = RGB(765, 812, 937),
        [PG_ROLE_GRAPH_LOG] = RGB(357, 420, 549),
        [PG_ROLE_HUNK_BG] = RGB(145, 165, 240),
        [PG_ROLE_MISSING_BG] = RGB(85, 88, 125),
        [PG_ROLE_INSERT_FG] = RGB(620, 808, 416),
        [PG_ROLE_REMOVE_FG] = RGB(969, 463, 557),
        [PG_ROLE_LANE_0] = RGB(960, 340, 340),
        [PG_ROLE_LANE_1] = RGB(430, 800, 480),
        [PG_ROLE_LANE_2] = RGB(930, 780, 420),
        [PG_ROLE_LANE_3] = RGB(480, 690, 1000),
        [PG_ROLE_LANE_4] = RGB(890, 530, 980),
    },
    /* Catppuccin Latte (official tokens) with derived tinted surfaces. */
    [PG_THEME_CATPPUCCIN_LATTE] = {
        [PG_ROLE_FG_PLAIN] = RGB(298, 310, 412),
        [PG_ROLE_FG_KEYWORD] = RGB(533, 224, 937),
        [PG_ROLE_FG_STRING] = RGB(251, 627, 169),
        [PG_ROLE_FG_NUMBER] = RGB(996, 392, 43),
        [PG_ROLE_FG_TYPE] = RGB(118, 400, 961),
        [PG_ROLE_ADD_BG] = RGB(855, 907, 866),
        [PG_ROLE_DEL_BG] = RGB(923, 839, 873),
        [PG_ROLE_INLINE_ADD_BG] = RGB(766, 866, 763),
        [PG_ROLE_INLINE_DEL_BG] = RGB(909, 724, 777),
        [PG_ROLE_HASH_FG] = RGB(16, 647, 898),
        [PG_ROLE_SELECT_BG] = RGB(800, 816, 855),
        [PG_ROLE_SELECT_FG] = RGB(298, 310, 412),
        [PG_ROLE_SELECT_META] = RGB(549, 561, 631),
        [PG_ROLE_GRAPH_LOG] = RGB(549, 561, 631),
        [PG_ROLE_HUNK_BG] = RGB(839, 880, 961),
        [PG_ROLE_MISSING_BG] = RGB(890, 899, 921),
        [PG_ROLE_INSERT_FG] = RGB(251, 627, 169),
        [PG_ROLE_REMOVE_FG] = RGB(824, 59, 224),
        [PG_ROLE_LANE_0] = RGB(824, 59, 224),
        [PG_ROLE_LANE_1] = RGB(251, 627, 169),
        [PG_ROLE_LANE_2] = RGB(875, 557, 114),
        [PG_ROLE_LANE_3] = RGB(118, 400, 961),
        [PG_ROLE_LANE_4] = RGB(918, 463, 796),
    },
    /* Catppuccin Mocha (official tokens) with derived tinted surfaces. */
    [PG_THEME_CATPPUCCIN_MOCHA] = {
        [PG_ROLE_FG_PLAIN] = RGB(804, 839, 957),
        [PG_ROLE_FG_KEYWORD] = RGB(796, 651, 969),
        [PG_ROLE_FG_STRING] = RGB(651, 890, 631),
        [PG_ROLE_FG_NUMBER] = RGB(980, 702, 529),
        [PG_ROLE_FG_TYPE] = RGB(537, 706, 980),
        [PG_ROLE_ADD_BG] = RGB(182, 211, 234),
        [PG_ROLE_DEL_BG] = RGB(218, 169, 237),
        [PG_ROLE_INLINE_ADD_BG] = RGB(251, 311, 293),
        [PG_ROLE_INLINE_DEL_BG] = RGB(327, 225, 300),
        [PG_ROLE_HASH_FG] = RGB(537, 863, 922),
        [PG_ROLE_SELECT_BG] = RGB(192, 196, 267),
        [PG_ROLE_SELECT_FG] = RGB(804, 839, 957),
        [PG_ROLE_SELECT_META] = RGB(498, 518, 612),
        [PG_ROLE_GRAPH_LOG] = RGB(498, 518, 612),
        [PG_ROLE_HUNK_BG] = RGB(168, 189, 276),
        [PG_ROLE_MISSING_BG] = RGB(164, 166, 232),
        [PG_ROLE_INSERT_FG] = RGB(651, 890, 631),
        [PG_ROLE_REMOVE_FG] = RGB(953, 545, 659),
        [PG_ROLE_LANE_0] = RGB(953, 545, 659),
        [PG_ROLE_LANE_1] = RGB(651, 890, 631),
        [PG_ROLE_LANE_2] = RGB(976, 886, 686),
        [PG_ROLE_LANE_3] = RGB(537, 706, 980),
        [PG_ROLE_LANE_4] = RGB(961, 761, 906),
    },
    /* Solarized Light (official palette, base3 background) with derived
     * tinted surfaces. */
    [PG_THEME_SOLARIZED_LIGHT] = {
        [PG_ROLE_FG_PLAIN] = RGB(396, 482, 514),
        [PG_ROLE_FG_KEYWORD] = RGB(424, 443, 769),
        [PG_ROLE_FG_STRING] = RGB(522, 600, 0),
        [PG_ROLE_FG_NUMBER] = RGB(796, 294, 86),
        [PG_ROLE_FG_TYPE] = RGB(165, 631, 596),
        [PG_ROLE_ADD_BG] = RGB(936, 921, 783),
        [PG_ROLE_DEL_BG] = RGB(977, 873, 805),
        [PG_ROLE_INLINE_ADD_BG] = RGB(874, 874, 668),
        [PG_ROLE_INLINE_DEL_BG] = RGB(960, 773, 714),
        [PG_ROLE_HASH_FG] = RGB(149, 545, 824),
        [PG_ROLE_SELECT_BG] = RGB(933, 910, 835),
        [PG_ROLE_SELECT_FG] = RGB(396, 482, 514),
        [PG_ROLE_SELECT_META] = RGB(345, 431, 459),
        [PG_ROLE_GRAPH_LOG] = RGB(345, 431, 459),
        [PG_ROLE_HUNK_BG] = RGB(893, 925, 855),
        [PG_ROLE_MISSING_BG] = RGB(914, 901, 838),
        [PG_ROLE_INSERT_FG] = RGB(522, 600, 0),
        [PG_ROLE_REMOVE_FG] = RGB(863, 196, 184),
        [PG_ROLE_LANE_0] = RGB(863, 196, 184),
        [PG_ROLE_LANE_1] = RGB(522, 600, 0),
        [PG_ROLE_LANE_2] = RGB(710, 537, 0),
        [PG_ROLE_LANE_3] = RGB(149, 545, 824),
        [PG_ROLE_LANE_4] = RGB(827, 212, 510),
    },
    /* Solarized Dark (official palette, base03 background) with derived
     * tinted surfaces. */
    [PG_THEME_SOLARIZED_DARK] = {
        [PG_ROLE_FG_PLAIN] = RGB(514, 580, 588),
        [PG_ROLE_FG_KEYWORD] = RGB(424, 443, 769),
        [PG_ROLE_FG_STRING] = RGB(522, 600, 0),
        [PG_ROLE_FG_NUMBER] = RGB(796, 294, 86),
        [PG_ROLE_FG_TYPE] = RGB(165, 631, 596),
        [PG_ROLE_ADD_BG] = RGB(63, 221, 187),
        [PG_ROLE_DEL_BG] = RGB(104, 172, 209),
        [PG_ROLE_INLINE_ADD_BG] = RGB(130, 277, 159),
        [PG_ROLE_INLINE_DEL_BG] = RGB(216, 176, 205),
        [PG_ROLE_HASH_FG] = RGB(149, 545, 824),
        [PG_ROLE_SELECT_BG] = RGB(27, 212, 259),
        [PG_ROLE_SELECT_FG] = RGB(576, 631, 631),
        [PG_ROLE_SELECT_META] = RGB(345, 431, 459),
        [PG_ROLE_GRAPH_LOG] = RGB(345, 431, 459),
        [PG_ROLE_HUNK_BG] = RGB(20, 224, 258),
        [PG_ROLE_MISSING_BG] = RGB(41, 200, 242),
        [PG_ROLE_INSERT_FG] = RGB(522, 600, 0),
        [PG_ROLE_REMOVE_FG] = RGB(863, 196, 184),
        [PG_ROLE_LANE_0] = RGB(863, 196, 184),
        [PG_ROLE_LANE_1] = RGB(522, 600, 0),
        [PG_ROLE_LANE_2] = RGB(710, 537, 0),
        [PG_ROLE_LANE_3] = RGB(149, 545, 824),
        [PG_ROLE_LANE_4] = RGB(827, 212, 510),
    },
    /* Gruvbox Light (medium contrast, official palette) with derived
     * tinted surfaces. */
    [PG_THEME_GRUVBOX_LIGHT] = {
        [PG_ROLE_FG_PLAIN] = RGB(235, 220, 212),
        [PG_ROLE_FG_KEYWORD] = RGB(27, 400, 471),
        [PG_ROLE_FG_STRING] = RGB(475, 455, 55),
        [PG_ROLE_FG_NUMBER] = RGB(686, 227, 12),
        [PG_ROLE_FG_TYPE] = RGB(259, 482, 345),
        [PG_ROLE_ADD_BG] = RGB(923, 886, 693),
        [PG_ROLE_DEL_BG] = RGB(940, 832, 689),
        [PG_ROLE_INLINE_ADD_BG] = RGB(857, 822, 599),
        [PG_ROLE_INLINE_DEL_BG] = RGB(892, 709, 591),
        [PG_ROLE_HASH_FG] = RGB(27, 400, 471),
        [PG_ROLE_SELECT_BG] = RGB(835, 769, 631),
        [PG_ROLE_SELECT_FG] = RGB(235, 220, 212),
        [PG_ROLE_SELECT_META] = RGB(573, 514, 455),
        [PG_ROLE_GRAPH_LOG] = RGB(573, 514, 455),
        [PG_ROLE_HUNK_BG] = RGB(897, 889, 728),
        [PG_ROLE_MISSING_BG] = RGB(935, 893, 741),
        [PG_ROLE_INSERT_FG] = RGB(475, 455, 55),
        [PG_ROLE_REMOVE_FG] = RGB(616, 0, 24),
        [PG_ROLE_LANE_0] = RGB(616, 0, 24),
        [PG_ROLE_LANE_1] = RGB(475, 455, 55),
        [PG_ROLE_LANE_2] = RGB(710, 463, 78),
        [PG_ROLE_LANE_3] = RGB(27, 400, 471),
        [PG_ROLE_LANE_4] = RGB(561, 247, 443),
    },
    /* Gruvbox Dark (medium contrast, official palette) with derived
     * tinted surfaces. */
    [PG_THEME_GRUVBOX_DARK] = {
        [PG_ROLE_FG_PLAIN] = RGB(922, 859, 698),
        [PG_ROLE_FG_KEYWORD] = RGB(514, 647, 596),
        [PG_ROLE_FG_STRING] = RGB(722, 733, 149),
        [PG_ROLE_FG_NUMBER] = RGB(996, 502, 98),
        [PG_ROLE_FG_TYPE] = RGB(557, 753, 486),
        [PG_ROLE_ADD_BG] = RGB(225, 226, 156),
        [PG_ROLE_DEL_BG] = RGB(256, 172, 163),
        [PG_ROLE_INLINE_ADD_BG] = RGB(298, 301, 155),
        [PG_ROLE_INLINE_DEL_BG] = RGB(364, 189, 169),
        [PG_ROLE_HASH_FG] = RGB(514, 647, 596),
        [PG_ROLE_SELECT_BG] = RGB(314, 286, 271),
        [PG_ROLE_SELECT_FG] = RGB(922, 859, 698),
        [PG_ROLE_SELECT_META] = RGB(573, 514, 455),
        [PG_ROLE_GRAPH_LOG] = RGB(573, 514, 455),
        [PG_ROLE_HUNK_BG] = RGB(205, 229, 196),
        [PG_ROLE_MISSING_BG] = RGB(207, 200, 193),
        [PG_ROLE_INSERT_FG] = RGB(722, 733, 149),
        [PG_ROLE_REMOVE_FG] = RGB(984, 286, 204),
        [PG_ROLE_LANE_0] = RGB(984, 286, 204),
        [PG_ROLE_LANE_1] = RGB(722, 733, 149),
        [PG_ROLE_LANE_2] = RGB(980, 741, 184),
        [PG_ROLE_LANE_3] = RGB(514, 647, 596),
        [PG_ROLE_LANE_4] = RGB(827, 525, 608),
    },
};

#undef RGB

/* Role -> terminal color slot (existing 16..38 layout, unchanged). */
static const short PG_ROLE_SLOTS[PG_ROLE_COUNT] = {
    [PG_ROLE_FG_PLAIN] = PG_COLOR_FG_PLAIN,
    [PG_ROLE_FG_KEYWORD] = PG_COLOR_FG_KEYWORD,
    [PG_ROLE_FG_STRING] = PG_COLOR_FG_STRING,
    [PG_ROLE_FG_NUMBER] = PG_COLOR_FG_NUMBER,
    [PG_ROLE_FG_TYPE] = PG_COLOR_FG_TYPE,
    [PG_ROLE_ADD_BG] = PG_COLOR_ADD_BG,
    [PG_ROLE_DEL_BG] = PG_COLOR_DEL_BG,
    [PG_ROLE_INLINE_ADD_BG] = PG_COLOR_INLINE_ADD,
    [PG_ROLE_INLINE_DEL_BG] = PG_COLOR_INLINE_DEL,
    [PG_ROLE_HASH_FG] = PG_COLOR_HASH_FG,
    [PG_ROLE_SELECT_BG] = PG_COLOR_SELECT_BG,
    [PG_ROLE_SELECT_FG] = PG_COLOR_SELECT_FG,
    [PG_ROLE_SELECT_META] = PG_COLOR_SELECT_META,
    [PG_ROLE_GRAPH_LOG] = PG_COLOR_GRAPH_LOG,
    [PG_ROLE_HUNK_BG] = PG_COLOR_HUNK_BG,
    [PG_ROLE_MISSING_BG] = PG_COLOR_MISSING_BG,
    [PG_ROLE_INSERT_FG] = PG_COLOR_INSERT,
    [PG_ROLE_REMOVE_FG] = PG_COLOR_REMOVE,
    [PG_ROLE_LANE_0] = PG_COLOR_GRAPH_LANE_0,
    [PG_ROLE_LANE_1] = PG_COLOR_GRAPH_LANE_0 + 1,
    [PG_ROLE_LANE_2] = PG_COLOR_GRAPH_LANE_0 + 2,
    [PG_ROLE_LANE_3] = PG_COLOR_GRAPH_LANE_0 + 3,
    [PG_ROLE_LANE_4] = PG_COLOR_GRAPH_LANE_0 + 4,
};

/* Same order as the original initialization (diff, inline, log, lanes,
 * accents) so the System palette keeps its exact OSC 4 sequence order. */
static const PgRole PG_COLOR_INIT_ORDER[PG_ROLE_COUNT] = {
    PG_ROLE_ADD_BG,
    PG_ROLE_DEL_BG,
    PG_ROLE_FG_PLAIN,
    PG_ROLE_FG_KEYWORD,
    PG_ROLE_FG_STRING,
    PG_ROLE_FG_TYPE,
    PG_ROLE_FG_NUMBER,
    PG_ROLE_INLINE_ADD_BG,
    PG_ROLE_INLINE_DEL_BG,
    PG_ROLE_HASH_FG,
    PG_ROLE_SELECT_BG,
    PG_ROLE_SELECT_FG,
    PG_ROLE_SELECT_META,
    PG_ROLE_GRAPH_LOG,
    PG_ROLE_LANE_0,
    PG_ROLE_LANE_1,
    PG_ROLE_LANE_2,
    PG_ROLE_LANE_3,
    PG_ROLE_LANE_4,
    PG_ROLE_HUNK_BG,
    PG_ROLE_MISSING_BG,
    PG_ROLE_INSERT_FG,
    PG_ROLE_REMOVE_FG,
};

static const PgRole PG_DIFF_ROLES[] = {
    PG_ROLE_ADD_BG, PG_ROLE_DEL_BG, PG_ROLE_FG_PLAIN,
    PG_ROLE_FG_KEYWORD, PG_ROLE_FG_STRING, PG_ROLE_FG_TYPE,
    PG_ROLE_FG_NUMBER,
};
static const PgRole PG_INLINE_ROLES[] = {
    PG_ROLE_INLINE_ADD_BG, PG_ROLE_INLINE_DEL_BG,
};
static const PgRole PG_LOG_ROLES[] = {
    PG_ROLE_HASH_FG, PG_ROLE_SELECT_BG, PG_ROLE_SELECT_FG,
    PG_ROLE_SELECT_META, PG_ROLE_GRAPH_LOG,
};
static const PgRole PG_LANE_ROLES[PG_GRAPH_HUES] = {
    PG_ROLE_LANE_0, PG_ROLE_LANE_1, PG_ROLE_LANE_2,
    PG_ROLE_LANE_3, PG_ROLE_LANE_4,
};
static const PgRole PG_ACCENT_ROLES[] = {
    PG_ROLE_HUNK_BG, PG_ROLE_MISSING_BG, PG_ROLE_INSERT_FG,
    PG_ROLE_REMOVE_FG,
};
static const PgRole PG_BASE_ROLES[] = {
    PG_ROLE_HASH_FG, PG_ROLE_FG_KEYWORD, PG_ROLE_REMOVE_FG,
    PG_ROLE_INSERT_FG, PG_ROLE_FG_NUMBER, PG_ROLE_FG_TYPE,
};

static const short PG_LANE_ANSI[PG_GRAPH_HUES] = {
    COLOR_RED, COLOR_GREEN, COLOR_YELLOW, COLOR_BLUE, COLOR_MAGENTA
};

/* ------------------------------------------------------------------ */
/* Pair map: every pair is defined once by its foreground/background   */
/* semantic roles.                                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    PG_PAIR_GROUP_BASE = 0,
    PG_PAIR_GROUP_DIFF,
    PG_PAIR_GROUP_INLINE,
    PG_PAIR_GROUP_LOG,
    PG_PAIR_GROUP_LANE,
    PG_PAIR_GROUP_ACCENT,
    PG_PAIR_GROUP_COUNT
} PgPairGroup;

typedef struct {
    short pair;
    short fg_role;
    short bg_role;
    short legacy_ansi; /* System base pairs keep their ANSI color */
    unsigned char group;
} PgPairSpec;

static const PgPairSpec PG_PAIR_SPECS[] = {
    {PG_PAIR_HASH, PG_ROLE_HASH_FG, -1, COLOR_CYAN, PG_PAIR_GROUP_BASE},
    {PG_PAIR_GRAPH, PG_ROLE_FG_KEYWORD, -1, COLOR_MAGENTA,
     PG_PAIR_GROUP_BASE},
    {PG_PAIR_ERROR, PG_ROLE_REMOVE_FG, -1, COLOR_RED, PG_PAIR_GROUP_BASE},
    {PG_PAIR_ADD, PG_ROLE_INSERT_FG, -1, COLOR_GREEN, PG_PAIR_GROUP_BASE},
    {PG_PAIR_WARN, PG_ROLE_FG_NUMBER, -1, COLOR_YELLOW, PG_PAIR_GROUP_BASE},
    {PG_PAIR_SYNTAX_TYPE, PG_ROLE_FG_TYPE, -1, COLOR_BLUE,
     PG_PAIR_GROUP_BASE},

    {PG_PAIR_ADD_BG_PLAIN, PG_ROLE_FG_PLAIN, PG_ROLE_ADD_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_ADD_BG_KEYWORD, PG_ROLE_FG_KEYWORD, PG_ROLE_ADD_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_ADD_BG_STRING, PG_ROLE_FG_STRING, PG_ROLE_ADD_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_ADD_BG_NUMBER, PG_ROLE_FG_NUMBER, PG_ROLE_ADD_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_ADD_BG_TYPE, PG_ROLE_FG_TYPE, PG_ROLE_ADD_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_DEL_BG_PLAIN, PG_ROLE_FG_PLAIN, PG_ROLE_DEL_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_DEL_BG_KEYWORD, PG_ROLE_FG_KEYWORD, PG_ROLE_DEL_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_DEL_BG_STRING, PG_ROLE_FG_STRING, PG_ROLE_DEL_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_DEL_BG_NUMBER, PG_ROLE_FG_NUMBER, PG_ROLE_DEL_BG, -1,
     PG_PAIR_GROUP_DIFF},
    {PG_PAIR_DEL_BG_TYPE, PG_ROLE_FG_TYPE, PG_ROLE_DEL_BG, -1,
     PG_PAIR_GROUP_DIFF},

    {PG_PAIR_INLINE_ADD, PG_ROLE_FG_PLAIN, PG_ROLE_INLINE_ADD_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_ADD + 1, PG_ROLE_FG_KEYWORD, PG_ROLE_INLINE_ADD_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_ADD + 2, PG_ROLE_FG_STRING, PG_ROLE_INLINE_ADD_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_ADD + 3, PG_ROLE_FG_NUMBER, PG_ROLE_INLINE_ADD_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_ADD + 4, PG_ROLE_FG_TYPE, PG_ROLE_INLINE_ADD_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_DEL, PG_ROLE_FG_PLAIN, PG_ROLE_INLINE_DEL_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_DEL + 1, PG_ROLE_FG_KEYWORD, PG_ROLE_INLINE_DEL_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_DEL + 2, PG_ROLE_FG_STRING, PG_ROLE_INLINE_DEL_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_DEL + 3, PG_ROLE_FG_NUMBER, PG_ROLE_INLINE_DEL_BG, -1,
     PG_PAIR_GROUP_INLINE},
    {PG_PAIR_INLINE_DEL + 4, PG_ROLE_FG_TYPE, PG_ROLE_INLINE_DEL_BG, -1,
     PG_PAIR_GROUP_INLINE},

    {PG_PAIR_SELECTED, PG_ROLE_SELECT_FG, PG_ROLE_SELECT_BG, -1,
     PG_PAIR_GROUP_LOG},
    {PG_PAIR_SELECTED_META, PG_ROLE_SELECT_META, PG_ROLE_SELECT_BG, -1,
     PG_PAIR_GROUP_LOG},
    {PG_PAIR_SELECTED_HASH, PG_ROLE_HASH_FG, PG_ROLE_SELECT_BG, -1,
     PG_PAIR_GROUP_LOG},
    {PG_PAIR_GRAPH_LOG, PG_ROLE_GRAPH_LOG, -1, -1, PG_PAIR_GROUP_LOG},
    {PG_PAIR_LOG_META, PG_ROLE_SELECT_META, -1, -1, PG_PAIR_GROUP_LOG},

    {PG_PAIR_GRAPH_LANE_0, PG_ROLE_LANE_0, -1, -1, PG_PAIR_GROUP_LANE},
    {PG_PAIR_GRAPH_LANE_0 + 1, PG_ROLE_LANE_1, -1, -1, PG_PAIR_GROUP_LANE},
    {PG_PAIR_GRAPH_LANE_0 + 2, PG_ROLE_LANE_2, -1, -1, PG_PAIR_GROUP_LANE},
    {PG_PAIR_GRAPH_LANE_0 + 3, PG_ROLE_LANE_3, -1, -1, PG_PAIR_GROUP_LANE},
    {PG_PAIR_GRAPH_LANE_0 + 4, PG_ROLE_LANE_4, -1, -1, PG_PAIR_GROUP_LANE},

    {PG_PAIR_HUNK, PG_ROLE_FG_PLAIN, PG_ROLE_HUNK_BG, -1,
     PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_HUNK_MARK, PG_ROLE_HASH_FG, PG_ROLE_HUNK_BG, -1,
     PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_HUNK_OLD, PG_ROLE_REMOVE_FG, PG_ROLE_HUNK_BG, -1,
     PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_HUNK_NEW, PG_ROLE_INSERT_FG, PG_ROLE_HUNK_BG, -1,
     PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_MISSING, -1, PG_ROLE_MISSING_BG, -1, PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_INSERT, PG_ROLE_INSERT_FG, -1, -1, PG_PAIR_GROUP_ACCENT},
    {PG_PAIR_REMOVE, PG_ROLE_REMOVE_FG, -1, -1, PG_PAIR_GROUP_ACCENT},
};

/* ------------------------------------------------------------------ */
/* Attribute helpers                                                   */
/* ------------------------------------------------------------------ */

attr_t pair_attr(const PgTheme *theme, int pair)
{
    if (!theme->colors_ready) {
        return 0;
    }
    return (attr_t)COLOR_PAIR(pair);
}

attr_t pg_graph_lane_attr(const PgTheme *theme, int hue)
{
    if (!theme->graph_lane_ready || hue < 0 || hue >= PG_GRAPH_HUES) {
        return 0;
    }
    return pair_attr(theme, PG_PAIR_GRAPH_LANE_0 + hue);
}

attr_t muted_light_attr(const PgTheme *theme)
{
    return theme->selection_custom ? pair_attr(theme, PG_PAIR_GRAPH_LOG) : A_NORMAL;
}

/* Plain-text attribute for a diff line background. Without colors this is
 * the caller's fallback (semantic foreground pair); with colors it is the
 * tinted-background pair. */
attr_t diff_bg_plain_attr(const PgTheme *theme, int bg, attr_t fallback)
{
    if (bg == PG_DIFF_BG_NORMAL || !theme->diff_bg_custom) {
        return fallback;
    }
    if (bg == PG_DIFF_BG_ADD) {
        return pair_attr(theme, PG_PAIR_ADD_BG_PLAIN);
    }
    return pair_attr(theme, PG_PAIR_DEL_BG_PLAIN);
}

/* Attribute for one syntax token on a given line background.
 * COLOR_PAIR values are bit fields: OR-ing two pairs would select a third,
 * unintended pair, so colored tokens always use exactly one pair. */
attr_t syntax_token_attr(const PgTheme *theme, PgTokenKind kind,
                         attr_t plain_attr, int bg)
{
    if (!theme->colors_ready) {
        return plain_attr;
    }
    if (bg != PG_DIFF_BG_NORMAL && theme->diff_bg_custom) {
        int base_pair = bg == PG_DIFF_BG_ADD ? PG_PAIR_ADD_BG_PLAIN
                                             : PG_PAIR_DEL_BG_PLAIN;
        switch (kind) {
        case PG_TOK_KEYWORD:
            return pair_attr(theme, base_pair + 1);
        case PG_TOK_STRING:
            return pair_attr(theme, base_pair + 2);
        case PG_TOK_NUMBER:
            return pair_attr(theme, base_pair + 3);
        case PG_TOK_TYPE:
            return pair_attr(theme, base_pair + 4);
        case PG_TOK_COMMENT:
            return pair_attr(theme, base_pair) | (attr_t)A_DIM;
        default:
            return pair_attr(theme, base_pair);
        }
    }
    switch (kind) {
    case PG_TOK_KEYWORD:
        return pair_attr(theme, PG_PAIR_GRAPH);
    case PG_TOK_STRING:
        return pair_attr(theme, PG_PAIR_WARN);
    case PG_TOK_COMMENT:
        return (attr_t)A_DIM;
    case PG_TOK_NUMBER:
        return pair_attr(theme, PG_PAIR_HASH);
    case PG_TOK_TYPE:
        return pair_attr(theme, PG_PAIR_SYNTAX_TYPE);
    default:
        return plain_attr;
    }
}

/* Initial fallback while waiting for the terminal's actual background. */
int terminal_is_light(void)
{
    const char *fgbg = getenv("COLORFGBG");
    const char *separator = fgbg ? strrchr(fgbg, ';') : NULL;

    return separator && (strcmp(separator + 1, "7") == 0 ||
                         strcmp(separator + 1, "15") == 0);
}

void request_terminal_background(void)
{
    fputs("\033]11;?\007", stdout);
    fflush(stdout);
}

attr_t inline_change_attr(const PgTheme *theme, attr_t attr)
{
    int pair = PAIR_NUMBER(attr);

    if (theme->inline_colors && pair >= PG_PAIR_ADD_BG_PLAIN &&
        pair <= PG_PAIR_DEL_BG_TYPE) {
        return (attr & ~(attr_t)A_COLOR) |
               pair_attr(theme, PG_PAIR_INLINE_ADD + pair - PG_PAIR_ADD_BG_PLAIN);
    }
    return attr | A_UNDERLINE;
}

/* ------------------------------------------------------------------ */
/* Pure name parsing and resolution                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    int is_family;
    int value;
} PgThemeToken;

static const PgThemeToken PG_THEME_TOKENS[] = {
    {"system", 1, PG_THEME_FAMILY_SYSTEM},
    {"catppuccin", 1, PG_THEME_FAMILY_CATPPUCCIN},
    {"solarized", 1, PG_THEME_FAMILY_SOLARIZED},
    {"gruvbox", 1, PG_THEME_FAMILY_GRUVBOX},
    {"catppuccin-latte", 0, PG_THEME_CATPPUCCIN_LATTE},
    {"catppuccin-mocha", 0, PG_THEME_CATPPUCCIN_MOCHA},
    {"solarized-light", 0, PG_THEME_SOLARIZED_LIGHT},
    {"solarized-dark", 0, PG_THEME_SOLARIZED_DARK},
    {"gruvbox-light", 0, PG_THEME_GRUVBOX_LIGHT},
    {"gruvbox-dark", 0, PG_THEME_GRUVBOX_DARK},
};

int pg_theme_parse_name(const char *text, PgThemeName *out)
{
    size_t i;

    if (!text || text[0] == '\0') {
        return 0;
    }
    for (i = 0; i < sizeof(PG_THEME_TOKENS) / sizeof(PG_THEME_TOKENS[0]);
         i++) {
        if (strcmp(text, PG_THEME_TOKENS[i].name) == 0) {
            if (out) {
                out->is_family = PG_THEME_TOKENS[i].is_family;
                out->value = PG_THEME_TOKENS[i].value;
            }
            return 1;
        }
    }
    return 0;
}

int pg_theme_is_light(PgThemeId id)
{
    switch (id) {
    case PG_THEME_SYSTEM_LIGHT:
    case PG_THEME_CATPPUCCIN_LATTE:
    case PG_THEME_SOLARIZED_LIGHT:
    case PG_THEME_GRUVBOX_LIGHT:
        return 1;
    default:
        return 0;
    }
}

static PgThemeId family_for_side(PgThemeFamily family, int light)
{
    switch (family) {
    case PG_THEME_FAMILY_CATPPUCCIN:
        return light ? PG_THEME_CATPPUCCIN_LATTE
                     : PG_THEME_CATPPUCCIN_MOCHA;
    case PG_THEME_FAMILY_SOLARIZED:
        return light ? PG_THEME_SOLARIZED_LIGHT : PG_THEME_SOLARIZED_DARK;
    case PG_THEME_FAMILY_GRUVBOX:
        return light ? PG_THEME_GRUVBOX_LIGHT : PG_THEME_GRUVBOX_DARK;
    case PG_THEME_FAMILY_SYSTEM:
    default:
        return light ? PG_THEME_SYSTEM_LIGHT : PG_THEME_SYSTEM_DARK;
    }
}

int pg_theme_name_for_side(const PgThemeName *name, int light,
                           PgThemeId *out)
{
    PgThemeId id;

    if (!name) {
        return 0;
    }
    if (name->is_family) {
        if (name->value < 0 || name->value >= PG_THEME_FAMILY_COUNT) {
            return 0;
        }
        id = family_for_side((PgThemeFamily)name->value, light);
    } else {
        if (name->value < 0 || name->value >= PG_THEME_COUNT) {
            return 0;
        }
        id = (PgThemeId)name->value;
    }
    if (out) {
        *out = id;
    }
    return 1;
}

int pg_theme_name_valid_for_side(const PgThemeName *name, int light)
{
    PgThemeId id;

    if (!name) {
        return 0;
    }
    if (name->is_family) {
        return name->value >= 0 && name->value < PG_THEME_FAMILY_COUNT;
    }
    if (!pg_theme_name_for_side(name, light, &id)) {
        return 0;
    }
    return pg_theme_is_light(id) == (light ? 1 : 0);
}

static PgThemeId fallback_for_side(const PgThemeName *theme, int theme_set,
                                   int light)
{
    PgThemeId id;

    if (theme_set && theme) {
        if (theme->is_family) {
            if (pg_theme_name_for_side(theme, light, &id)) {
                return id;
            }
        } else if (theme->value >= 0 && theme->value < PG_THEME_COUNT) {
            /* A specific variant as `theme` applies to both sides. */
            return (PgThemeId)theme->value;
        }
    }
    return light ? PG_THEME_SYSTEM_LIGHT : PG_THEME_SYSTEM_DARK;
}

void pg_theme_resolve(const PgThemeName *cli, int cli_set,
                      const PgThemeName *cfg_theme, int cfg_theme_set,
                      const PgThemeName *cfg_light, int cfg_light_set,
                      const PgThemeName *cfg_dark, int cfg_dark_set,
                      PgThemePlan *out)
{
    if (!out) {
        return;
    }
    if (cli_set && cli) {
        if (cli->is_family) {
            out->light_id = fallback_for_side(cli, 1, 1);
            out->dark_id = fallback_for_side(cli, 1, 0);
            out->pinned = 0;
        } else if (cli->value >= 0 && cli->value < PG_THEME_COUNT) {
            out->light_id = (PgThemeId)cli->value;
            out->dark_id = (PgThemeId)cli->value;
            out->pinned = 1;
        } else {
            out->light_id = PG_THEME_SYSTEM_LIGHT;
            out->dark_id = PG_THEME_SYSTEM_DARK;
            out->pinned = 0;
        }
        return;
    }
    if (cfg_light_set && cfg_light) {
        if (!pg_theme_name_for_side(cfg_light, 1, &out->light_id)) {
            out->light_id = fallback_for_side(cfg_theme, cfg_theme_set, 1);
        }
    } else {
        out->light_id = fallback_for_side(cfg_theme, cfg_theme_set, 1);
    }
    if (cfg_dark_set && cfg_dark) {
        if (!pg_theme_name_for_side(cfg_dark, 0, &out->dark_id)) {
            out->dark_id = fallback_for_side(cfg_theme, cfg_theme_set, 0);
        }
    } else {
        out->dark_id = fallback_for_side(cfg_theme, cfg_theme_set, 0);
    }
    out->pinned = cfg_theme_set && cfg_theme && !cfg_theme->is_family &&
                  !cfg_light_set && !cfg_dark_set &&
                  cfg_theme->value >= 0 &&
                  cfg_theme->value < PG_THEME_COUNT;
}

void pg_theme_palette_entry(PgThemeId id, PgRole role, short out[3])
{
    if (!out) {
        return;
    }
    if (id < 0 || id >= PG_THEME_COUNT || role < 0 || role >= PG_ROLE_COUNT) {
        out[0] = out[1] = out[2] = 0;
        return;
    }
    out[0] = PG_PALETTES[id][role][0];
    out[1] = PG_PALETTES[id][role][1];
    out[2] = PG_PALETTES[id][role][2];
}

/* ------------------------------------------------------------------ */
/* Color quantization (apply-time only, never per frame)               */
/* ------------------------------------------------------------------ */

static const short PG_XTERM16[16][3] = {
    {0, 0, 0},       {128, 0, 0},     {0, 128, 0},     {128, 128, 0},
    {0, 0, 128},     {128, 0, 128},   {0, 128, 128},   {192, 192, 192},
    {128, 128, 128}, {255, 0, 0},     {0, 255, 0},     {255, 255, 0},
    {0, 0, 255},     {255, 0, 255},   {0, 255, 255},   {255, 255, 255},
};

static void xterm256_rgb(int index, int out[3])
{
    static const int levels[6] = {0, 95, 135, 175, 215, 255};

    if (index < 232) {
        int n = index - 16;
        out[0] = levels[n / 36];
        out[1] = levels[(n / 6) % 6];
        out[2] = levels[n % 6];
    } else {
        int level = 8 + 10 * (index - 232);
        out[0] = level;
        out[1] = level;
        out[2] = level;
    }
}

static int to_byte(short value)
{
    if (value <= 0) {
        return 0;
    }
    if (value >= 1000) {
        return 255;
    }
    return ((int)value * 255 + 500) / 1000;
}

static int nearest_entry(int r, int g, int b, const short table[][3],
                         int count)
{
    int best = 0;
    int best_distance = 0;
    int i;

    for (i = 0; i < count; i++) {
        int dr = r - table[i][0];
        int dg = g - table[i][1];
        int db = b - table[i][2];
        int distance = dr * dr + dg * dg + db * db;

        if (i == 0 || distance < best_distance) {
            best = i;
            best_distance = distance;
        }
    }
    return best;
}

short pg_theme_quantize_256(short r, short g, short b)
{
    int tr = to_byte(r);
    int tg = to_byte(g);
    int tb = to_byte(b);
    int best = 16;
    int best_distance = 0;
    int index;

    for (index = 16; index < 256; index++) {
        int rgb[3];
        int dr;
        int dg;
        int db;
        int distance;

        xterm256_rgb(index, rgb);
        dr = tr - rgb[0];
        dg = tg - rgb[1];
        db = tb - rgb[2];
        distance = dr * dr + dg * dg + db * db;
        if (index == 16 || distance < best_distance) {
            best = index;
            best_distance = distance;
        }
    }
    return (short)best;
}

short pg_theme_quantize_16(short r, short g, short b)
{
    return (short)nearest_entry(to_byte(r), to_byte(g), to_byte(b),
                                PG_XTERM16, 16);
}

static short quantize_16_available(short r, short g, short b, int limit)
{
    if (limit > 16) {
        limit = 16;
    }
    if (limit < 1) {
        limit = 1;
    }
    return (short)nearest_entry(to_byte(r), to_byte(g), to_byte(b),
                                PG_XTERM16, limit);
}

/* ------------------------------------------------------------------ */
/* Apply: all color/pair capability setup happens here only            */
/* ------------------------------------------------------------------ */

static int theme_colors_started = 0;

static int role_colors_ready(const int *color_ok, const PgRole *roles,
                             size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (!color_ok[roles[i]]) {
            return 0;
        }
    }
    return 1;
}

static void init_role_color(PgTheme *theme, PgThemeId id, PgRole role,
                            int *color_ok)
{
    short rgb[3];
    short slot = PG_ROLE_SLOTS[role];

    pg_theme_palette_entry(id, role, rgb);
    if (init_color(slot, rgb[0], rgb[1], rgb[2]) == OK) {
        theme->resolved[role] = slot;
        color_ok[role] = 1;
    }
}

void pg_theme_apply(PgTheme *theme, PgThemeId id)
{
    int color_ok[PG_ROLE_COUNT];
    int group_ok[PG_PAIR_GROUP_COUNT];
    int tier;
    int is_system;
    int can_rewrite;
    int gate_diff = 0;
    int gate_inline = 0;
    int gate_log = 0;
    int gate_lane = 0;
    int gate_accents = 0;
    int selection_pre = 0;
    size_t i;

    if (!theme) {
        return;
    }
    theme->colors_ready = 0;
    theme->diff_bg_custom = 0;
    theme->diff_accents = 0;
    theme->inline_colors = 0;
    theme->selection_custom = 0;
    theme->graph_lane_ready = 0;
    theme->active_id = id;
    theme->diff_light_theme = pg_theme_is_light(id);
    for (i = 0; i < PG_ROLE_COUNT; i++) {
        theme->resolved[i] = -1;
        color_ok[i] = 0;
    }
    for (i = 0; i < PG_PAIR_GROUP_COUNT; i++) {
        group_ok[i] = 1;
    }
    if (id < 0 || id >= PG_THEME_COUNT) {
        id = PG_THEME_SYSTEM_DARK;
        theme->active_id = id;
        theme->diff_light_theme = 0;
    }
    if (!has_colors()) {
        return;
    }
    if (!theme_colors_started) {
        start_color();
        use_default_colors();
        theme_colors_started = 1;
    }
    theme->colors_ready = 1;
    is_system = id == PG_THEME_SYSTEM_LIGHT || id == PG_THEME_SYSTEM_DARK;
    can_rewrite = can_change_color() != 0;

    if (can_rewrite &&
        (is_system || COLORS > PG_COLOR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1)) {
        tier = 0; /* A: rewrite palette entries (gated per group) */
    } else if (!is_system && COLORS >= 256) {
        tier = 1; /* B: quantize to 256 indices */
    } else {
        tier = 2; /* C: 8/16 color fallback (or System legacy) */
    }

    if (tier == 0) {
        int diff_capable;
        int log_capable;
        int lane_capable;
        int diff_ok;
        int log_ok;

        diff_capable = !is_system ||
                       (COLOR_PAIRS > PG_PAIR_DEL_BG_TYPE &&
                        COLORS > PG_COLOR_FG_NUMBER);
        log_capable = !is_system ||
                      (COLOR_PAIRS > PG_PAIR_LOG_META &&
                       COLORS > PG_COLOR_GRAPH_LOG);
        lane_capable = !is_system ||
                       (COLOR_PAIRS >
                            PG_PAIR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1 &&
                        COLORS >
                            PG_COLOR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1);
        for (i = 0; i < PG_ROLE_COUNT; i++) {
            PgRole role = PG_COLOR_INIT_ORDER[i];
            int eligible = 1;

            if (is_system) {
                if (role == PG_ROLE_ADD_BG || role == PG_ROLE_DEL_BG ||
                    role == PG_ROLE_FG_PLAIN ||
                    role == PG_ROLE_FG_KEYWORD ||
                    role == PG_ROLE_FG_STRING ||
                    role == PG_ROLE_FG_TYPE ||
                    role == PG_ROLE_FG_NUMBER) {
                    eligible = diff_capable;
                } else if (role == PG_ROLE_INLINE_ADD_BG ||
                           role == PG_ROLE_INLINE_DEL_BG) {
                    eligible = diff_capable &&
                               COLOR_PAIRS > PG_PAIR_INLINE_DEL + 4 &&
                               COLORS > PG_COLOR_INLINE_DEL;
                } else if (role == PG_ROLE_HASH_FG ||
                           role == PG_ROLE_SELECT_BG ||
                           role == PG_ROLE_SELECT_FG ||
                           role == PG_ROLE_SELECT_META ||
                           role == PG_ROLE_GRAPH_LOG) {
                    eligible = log_capable;
                } else if (role == PG_ROLE_LANE_0 ||
                           role == PG_ROLE_LANE_1 ||
                           role == PG_ROLE_LANE_2 ||
                           role == PG_ROLE_LANE_3 ||
                           role == PG_ROLE_LANE_4) {
                    eligible = lane_capable;
                } else {
                    eligible = diff_capable && log_capable &&
                               COLOR_PAIRS > PG_PAIR_REMOVE &&
                               COLORS > PG_COLOR_REMOVE;
                }
            }
            if (eligible) {
                init_role_color(theme, id, role, color_ok);
            }
        }
        diff_ok = role_colors_ready(
            color_ok, PG_DIFF_ROLES,
            sizeof(PG_DIFF_ROLES) / sizeof(PG_DIFF_ROLES[0]));
        log_ok = role_colors_ready(
            color_ok, PG_LOG_ROLES,
            sizeof(PG_LOG_ROLES) / sizeof(PG_LOG_ROLES[0]));
        gate_diff = COLOR_PAIRS > PG_PAIR_DEL_BG_TYPE && can_rewrite &&
                    COLORS > PG_COLOR_FG_NUMBER && diff_ok;
        gate_inline = gate_diff &&
                      COLOR_PAIRS > PG_PAIR_INLINE_DEL + 4 &&
                      COLORS > PG_COLOR_INLINE_DEL &&
                      role_colors_ready(
                          color_ok, PG_INLINE_ROLES,
                          sizeof(PG_INLINE_ROLES) / sizeof(PG_INLINE_ROLES[0]));
        gate_log = COLOR_PAIRS > PG_PAIR_LOG_META && can_rewrite &&
                   COLORS > PG_COLOR_GRAPH_LOG && log_ok;
        gate_lane = COLOR_PAIRS >
                    PG_PAIR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1;
        gate_accents = gate_diff && gate_log &&
                       COLOR_PAIRS > PG_PAIR_REMOVE &&
                       COLORS > PG_COLOR_REMOVE &&
                       role_colors_ready(
                           color_ok, PG_ACCENT_ROLES,
                           sizeof(PG_ACCENT_ROLES) /
                               sizeof(PG_ACCENT_ROLES[0]));
        for (i = 0; i < PG_GRAPH_HUES; i++) {
            if (theme->resolved[PG_LANE_ROLES[i]] < 0) {
                theme->resolved[PG_LANE_ROLES[i]] = PG_LANE_ANSI[i];
            }
        }
        selection_pre = gate_log;
    } else if (tier == 1) {
        for (i = 0; i < PG_ROLE_COUNT; i++) {
            short rgb[3];
            pg_theme_palette_entry(id, (PgRole)i, rgb);
            theme->resolved[i] =
                pg_theme_quantize_256(rgb[0], rgb[1], rgb[2]);
            color_ok[i] = 1;
        }
        gate_diff = COLOR_PAIRS > PG_PAIR_DEL_BG_TYPE;
        gate_inline = gate_diff &&
                      COLOR_PAIRS > PG_PAIR_INLINE_DEL + 4;
        gate_log = COLOR_PAIRS > PG_PAIR_LOG_META;
        gate_lane = COLOR_PAIRS >
                    PG_PAIR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1;
        gate_accents = gate_diff && gate_log &&
                       COLOR_PAIRS > PG_PAIR_REMOVE;
        selection_pre = gate_log;
    } else {
        int limit = COLORS >= 16 ? 16 : (COLORS > 0 ? COLORS : 8);

        if (!is_system) {
            for (i = 0; i < sizeof(PG_BASE_ROLES) / sizeof(PG_BASE_ROLES[0]);
                 i++) {
                PgRole role = PG_BASE_ROLES[i];
                short rgb[3];
                pg_theme_palette_entry(id, role, rgb);
                theme->resolved[role] =
                    quantize_16_available(rgb[0], rgb[1], rgb[2], limit);
            }
            for (i = 0; i < PG_GRAPH_HUES; i++) {
                PgRole role = PG_LANE_ROLES[i];
                short rgb[3];
                pg_theme_palette_entry(id, role, rgb);
                theme->resolved[role] =
                    quantize_16_available(rgb[0], rgb[1], rgb[2], limit);
            }
        } else {
            for (i = 0; i < PG_GRAPH_HUES; i++) {
                theme->resolved[PG_LANE_ROLES[i]] = PG_LANE_ANSI[i];
            }
        }
        gate_lane = COLOR_PAIRS >
                    PG_PAIR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1;
        selection_pre = 0;
    }

    /* Single init_pair loop over the static pair map. */
    for (i = 0; i < sizeof(PG_PAIR_SPECS) / sizeof(PG_PAIR_SPECS[0]); i++) {
        const PgPairSpec *spec = &PG_PAIR_SPECS[i];
        int active;
        short fg = -1;
        short bg = -1;

        switch (spec->group) {
        case PG_PAIR_GROUP_BASE:
            active = 1;
            break;
        case PG_PAIR_GROUP_DIFF:
            active = gate_diff;
            break;
        case PG_PAIR_GROUP_INLINE:
            active = gate_inline;
            break;
        case PG_PAIR_GROUP_LOG:
            active = gate_log;
            break;
        case PG_PAIR_GROUP_LANE:
            active = gate_lane;
            break;
        case PG_PAIR_GROUP_ACCENT:
            active = gate_accents;
            break;
        default:
            active = 0;
            break;
        }
        if (!active) {
            continue;
        }
        if (spec->group == PG_PAIR_GROUP_BASE && is_system) {
            if (spec->pair == PG_PAIR_HASH && selection_pre) {
                fg = theme->resolved[spec->fg_role];
                if (fg < 0) {
                    fg = spec->legacy_ansi;
                }
            } else {
                fg = spec->legacy_ansi;
            }
        } else {
            if (spec->fg_role >= 0) {
                fg = theme->resolved[spec->fg_role];
            }
            if (spec->bg_role >= 0) {
                bg = theme->resolved[spec->bg_role];
            }
            if (spec->fg_role >= 0 && fg < 0) {
                if (spec->group == PG_PAIR_GROUP_BASE &&
                    spec->legacy_ansi >= 0) {
                    fg = spec->legacy_ansi;
                } else {
                    continue;
                }
            }
            if (spec->bg_role >= 0 && bg < 0) {
                continue;
            }
        }
        if (init_pair(spec->pair, fg, bg) != OK) {
            group_ok[spec->group] = 0;
        }
    }

    theme->diff_bg_custom = gate_diff && group_ok[PG_PAIR_GROUP_DIFF];
    theme->selection_custom = selection_pre;
    theme->inline_colors = gate_inline &&
                           group_ok[PG_PAIR_GROUP_INLINE] &&
                           theme->diff_bg_custom;
    theme->diff_accents = gate_accents &&
                          group_ok[PG_PAIR_GROUP_ACCENT] &&
                          theme->diff_bg_custom &&
                          theme->selection_custom;
    theme->graph_lane_ready = gate_lane &&
                              group_ok[PG_PAIR_GROUP_LANE];
}

void pg_theme_init(PgTheme *theme)
{
    if (!theme) {
        return;
    }
    theme->light_id = PG_THEME_SYSTEM_LIGHT;
    theme->dark_id = PG_THEME_SYSTEM_DARK;
    theme->pinned = 0;
    pg_theme_apply(theme, theme->diff_light_theme ? PG_THEME_SYSTEM_LIGHT
                                                  : PG_THEME_SYSTEM_DARK);
}

attr_t status_code_attr(const PgTheme *theme, char code, int selected)
{
    attr_t semantic;

    switch (code) {
    case 'A':
        semantic = pair_attr(theme, PG_PAIR_ADD);
        break;
    case 'D':
    case 'U':
        semantic = pair_attr(theme, PG_PAIR_ERROR);
        break;
    case 'R':
    case 'C':
        semantic = pair_attr(theme, PG_PAIR_GRAPH);
        break;
    case 'M':
    case 'T':
        semantic = pair_attr(theme, PG_PAIR_WARN);
        break;
    case '?':
        semantic = (attr_t)A_DIM;
        break;
    default:
        return selected ? (attr_t)A_REVERSE : 0;
    }
    /* On a selected row the semantic colour is kept as a chip by
     * reversing it (coloured background, default foreground) instead
     * of dropping it to plain reverse. */
    return selected ? (semantic | (attr_t)A_REVERSE) : semantic;
}
