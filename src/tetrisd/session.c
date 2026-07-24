/*
 * session.c - one client's game session.
 *
 * Its own binary: tetrisd forks and execs it per client, passing the accepted
 * socket's fd as argv[1]. Runs the game for that one client, then exits.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "tetrisd/session.h"
#include "libtetrisbrain/tetrisbrain.h"

/* Fresh session: connected, but not in a room and not playing yet. */
static void session_reset(Session *s, int client_fd) {
    s->client_fd         = client_fd;
    s->session.phase     = SESSION_IDLE;
    s->session.room_id   = ROOM_NONE;
    s->session.player_id = 0;
    s->session.is_owner  = false;

    /* The board is only initialised once the admin sends the room's seed,
     * so every player in the room gets the same piece sequence. */
}

/* The room started: seed comes from the admin thread, shared by all players. */
static void session_start_game(Session *s, unsigned seed) {
    tetrisbrain_init(&s->game, seed);
    s->session.phase = SESSION_PLAYING;
}

void session_main(int client_fd) {
    Session s;
    session_reset(&s, client_fd);

    /* TODO: htttp handshake with the client */

    /* TODO: main loop - wait for a client message or the next tick deadline:
     *
     *   client message ->  room command (create / join / leave / start)
     *                  ->  or a Move: tetrisbrain_input(&s.game, m)
     *   admin message  ->  start (seed) -> session_start_game()
     *                  ->  garbage in, room/owner updates
     *   tick deadline  ->  tetrisbrain_tick(&s.game)
     *
     *   then send the new state to the client.
     *
     * Only tick and accept Moves while s.session.phase == SESSION_PLAYING.
     * When tetrisbrain_game_over(&s.game) -> phase = SESSION_GAME_OVER,
     * stop ticking, report to the admin thread.
     */
    
    (void)session_start_game;   /* remove once the loop calls it */

    close(client_fd);
}

/*
 * Entry point of the session binary. tetrisd execs it as:
 *     session <client_fd>
 * where client_fd is the already-open socket to this client.
 */
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <client_fd>\n", argv[0]);
        return 1;
    }

    int client_fd = atoi(argv[1]);
    session_main(client_fd);
    return 0;
}