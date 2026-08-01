/*
 * render.c - ncurses board renderer (pure GUI, no networking).
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <ncurses.h>

#include "tetrisu/render.h"
#include "libtetrisbrain/piece.h"

/* Cells are drawn two terminal columns wide so blocks look roughly square. */
#define CELL_W 2

/* One ncurses colour pair per piece (index = PieceKind). */
enum {
    CP_I = 1, CP_O, CP_T, CP_S, CP_Z, CP_J, CP_L,
    CP_FRAME, CP_BUFFER
};

/* Set up the colour pairs once (start_color must run after initscr). */
static void init_colors(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    start_color();
    init_pair(CP_I, COLOR_BLACK, COLOR_CYAN);
    init_pair(CP_O, COLOR_BLACK, COLOR_YELLOW);
    init_pair(CP_T, COLOR_BLACK, COLOR_MAGENTA);
    init_pair(CP_S, COLOR_BLACK, COLOR_GREEN);
    init_pair(CP_Z, COLOR_BLACK, COLOR_RED);
    init_pair(CP_J, COLOR_BLACK, COLOR_BLUE);
    init_pair(CP_L, COLOR_BLACK, COLOR_WHITE);
    init_pair(CP_FRAME,  COLOR_WHITE, COLOR_BLACK);
    init_pair(CP_BUFFER, COLOR_WHITE, COLOR_BLACK);
}

static int piece_color(PieceKind k) {
    switch (k) {
        case PIECE_I: return CP_I;
        case PIECE_O: return CP_O;
        case PIECE_T: return CP_T;
        case PIECE_S: return CP_S;
        case PIECE_Z: return CP_Z;
        case PIECE_J: return CP_J;
        case PIECE_L: return CP_L;
        default:      return 0;
    }
}

/* Draw one board cell at screen (y, x). PIECE_NONE = empty. `dim` marks the
 * spawn buffer so the player can tell it apart. */
static void draw_cell(int y, int x, PieceKind k, int dim) {
    int cp = piece_color(k);
    if (cp) {
        attron(COLOR_PAIR(cp));
        mvaddstr(y, x, "  ");            /* two coloured spaces = a block */
        attroff(COLOR_PAIR(cp));
    } else {
        mvaddstr(y, x, dim ? " ." : " .");  /* empty cell marker */
    }
}

/* Which piece covers board cell (r, c): the active piece if it overlaps here,
 * otherwise whatever is locked in the grid. */
static PieceKind cell_at(const GameState *g, int r, int c) {
    /* piece_filled takes box-local coordinates and safely returns false for
     * anything outside the active piece's box. */
    if (piece_filled(g->active, r - g->active.y, c - g->active.x))
        return g->active.kind;
    return (PieceKind)g->board[r][c];
}

/* Draw a small preview of a piece's spawn shape at screen (y, x). */
static void draw_preview(int y, int x, PieceKind k) {
    if (k == PIECE_NONE) return;
    Piece p = { .kind = k, .rot = 0, .x = 0, .y = 0 };
    int n = piece_size(p);
    for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
            if (piece_filled(p, r, c))
                draw_cell(y + r, x + c * CELL_W, k, 0);
}

void render_game(const GameState *g) {
    init_colors();                    /* idempotent */
    erase();

    const int oy = 1;                 /* board origin on screen */
    const int ox = 2;

    /* board: every row, buffer zone dimmed */
    for (int r = 0; r < BOARD_HEIGHT; r++) {
        int dim = (r < BOARD_BUFFER_HEIGHT);
        for (int c = 0; c < BOARD_WIDTH; c++)
            draw_cell(oy + r, ox + c * CELL_W, cell_at(g, r, c), dim);
    }

    /* frame around the board */
    attron(COLOR_PAIR(CP_FRAME));
    for (int r = 0; r < BOARD_HEIGHT; r++) {
        mvaddstr(oy + r, ox - 1, "|");
        mvaddstr(oy + r, ox + BOARD_WIDTH * CELL_W, "|");
    }
    mvhline(oy - 1, ox - 1, '-', BOARD_WIDTH * CELL_W + 2);
    mvhline(oy + BOARD_HEIGHT, ox - 1, '-', BOARD_WIDTH * CELL_W + 2);
    attroff(COLOR_PAIR(CP_FRAME));

    /* side panels */
    int px = ox + BOARD_WIDTH * CELL_W + 4;

    mvprintw(oy + 0, px, "SCORE %d", g->score);
    mvprintw(oy + 1, px, "LINES %d", g->lines);
    mvprintw(oy + 2, px, "LEVEL %d", g->level);

    mvprintw(oy + 4, px, "HOLD");
    draw_preview(oy + 5, px, g->hold);

    mvprintw(oy + 10, px, "NEXT");
    int ny = oy + 11;
    for (int i = 0; i < (int)(sizeof g->next / sizeof g->next[0]); i++) {
        draw_preview(ny, px, g->next[i]);
        ny += 3;                       /* space each preview vertically */
    }

    if (g->game_over)
        mvprintw(oy + BOARD_HEIGHT + 2, ox, "GAME OVER - press q");

    refresh();
}
