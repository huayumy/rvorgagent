/*
 * banner.c - 由位图字体在运行时计算出来的 UNSAFE 字符画。
 */
#include "rvorg.h"

#include <stdio.h>
#include <string.h>

#define BANNER_LETTERS 6
#define BANNER_GLYPH_ROWS 5
#define BANNER_GLYPH_COLS 5
#define BANNER_PLAIN_SIZE 128

/* U N S A F E，每个字母 5x5，按行拼接后就是字符画。 */
static const char *const font[BANNER_LETTERS][BANNER_GLYPH_ROWS] = {
    {"#   #", "#   #", "#   #", "#   #", " ### "},               /* U */
    {"#   #", "##  #", "# # #", "#  ##", "#   #"},               /* N */
    {" ####", "#    ", " ### ", "    #", "#### "},               /* S */
    {" ### ", "#   #", "#####", "#   #", "#   #"},               /* A */
    {"#####", "#    ", "#### ", "#    ", "#    "},               /* F */
    {"#####", "#    ", "#### ", "#    ", "#####"}                /* E */
};

static const char *const row_colors[BANNER_GLYPH_ROWS] = {
    "\x1b[1;38;5;51m",
    "\x1b[1;38;5;45m",
    "\x1b[1;38;5;39m",
    "\x1b[1;38;5;33m",
    "\x1b[1;38;5;27m"
};

static void build_plain(char out[BANNER_GLYPH_ROWS][BANNER_PLAIN_SIZE])
{
    int r;
    int letter;

    for (r = 0; r < BANNER_GLYPH_ROWS; r++) {
        size_t pos = 0;
        for (letter = 0; letter < BANNER_LETTERS; letter++) {
            int c;
            for (c = 0; c < BANNER_GLYPH_COLS; c++) {
                if (pos + 1 < BANNER_PLAIN_SIZE)
                    out[r][pos++] = font[letter][r][c];
            }
            if (letter != BANNER_LETTERS - 1 && pos + 1 < BANNER_PLAIN_SIZE)
                out[r][pos++] = ' ';
        }
        out[r][pos] = '\0';
    }
}

int rv_banner_compact(int cols, int term_rows)
{
    /* 宽度放不下完整字符画，或者高度太小时，用单行版本。 */
    return (cols < 29 || term_rows < 18) ? 1 : 0;
}

int rv_banner_rows(int compact)
{
    return compact ? 1 : BANNER_GLYPH_ROWS;
}

void rv_banner_line(int compact, int row, char *out, size_t out_size)
{
    char plain[BANNER_GLYPH_ROWS][BANNER_PLAIN_SIZE];

    if (!out || out_size == 0)
        return;

    if (compact) {
        if (row == 0)
            snprintf(out, out_size, "\x1b[1;38;5;51mUNSAFE\x1b[0m");
        else
            out[0] = '\0';
        return;
    }

    if (row < 0 || row >= BANNER_GLYPH_ROWS) {
        out[0] = '\0';
        return;
    }

    build_plain(plain);
    snprintf(out, out_size, "%s%s\x1b[0m", row_colors[row], plain[row]);
}
