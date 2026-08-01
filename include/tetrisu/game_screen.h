#ifndef TETRISU_GAME_SCREEN_H
#define TETRISU_GAME_SCREEN_H

/*
 * game_screen.h - the live gameplay screen for tetrisu.
 *
 * The menu/lobby (friend's code) calls screen_game() once a room's game has
 * started. It renders the board with ncurses and runs the real-time loop -
 * sending the player's inputs and applying the server's UPD_GAME pushes -
 * until the game ends or the player quits, then returns to the caller.
 *
 * Assumes ncurses is already initialised (initscr / keypad / noecho) by the
 * entry point's tui_init.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libtetrissh/tetrissh.h"   /* session_t */

/* Run the gameplay screen. `sh` is the established secure session, `sock_fd`
 * its underlying socket (polled for server pushes). Returns when the game is
 * over or the player leaves. */
void screen_game(session_t *sh, int sock_fd);

#endif /* TETRISU_GAME_SCREEN_H */
