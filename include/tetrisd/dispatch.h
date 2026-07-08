#ifndef TETRISD_DISPATCH_H
#define TETRISD_DISPATCH_H

/*
 * dispatch.h - HTTTP request routing.
 *
 * A route table of {method, path_pattern, handler_fn} entries, where
 * patterns like "/room/{id}/player/{pid}" bind path params for the
 * handler. Adding a method (live extension) = one table row + one handler.
 *
 * Runs on client reader threads. Handlers mutate room state under
 * rooms_table_lock -> room->mutex and reply by enqueueing responses onto
 * the requesting client's send queue.
 *
 * Baseline routes: JOIN/LEAVE/START on /room/{id}; MOVE/ROTATE/DROP on
 * /room/{id}/player/{pid}. Unknown method/path -> 404, malformed -> 400.
 */

void dispatch_init(void);

#endif /* TETRISD_DISPATCH_H */
