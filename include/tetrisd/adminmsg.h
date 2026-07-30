#ifndef TETRISD_ADMINMSG_H
#define TETRISD_ADMINMSG_H

/*
 * adminmsg.h - messages over the session <-> admin socketpair.
 *
 * Server-internal only (NOT libcommon - the client never sees these). Same
 * host, same build, so a raw struct on the wire is fine; with SOCK_DGRAM one
 * write() == one read().
 *
 * NOTE: this message set is a design starting point - adjust it to match the
 * room rules you settle on.
 *
 * Author: Phatsakorn Ukanchanakitti
 */

#include "libcommon/sessionstate.h"

typedef enum {
    /* --- session -> admin --- */
    ADMIN_JOIN = 0,   /* want room `room_id` (0 = create new)         */
    ADMIN_LEAVE,      /* leave the current room                       */
    ADMIN_START,      /* owner starts the room                        */
    ADMIN_GARBAGE,    /* send `lines` garbage lines to the opponent   */
    ADMIN_GAMEOVER,   /* this session topped out; `score` = final     */

    /* --- admin -> session --- */
    ADMIN_SESSION,    /* updated SessionState (phase / room / owner)  */
    ADMIN_SEED,       /* game start: use `seed` (also the start signal) */
    ADMIN_RECV_GARBAGE,/* receive `lines` garbage lines               */
    ADMIN_RESULT,     /* room finished: `winner` = winning player_id  */
} AdminMsgType;

typedef struct {
    AdminMsgType type;
    int          room_id;   /* ADMIN_JOIN                          */
    int          lines;     /* ADMIN_GARBAGE / ADMIN_RECV_GARBAGE  */
    unsigned     seed;      /* ADMIN_SEED                          */
    int          score;     /* ADMIN_GAMEOVER: reporting player's final score */
    int          winner;    /* ADMIN_RESULT: winning player_id     */
    SessionState session;   /* ADMIN_SESSION                       */
} AdminMsg;

#endif /* TETRISD_ADMINMSG_H */
