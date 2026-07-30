#ifndef TETRISD_ROOM_H
#define TETRISD_ROOM_H

/*
 * room.h - room table and message routing for the admin thread.
 *
 * Owns the admin-side view of every session (fd, pid, room, player, owner)
 * and every room. Only the admin thread calls these, so no locking is needed.
 * The module sends AdminMsg replies straight to the relevant session fds.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include <sys/types.h>            /* pid_t */
#include "tetrisd/adminmsg.h"

/* A newly forked session, announced by the listener. */
void client_add(int fd, pid_t pid);

/* One message arrived from the session on `fd`. Dispatches by msg->type to the
 * right room operation (join / leave / start / garbage / gameover). */
void client_handle(int fd, const AdminMsg *msg);

/* The session on `fd` is gone (exited/disconnected): drop it from its room,
 * reassign ownership if it was the owner, and notify its roommates. */
void client_close(int fd);

#endif /* TETRISD_ROOM_H */
