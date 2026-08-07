/*
 * rc_parser.c
 *
 * Classifies one line of .tetrishrc for the shell's reader in
 * src/tetrish/main.c. The behaviour is documented in rc_parser.h; the cases
 * are covered end to end by tests/test_shell.c, which drives the real binary
 * over a pipe rather than calling this function directly.
 *
 *   make bin/test_shell && ./bin/test_shell
 */

#include "tetrish/lib/rc_parser.h"

#include <ctype.h>
#include <string.h>

/*
 * Is this a "key = value" directive belonging to another reader?
 *
 * .tetrishrc is shared: libcommon's rc_load() and tetrislogd's config loader
 * both read their own keys out of the same file (see libcommon/rc.h). Without
 * this check the shell would try to execvp() every one of them, so a file
 * configuring the log daemon greets the user with "Command log_path not
 * found" once per directive.
 *
 * The test is deliberately narrow: the text before the first '=' must be a
 * single bare token. That distinguishes a directive ("log_path = x") from a
 * command that happens to contain '=' ("setenv FOO=bar"), whose pre-'=' text
 * spans a space.
 */
static int is_directive(const char *p) {
  const char *eq = strchr(p, '=');
  if (eq == NULL)
    return 0;

  for (const char *q = p; q < eq; q++) {
    if (isspace((unsigned char)*q)) {
      /* Trailing space before '=' is still a directive ("key = v"); an
       * embedded one means a multi-word command. */
      while (q < eq && isspace((unsigned char)*q))
        q++;
      return q == eq;
    }
  }
  return eq != p; /* "=value" with no key is not a directive */
}

rc_line_type_t classify_rc_line(const char *line, const char **value) {
  *value = NULL;
  if (line == NULL)
    return RC_LINE_EMPTY;

  /* Skip leading whitespace. */
  const char *p = line;
  while (*p != '\0' && isspace((unsigned char)*p))
    p++;

  if (*p == '\0')
    return RC_LINE_EMPTY;

  /* A PATH directive is "PATH" followed by '=', with optional whitespace on
   * either side of the '='. A line like "PATHETIC" (PATH followed by neither
   * whitespace nor '=') is a command.
   *
   * The spacing tolerance matters because every other directive in the file
   * is written "key = value" and is read by a trimming parser
   * (libcommon/rc_load). Requiring PATH alone to be tight makes the one line
   * that breaks everything the one line that looks like all the others. */
  if (strncmp(p, "PATH", 4) == 0) {
    const char *q = p + 4;
    while (isspace((unsigned char)*q))
      q++;
    if (*q == '=') {
      q++;
      while (isspace((unsigned char)*q))
        q++;
      *value = q; /* substring after "PATH=" (may be empty) */
      return RC_LINE_PATH;
    }
  }

  /* Comments and other readers' directives are not ours to run. */
  if (*p == '#')
    return RC_LINE_EMPTY;

  if (is_directive(p)) {
    *value = p;
    return RC_LINE_DIRECTIVE;
  }

  *value = p;
  return RC_LINE_COMMAND;
}
