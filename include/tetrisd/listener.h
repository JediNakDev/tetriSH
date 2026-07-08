#ifndef TETRISD_LISTENER_H
#define TETRISD_LISTENER_H

/*
 * listener.h - the public TCP listen socket.
 *
 * Owns the single long-lived accepting socket: socket()/bind()/listen() on
 * the .tetrishrc listen_port and the accept loop (runs on the main thread).
 * For each accepted fd it spawns that client's reader/writer thread pair
 * (client.h). Touches no game state and holds no locks.
 */

void listener_init(void);

#endif /* TETRISD_LISTENER_H */
