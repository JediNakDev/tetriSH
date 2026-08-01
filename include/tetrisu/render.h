#ifndef TETRISU_RENDER_H
#define TETRISU_RENDER_H

/*
 * render.h - ncurses board renderer for tetrisu.
 *
 * Pure rendering: given a GameState, draw it. No networking, so it can be
 * exercised on its own (see tests/tui_demo.c). Assumes ncurses is already
 * initialised (initscr) by the caller; colours are set up on first use.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libcommon/gamestate.h"

/* Draw the whole game state: board (buffer + main), active piece overlay, and
 * the HOLD / NEXT / score panels. */
void render_game(const GameState *g);

#endif /* TETRISU_RENDER_H */