/**
 * @file test_shell.c
 * @brief Fuzzes the tetrish REPL with input a hostile user could type.
 *
 * Drives the real ./tetrish binary over a pipe, the way a person at the prompt
 * or a script piping commands in would. Every case asserts the shell survives:
 * no signal, no non-zero exit, no line smuggled in behind a refused one.
 *
 * Run from the repo root: make bin/test_shell && ./bin/test_shell
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tetrish/shell.h"

#define SHELL_BIN "./tetrish"
#define OUT_CAP 65536

static int tests_run;
static int tests_failed;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "    FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);      \
      return -1;                                                               \
    }                                                                          \
  } while (0)

static void run(const char *name, int (*fn)(void)) {
  printf("  %s\n", name);
  tests_run++;
  if (fn() != 0)
    tests_failed++;
}

/**
 * Feeds input to a fresh shell and collects its merged stdout and stderr.
 *
 * Called by every case. The child runs in a scratch directory so the shell
 * finds no .tetrishrc and starts no daemons; this exercises the reader alone.
 *
 * @param input  Written to the shell's stdin, which is then closed.
 * @param out    Filled with the shell's output, NUL-terminated.
 * @param cap    Size of out; output beyond it is discarded.
 * @returns The raw wait() status, or -1 if the harness itself failed.
 */
static int feed_shell(const char *input, char *out, size_t cap) {
  char cwd[PATH_MAX];
  if (getcwd(cwd, sizeof(cwd)) == NULL)
    return -1;

  char scratch[] = "/tmp/tetrish-shell-XXXXXX";
  if (mkdtemp(scratch) == NULL)
    return -1;

  int to_child[2], from_child[2];
  if (pipe(to_child) != 0 || pipe(from_child) != 0)
    return -1;

  pid_t pid = fork();
  if (pid < 0)
    return -1;

  if (pid == 0) {
    dup2(to_child[0], STDIN_FILENO);
    dup2(from_child[1], STDOUT_FILENO);
    dup2(from_child[1], STDERR_FILENO);
    close(to_child[0]);
    close(to_child[1]);
    close(from_child[0]);
    close(from_child[1]);

    char bin[PATH_MAX];
    snprintf(bin, sizeof(bin), "%s/%s", cwd, SHELL_BIN);
    if (chdir(scratch) != 0)
      _exit(127);
    execl(bin, bin, (char *)NULL);
    _exit(127);
  }

  close(to_child[0]);
  close(from_child[1]);

  /* SIGPIPE would kill the harness if the shell exits early on its own. */
  signal(SIGPIPE, SIG_IGN);
  size_t len = strlen(input), written = 0;
  while (written < len) {
    ssize_t n = write(to_child[1], input + written, len - written);
    if (n <= 0)
      break; /* the shell closed stdin, which the case itself will judge */
    written += (size_t)n;
  }
  close(to_child[1]);

  size_t total = 0;
  for (;;) {
    ssize_t n = read(from_child[0], out + total, cap - 1 - total);
    if (n <= 0 || total >= cap - 1)
      break;
    total += (size_t)n;
  }
  out[total] = '\0';
  close(from_child[0]);

  int status = 0;
  if (waitpid(pid, &status, 0) != pid)
    status = -1;
  rmdir(scratch);
  return status;
}

/** Builds `fill` repeated `count` times followed by `tail`. Called by the cases
    that need a line longer than the shell's buffer. Caller frees. */
static char *build_line(char fill, size_t count, const char *tail) {
  size_t tail_len = strlen(tail);
  char *buf = malloc(count + tail_len + 1);
  if (buf == NULL)
    return NULL;
  memset(buf, fill, count);
  memcpy(buf + count, tail, tail_len + 1);
  return buf;
}

/** Counts non-overlapping occurrences of needle. Called to check that one line
    produced at most one command attempt. */
static int count_occurrences(const char *haystack, const char *needle) {
  int n = 0;
  for (const char *p = strstr(haystack, needle); p != NULL;
       p = strstr(p + 1, needle))
    n++;
  return n;
}

/** Asserts the shell exited normally with status 0, naming `what` on failure.
    Called by every case on the status from feed_shell(). */
static int survived(int status, const char *what) {
  if (status == -1) {
    fprintf(stderr, "    FAIL: harness could not run the shell (%s)\n", what);
    return -1;
  }
  if (WIFSIGNALED(status)) {
    fprintf(stderr, "    FAIL: %s killed the shell with signal %d\n", what,
            WTERMSIG(status));
    return -1;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "    FAIL: %s made the shell exit with status %d\n", what,
            WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    return -1;
  }
  return 0;
}

static int test_blank_input(void) {
  static const struct {
    const char *name;
    const char *input;
  } cases[] = {
      {"empty line", "\nexit\n"},
      {"many empty lines", "\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\nexit\n"},
      {"only spaces", "        \nexit\n"},
      {"only tabs", "\t\t\t\nexit\n"},
      {"mixed whitespace", " \t \r \t \nexit\n"},
  };

  char out[OUT_CAP];
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    int status = feed_shell(cases[i].input, out, sizeof(out));
    if (survived(status, cases[i].name) != 0)
      return -1;
    CHECK(strstr(out, "not found") == NULL,
          "whitespace-only line was executed as a command");
  }
  return 0;
}

/** Lines at and beyond the length limit. The reader used to write the NUL one
    past its line buffer when a line filled it exactly, and to exit(1) on
    anything longer. */
