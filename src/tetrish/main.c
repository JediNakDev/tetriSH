#include "tetrish/lib/rc_parser.h"
#include "tetrish/shell.h"

#include <ctype.h>

static shell_status_t run_builtin(char **cmd) {
  for (int i = 0; i < num_builtin_functions(); i++) {
    if (strcmp(cmd[0], builtin_commands[i]) == 0)
      return (*builtin_command_func[i])(cmd);
  }
  return SHELL_INVALID_CMD;
}

static void run_system_program(char **cmd) {
  pid_t pid = fork();

  if (pid < 0) {
    fprintf(stderr, "Failed to fork process\n");
  } else if (pid == 0) {
    execvp(cmd[0], cmd);

    fprintf(stderr, "Command %s not found\n", cmd[0]);
    _exit(1);
  } else {
    int status;
    waitpid(pid, &status, WUNTRACED);

    if (WIFEXITED(status)) {
      int child_exit_status = WEXITSTATUS(status);
      (void)child_exit_status;
    }
  }
}

static void execute_command_line(char *line) {
  char *args[MAX_ARGS];
  int n = 0;

  char *token = strtok(line, SHELL_DELIMS);
  while (token != NULL && n < MAX_ARGS - 1) {
    args[n++] = token;
    token = strtok(NULL, SHELL_DELIMS);
  }
  args[n] = NULL;

  // If no arguments are provided, return
  if (n == 0)
    return;

  if (run_builtin(args) == SHELL_INVALID_CMD)
    run_system_program(args);
}

/*
 * Does some reader consume this .tetrishrc key? Called by process_rc_file()
 * to decide whether an unrunnable line is somebody's business or nobody's.
 *
 * The two lists are not the same claim, and collapsing them would hide the
 * hole this whole check exists to close:
 *
 *   A NAMESPACE is claimed when its owner refuses unknown keys inside it, via
 *   rc_bind()'s owned_prefix - src/tetrislogd/config.c,
 *   src/libtetrisdb/socket/runner.c, src/libtetrisauth/authconf.c. A typo
 *   there is already reported, by the reader that owns the spelling.
 *
 *   A KEY is claimed one at a time when its reader matches it exactly and
 *   ignores the rest. tetrisctl's rc_load() callback
 *   (include/tetrisctl/control_plane.h) reads ctl_ipc and nothing else, so
 *   "ctl_" as a prefix would silently absolve ctl_ipcc - dropped by tetrisctl
 *   AND by the shell, which is the exact failure this function prevents.
 *
 * A key in neither list is claimed by nobody. It applies nothing, no reader
 * can name it, and the shell is the only process that reads every line of the
 * file, so this is the one place it can be reported at all. Move a key here
 * when a reader starts consuming it, and not before: the four endpoint keys
 * below sat outside this list for exactly as long as nothing read them.
 */
static int key_is_claimed(const char *key) {
  /**< Namespaces whose owner refuses an unknown key inside them. */
  static const char *const prefixes[] = {"log_", "db_", "auth_"};
  /**< Keys whose reader matches exactly, so the namespace is not claimed.
       The four endpoint keys share no prefix either: each is read by name
       with rc_value(), which ignores every other line. */
  static const char *const exact[] = {"ctl_ipc", "listen_port", "cert_path",
                                      "key_path", "ca_path"};

  for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
    if (strncmp(key, prefixes[i], strlen(prefixes[i])) == 0)
      return 1;
  }
  for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
    if (strcmp(key, exact[i]) == 0)
      return 1;
  }
  return 0;
}

/** Copies the key out of a directive line ("log_path = x" -> "log_path").
    Called by process_rc_file() to name the key in its report. A key too long
    for buf is truncated, which only ever affects how it is spelled back to
    the operator: a key that long is unclaimed either way. */
static void directive_key(const char *line, char *buf, size_t cap) {
  size_t n = 0;

  while (line[n] != '\0' && line[n] != '=' && n + 1 < cap &&
         !isspace((unsigned char)line[n]))
    n++;

  memcpy(buf, line, n);
  buf[n] = '\0';
}

static void process_rc_file(const char *shell_dir) {
  char rc_path[PATH_MAX];
  snprintf(rc_path, sizeof(rc_path), "%s/.tetrishrc", shell_dir);

  FILE *rc = fopen(rc_path, "r");
  if (rc == NULL)
    return;

  char line[MAX_LINE];
  while (fgets(line, sizeof(line), rc) != NULL) {
    line[strcspn(line, "\r\n")] = '\0';

    const char *value = NULL;
    rc_line_type_t type = classify_rc_line(line, &value);

    if (type == RC_LINE_EMPTY) {
      continue;
    } else if (type == RC_LINE_PATH) {
      if (setenv("PATH", value, 1) != 0)
        perror("setenv PATH");
    } else if (type == RC_LINE_DIRECTIVE) {
      char key[64]; /**< Directive key, for the report; longer keys truncate. */
      directive_key(value, key, sizeof(key));
      if (!key_is_claimed(key))
        fprintf(stderr,
                "tetrish: %s: no reader claims '%s', directive ignored\n",
                rc_path, key);
    } else {
      execute_command_line((char *)value);
    }
  }

  fclose(rc);
}

int main(void) {
  char *cmd[MAX_ARGS];

  char shell_dir[PATH_MAX];
  if (getcwd(shell_dir, sizeof(shell_dir)) == NULL) {
    printf("Failed to get current working directory.\n");
    return 1;
  }

  /*
   * Publish the project root to everything the shell launches.
   *
   * tetrisd already resolves paths from TETRISD_ROOT and re-exports it, so its
   * forked sessions agree with it for free. tetrisctl is not a child of
   * tetrisd but a sibling launched from here, so inheritance down the fork
   * tree never reaches it - without this, the two ends of the control plane
   * compute the socket path from different working directories and never meet.
   *
   * Set here rather than in each binary because the shell is the one process
   * that reliably starts in the project root (bin/dspawn chdir()s to /).
   */
  if (setenv("TETRISD_ROOT", shell_dir, 1) != 0)
    perror("setenv TETRISD_ROOT");

  process_rc_file(shell_dir);

  for (;;) {
    cmd[0] = NULL;

    type_prompt();

    // Ctrl-D at the prompt ends the session, the same as `exit`.
    if (read_command(cmd) == SHELL_EOF) {
      printf("\n");
      break;
    }

    if (cmd[0] == NULL)
      continue;

    shell_status_t builtin_result = run_builtin(cmd);
    if (builtin_result == SHELL_INVALID_CMD)
      run_system_program(cmd);

    for (int i = 0; cmd[i] != NULL; i++)
      free(cmd[i]);

    if (builtin_result == SHELL_EXIT)
      break;
  }

  return 0;
}
