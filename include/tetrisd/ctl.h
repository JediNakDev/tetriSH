#ifndef TETRISD_CTL_H
#define TETRISD_CTL_H

/*
 * ctl.h - the local control plane for tetrisctl.
 *
 * A dedicated thread accepts connections on a Unix stream socket under
 * var/run/ (path from .tetrishrc) and serves line-based admin commands:
 * at minimum "status" and "shutdown". Independent of the public TCP
 * listener, so it stays available while that listener is saturated.
 *
 * Reads shared state under rooms_table_lock (read paths only); shutdown
 * sets the same orderly-shutdown flag as SIGTERM (sigthread.h).
 */

void ctl_init(void);

#endif /* TETRISD_CTL_H */