static int test_long_lines(void) {
  static const size_t lengths[] = {MAX_LINE - 2, MAX_LINE - 1, MAX_LINE,
                                   MAX_LINE + 1, 4096, 64 * 1024};

  char out[OUT_CAP];
  for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
    char *input = build_line('a', lengths[i], "\nexit\n");
    CHECK(input != NULL, "out of memory building the long line");

    int status = feed_shell(input, out, sizeof(out));
    free(input);

    char what[64];
    snprintf(what, sizeof(what), "a %zu-character line", lengths[i]);
    if (survived(status, what) != 0)
      return -1;

    /* One line is one command attempt. A line that fits is run once and fails
     * to exec once; a line that does not fit is refused outright. Either way
     * its tail must never come back as a second attempt - that is how a
     * rejected line turns into a real command. */
    CHECK(count_occurrences(out, "not found") <= 1,
          "the tail of an over-long line was executed as another command");
  }
  return 0;
}

/** Argument counts at and beyond the limit. The reader used to strdup() every
    token into a fixed MAX_ARGS array without bounding the count, walking off
    the end of both its own frame and main's. */
static int test_many_arguments(void) {
  static const size_t counts[] = {MAX_ARGS - 2, MAX_ARGS - 1, MAX_ARGS,
                                  MAX_ARGS + 1, 200, 500};

  char out[OUT_CAP];
  for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
    /* "x " per argument keeps every line inside the length limit. */
    size_t n = counts[i];
    char *input = malloc(n * 2 + 16);
    CHECK(input != NULL, "out of memory building the argument list");
    char *p = input;
    for (size_t j = 0; j < n; j++) {
      *p++ = 'x';
      *p++ = ' ';
    }
    memcpy(p, "\nexit\n", 7);

    int status = feed_shell(input, out, sizeof(out));
    free(input);

    char what[64];
    snprintf(what, sizeof(what), "%zu arguments", n);
    if (survived(status, what) != 0)
      return -1;
  }
  return 0;
}

static int test_hostile_tokens(void) {
  static const struct {
    const char *name;
    const char *input;
  } cases[] = {
      {"unmatched double quote", "echo \"hello\nexit\n"},
      {"unmatched single quote", "echo 'hello\nexit\n"},
      {"quote only", "\"\nexit\n"},
      {"ampersand alone", "&\nexit\n"},
      {"ampersand run", "& & &\nexit\n"},
      {"missing binary", "definitely_not_a_binary_xyz\nexit\n"},
      {"missing binary backgrounded", "definitely_not_a_binary_xyz &\nexit\n"},
      {"redirection metacharacters", "> | ; < >>\nexit\n"},
      {"high-byte junk", "\x01\x02\x7f\xff\nexit\n"},
      {"builtins without arguments", "setenv\nunsetenv\nusage\ncd\nexit\n"},
      {"setenv without a value", "setenv =\nsetenv KEY\nexit\n"},
      {"cd to a missing directory", "cd /nonexistent/path/xyz\nexit\n"},
  };

  char out[OUT_CAP];
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    int status = feed_shell(cases[i].input, out, sizeof(out));
    if (survived(status, cases[i].name) != 0)
      return -1;
  }
  return 0;
}

/* Ctrl-D, or a script whose last line has no trailing newline. The reader used
 * to mistake EOF for a character and fill its buffer with (char)-1 until it
 * declared the line too long and exited non-zero. */
static int test_end_of_input(void) {
  static const struct {
    const char *name;
    const char *input;
  } cases[] = {
      {"immediate EOF", ""},
      {"EOF after a command", "echo hi\n"},
      {"EOF mid-line", "echo hi"},
      {"EOF after whitespace", "   "},
      {"EOF after a blank line", "\n"},
  };

  char out[OUT_CAP];
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    int status = feed_shell(cases[i].input, out, sizeof(out));
    if (survived(status, cases[i].name) != 0)
      return -1;
  }

  /* A last line without its newline is still a command. */
  int status = feed_shell("echo tail-command", out, sizeof(out));
  if (survived(status, "EOF mid-line") != 0)
    return -1;
  CHECK(strstr(out, "tail-command") != NULL,
        "the final unterminated line was dropped instead of run");
  return 0;
}

/* A refused line must not leave its remainder in the input stream, and the
 * shell must keep taking commands afterwards. */
static int test_recovery_after_refusal(void) {
  char out[OUT_CAP];

  char *input = build_line('a', 4096, "\necho still-alive\nexit\n");
  CHECK(input != NULL, "out of memory building the long line");
  int status = feed_shell(input, out, sizeof(out));
  free(input);
  if (survived(status, "a long line followed by a command") != 0)
    return -1;
  CHECK(strstr(out, "still-alive") != NULL,
        "the shell stopped accepting commands after an over-long line");

  status = feed_shell("cd /nonexistent/xyz\necho still-alive\nexit\n", out,
                      sizeof(out));
  if (survived(status, "a failed builtin followed by a command") != 0)
    return -1;
  CHECK(strstr(out, "still-alive") != NULL,
        "the shell stopped accepting commands after a failed cd");
  return 0;
}

int main(void) {
  printf("test_shell\n");
  run("blank and whitespace-only lines", test_blank_input);
  run("lines at and beyond the length limit", test_long_lines);
  run("argument counts at and beyond the limit", test_many_arguments);
  run("hostile tokens and missing binaries", test_hostile_tokens);
  run("end of input", test_end_of_input);
  run("recovery after a refused line", test_recovery_after_refusal);
  printf("%d test(s), %d failed\n", tests_run, tests_failed);
  return tests_failed == 0 ? 0 : 1;
}
