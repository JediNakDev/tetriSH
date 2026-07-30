#ifndef TETRISD_H
#define TETRISD_H

/*
 * tetrisd.h - server-wide limits shared by tetrisd.c and room.c.
 *
 * MAX_SESSIONS bounds both the admin thread's poll set and the room module's
 * client registry, so the two must agree - define it once here.
 */

#define MAX_SESSIONS     254   /* concurrent client sessions       */
#define MAX_ROOMS        254   /* concurrent rooms                 */
#define MAX_ROOM_MEMBERS 254   /* players per room (raise to scale) */

#endif /* TETRISD_H */
