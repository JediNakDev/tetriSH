#include "shell.h"

int main(void) {
  // Define an array to hold the command and its arguments
  char *cmd[MAX_ARGS];
  int status, child_exit_status;
  pid_t pid;

  // The main shell loop
  for (;;) {
    // empty stale/garbage value
    cmd[0] = NULL;

    type_prompt();     // Display the prompt
    read_command(cmd); // Read a command from the user

    // empty command
    if (cmd[0] == NULL)
      continue;

    // exit command
    if (strcmp(cmd[0], "exit") == 0) {
      // Free the allocated memory before exiting the loop
      for (int i = 0; cmd[i] != NULL; i++)
        free(cmd[i]);
      break;
    }

    // Formulate the full path of the executable
    char full_path[PATH_MAX];
    char cwd[1024];
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
      snprintf(full_path, sizeof(full_path), "%s/bin/%s", cwd, cmd[0]);
    } else {
      printf("Failed to get current working directory.\n");
      // Free the allocated memory before moving on to the next prompt
      for (int i = 0; cmd[i] != NULL; i++)
        free(cmd[i]);
      continue;
    }

    // Fork the shell process to create a child to run the command
    pid = fork();

    if (pid < 0) {
      // Fork failed: report the error and continue the shell loop
      printf("Failed to fork process\n");
    } else if (pid == 0) {
      // Child process: replace its image with the requested command
      execv(full_path, cmd);

      // If execv returns, command execution has failed
      printf("Command %s not found\n", cmd[0]);
      exit(1);
    } else {
      // Parent process: wait (block) for the child to complete
      waitpid(pid, &status, WUNTRACED);

      // If the child terminated normally, retrieve its exit status
      if (WIFEXITED(status)) {
        child_exit_status = WEXITSTATUS(status);
        (void)child_exit_status; // available for further handling
      }
    }

    // Free the allocated memory for the command arguments before looping
    for (int i = 0; cmd[i] != NULL; i++) {
      free(cmd[i]);
    }
  }

  return 0;
}
