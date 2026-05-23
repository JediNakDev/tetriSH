#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void cmd_cd(char *arg) { printf("cd to %s\n", arg); }
void cmd_ls(char *arg) { printf("ls %s\n", arg); }
void cmd_echo(char *arg) { printf("echo: %s\n", arg); }
void cmd_null(char *arg) { return; }

struct {
  const char *name;
  void (*func)(char *);
} commands[] = {
    {"cd", cmd_cd}, {"ls", cmd_ls}, {"echo", cmd_echo}, {NULL, NULL}};

void execute_command(char buf[]) {
  char *copy = strdup(buf);

  char *cmd = strtok(copy, " ");
  char *arg = strtok(NULL, " ");

  if (cmd == NULL) { // empty input
    free(copy);
    return;
  }

  for (int i = 0; commands[i].name != NULL; i++) {
    if (strcmp(cmd, commands[i].name) == 0) {
      commands[i].func(arg ? arg : "");
      free(copy);
      return;
    }
  }

  printf("tetrish: command not found: %s\n", cmd);
  free(copy);
  return;
}

int main(void) {
  char buf[1024];

  while (1) {
    printf("$ ");
    fflush(stdout);

    if (!fgets(buf, sizeof(buf), stdin))
      break;

    buf[strcspn(buf, "\n")] = '\0';
    execute_command(buf);
  }
  return 0;
}