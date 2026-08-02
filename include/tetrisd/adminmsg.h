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

typedef enum
{
    /* --- session -> admin --- */
    ADMIN_JOIN = 0, /* want room `room_id` (0 = create new)         */
    ADMIN_LEAVE,    /* leave the current room                       */
    ADMIN_START,    /* owner starts the room                        */
    ADMIN_GARBAGE,  /* send `lines` garbage lines to the opponent   */
    ADMIN_GAMEOVER, /* this session topped out; `score` = final     */

    /* --- admin -> session --- */
    ADMIN_SESSION,      /* updated SessionState (phase / room / owner)  */
    ADMIN_SEED,         /* game start: use `seed` (also the start signal) */
    ADMIN_RECV_GARBAGE, /* receive `lines` garbage lines               */
    ADMIN_RESULT,       /* room finished: `winner` = winning player_id  */
    ADMIN_REJECT,       /* the last command was refused; `reason` = the
                         * htttp status the client should be told       */
} AdminMsgType;

/*
 * Why a command was refused. The values ARE htttp status codes, so the admin
 * thread names the outcome once and the session forwards it to the wire
 * unchanged - no second mapping table to drift out of sync.
 *
 * Restricted to codes htttp_reason() already knows: htttp_serialize_response
 * refuses to emit a status it has no phrase for, so an unlisted code (503,
 * say) would be silently dropped instead of reaching the client.
 */
#define REJECT_NOT_OWNER 403 /* Forbidden - only the room owner may START */
#define REJECT_CONFLICT 409  /* Conflict - already in a room, or in none  */
#define REJECT_FULL 429      /* Too Many Requests - room or table is full */

typedef struct
{
    AdminMsgType type;
    int room_id;          /* ADMIN_JOIN                          */
    int lines;            /* ADMIN_GARBAGE / ADMIN_RECV_GARBAGE  */
    unsigned seed;        /* ADMIN_SEED                          */
    int score;            /* ADMIN_GAMEOVER: reporting player's final score */
    int winner;           /* ADMIN_RESULT: winning player_id     */
    int reason;           /* ADMIN_REJECT: one of REJECT_* above  */
    SessionState session; /* ADMIN_SESSION                       */
} AdminMsg;

#endif /* TETRISD_ADMINMSG_H */
