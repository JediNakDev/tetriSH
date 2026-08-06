#ifndef LIBTETRISDB_SCHEMA_H
#define LIBTETRISDB_SCHEMA_H

/*
 * schema.h - making a table exist, and getting text safely into one.
 *
 * Neither of these is about a transport, which is the whole reason they have a
 * header of their own. Creating a table is a filesystem operation performed
 * before any runner starts, and quoting is a property of SimpleDB's parser -
 * both are equally true whether the statement will travel down a pipe
 * (libtetrisdb/pipe.h) or a socket (libtetrisdb/socket.h).
 *
 * Putting them in either transport's header would mean the other's callers
 * include it for a string function: the login path would take a header called
 * "pipe" to quote a username, which is exactly the wrong thing for a reader to
 * conclude from an include list.
 */

#include <stddef.h>

/*
 * Write dir's catalog path into dst, truncating to cap.
 *
 * One line, exported because it had three copies: both runners take the
 * catalog as an argv entry, and tdb_ensure_table() writes to it. A launcher
 * reading it directly is a fourth - ADR 0002 step 2 refuses to start when the
 * catalog already declares tetrislogd's table.
 */
void tdb_catalog_path(char *dst, size_t cap, const char *dir);

/*
 * Ensure a table exists, creating it if it does not.
 *
 * SimpleDB's SQL parser has no CREATE TABLE: a table is a line in catalog.txt
 * naming its columns plus a <name>.dat heap file beside it. Creating one is
 * therefore a filesystem operation, and it must happen BEFORE THE RUNNER
 * STARTS, because a runner reads the catalog once at startup and never again.
 * That is true of tdb_start()'s child and of the shared SocketRunner alike -
 * see step 4 of the startup ordering in docs/libtetrisauth.md.
 *
 * schema is the column list as it appears inside the catalog's parentheses,
 * e.g. "id int, pid int, ts int, status string, msg string". If the catalog
 * already carries a line for name, this call leaves it completely alone - it
 * does not compare or migrate the schema, so changing an existing table's
 * columns is a manual operation (edit catalog.txt, delete the .dat).
 *
 * A newly created .dat gets one empty page, not zero bytes: a zero-byte heap
 * file can be inserted into but not scanned (a read of it aborts with
 * "Failed to read page 0"), and a table nobody has written to yet should
 * still answer a query with no rows.
 *
 * Returns 0 if the table exists on return, -1 on failure (message on stderr).
 */
int tdb_ensure_table(const char *dir, const char *name, const char *schema);

/*
 * Quote a string for use as a SQL literal: copies src into dst wrapped in
 * single quotes, doubling any quote inside it, and truncating so the result
 * fits dst (cap includes the terminating NUL).
 *
 * This is what keeps sender-supplied text from breaking out of its literal
 * and appending statements of its own. Note the doubling survives into
 * storage - SimpleDB's parser accepts '' as an escape but does not collapse
 * it back to one quote on read, so a stored message shows both.
 *
 * Returns dst.
 */
char *tdb_quote(char *dst, size_t cap, const char *src);

#endif /* LIBTETRISDB_SCHEMA_H */
