#include "shell.h"

// If cmd is a shell builtin, run its handler in the shell process itself and
// return the handler's result: 1 to keep the shell running, 0 to terminate.
// Returns -1 if cmd[0] is not a builtin command.
static int run_builtin(char **cmd) {
  for (int i = 0; i < num_builtin_functions(); i++) {
    if (strcmp(cmd[0], builtin_commands[i]) == 0)
      return (*builtin_command_func[i])(cmd);
  }
  return -1;
}

// Run cmd as an external system program located in <shell_dir>/bin. A child is
// forked to execv the program while the parent (shell) waits for it to finish.
static void run_system_program(const char *shell_dir, char **cmd) {
  char full_path[PATH_MAX];
  snprintf(full_path, sizeof(full_path), "%s/bin/%s", shell_dir, cmd[0]);

  pid_t pid = fork();

  if (pid < 0) {
    printf("Failed to fork process\n");
  } else if (pid == 0) {
    // Child process: replace its image with the requested command
    execv(full_path, cmd);

    // If execv returns, command execution has failed
    printf("Command %s not found\n", cmd[0]);
    exit(1);
  } else {
    // Parent process: wait (block) for the child to complete
    int status;
    waitpid(pid, &status, WUNTRACED);

    // If the child terminated normally, retrieve its exit status
    if (WIFEXITED(status)) {
      int child_exit_status = WEXITSTATUS(status);
      (void)child_exit_status;
    }
  }
}

int main(void) {
  // Define an array to hold the command and its arguments
  char *cmd[MAX_ARGS];

  // Capture the shell's directory once, so we resolve system programs against
  // this fixed path rather than the current working directory, which the user
  // can change with `cd`.
  char shell_dir[PATH_MAX];
  if (getcwd(shell_dir, sizeof(shell_dir)) == NULL) {
    printf("Failed to get current working directory.\n");
    return 1;
  }

  // The main shell loop
  for (;;) {
    // Clear any stale/garbage value so an empty line is detected reliably
    cmd[0] = NULL;

    type_prompt();
    read_command(cmd);

    // Skip empty commands
    if (cmd[0] == NULL)
      continue;

    // Run the command: as a builtin if it matches one, otherwise as an
    // external system program.
    int builtin_result = run_builtin(cmd);
    if (builtin_result < 0)
      run_system_program(shell_dir, cmd);

    // Free the allocated memory for the command arguments before looping
    for (int i = 0; cmd[i] != NULL; i++)
      free(cmd[i]);

    // A builtin handler returning 0 (e.g. exit) asks the shell to terminate
    if (builtin_result == 0)
      break;
  }

  return 0;
}
