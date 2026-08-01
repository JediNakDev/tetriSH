#ifndef TETRISU_RENDER_H
#define TETRISU_RENDER_H

/*
 * render.h - ncurses board renderer for tetrisu.
 *
 * Pure rendering: given a GameState, draw it. No networking, so it can be
 * exercised on its own (see tests/test_render_fixtures.c). Assumes ncurses is
 * already initialised (initscr) by the caller; colours are set up on first
 * use. Plain -lncurses is enough - nothing here needs wide characters or a
 * particular locale.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libcommon/gamestate.h"

/*
 * Screen columns per board cell.
 *
 * Two, because a terminal character is roughly twice as tall as it is wide, so
 * a two-column block comes out about square. Three columns would let the
 * empty-cell dot sit in a true middle column, but it stretches every block
 * into a landscape rectangle and the whole board reads as distorted - not
 * worth it for the sake of one dot.
 */
#define RENDER_CELL_W 2

/* Columns the board occupies on screen, including both side walls. Callers
 * use this to work out the minimum terminal width they need. */
#define RENDER_BOARD_COLS (BOARD_WIDTH * RENDER_CELL_W + 2)

/* Draw the whole game state: board (buffer + main), active piece overlay, and
 * the HOLD / NEXT / score panels. */
void render_game(const GameState *g);

#endif /* TETRISU_RENDER_H */