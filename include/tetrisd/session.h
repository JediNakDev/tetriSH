#ifndef TETRISD_SESSION_H
#define TETRISD_SESSION_H

/*
 * session.h - one client's game session.
 *
 * Runs in its own process, forked by tetrisd's listener thread. It owns this
 * client's board and lifecycle state, talks to the client over htttp, and
 * talks to the admin thread for room commands and garbage.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libcommon/sessionstate.h"
#include "libcommon/gamestate.h"

/* Everything one session owns. */
typedef struct {
    SessionState session;    /* phase, room, owner  */
    GameState    game;       /* this player's board */
    int          client_fd;  /* htttp socket        */
    /* TODO: admin channel, once the IPC mechanism is decided */
} Session;

/*
 * Entry point for a forked session process: call this right after fork().
 * Runs until the client disconnects; does not return before then.
 */
void session_main(int client_fd);

#endif /* TETRISD_SESSION_H */