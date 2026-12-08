#ifndef UI_CURSOR_SHAPE_H
#define UI_CURSOR_SHAPE_H

#define CURSOR_W 12
#define CURSOR_H 17

/* X = black outline, . = white interior, space/end of row = transparent. */
static const char ui_cursor_shape[CURSOR_H][CURSOR_W + 1] = {
    "X",
    "XX",
    "X.X",
    "X..X",
    "X...X",
    "X....X",
    "X.....X",
    "X......X",
    "X.......X",
    "X........X",
    "X.....XXXXX",
    "X..X..X",
    "X.X X..X",
    "XX  X..X",
    "X    X..X",
    "     X..X",
    "      XX"
};

#endif
