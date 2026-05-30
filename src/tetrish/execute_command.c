#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "execute_command.h"

struct command {
  const char *name;
  const char *usage;
  void (*func)(char *);
};
extern struct command commands[];
extern char **environ;

void cmd_cd(char *arg) {
  const char *dir = (arg && *arg) ? arg : getenv("HOME");
  if (chdir(dir) != 0)
    perror("cd");
}

void cmd_help(char *arg) {
  printf(
      "Builtins: cd help exit usage env setenv unsetenv sys dspawn dcheck\n");
}

void cmd_exit(char *arg) { exit(0); }

void cmd_usage(char *arg) {
  for (int i = 0; commands[i].name != NULL; i++) {
    if (strcmp(commands[i].name, arg) == 0) {
      printf("%s\n", commands[i].usage);
      return;
    }
  }
  printf("no usage for: %s\n", arg);
}

void cmd_env(char *arg) {
  for (int i = 0; environ[i] != NULL; i++) {
    printf("%s\n", environ[i]);
  }
}

void cmd_setenv(char *arg) {
  char *var = strtok(arg, " ");
  char *val = strtok(NULL, " ");
  if (var && val)
    setenv(var, val, 1);
  else
    fprintf(stderr, "usage: setenv VAR value\n");
}

void cmd_unsetenv(char *arg) {
  if (arg && *arg)
    unsetenv(arg);
}

void cmd_sys(char *arg) { printf("sys %s\n", arg); }
void cmd_dspawn(char *arg) { printf("dspawn %s\n", arg); }
void cmd_dcheck(char *arg) { printf("dcheck %s\n", arg); }

struct command commands[] = {
    {"cd", "cd [dir]: change the current working directory", cmd_cd},
    {"help", "help: display this help message", cmd_help},
    {"exit", "exit: exit the shell", cmd_exit},
    {"usage", "usage [command]: display usage information", cmd_usage},
    {"env", "env: display all environment variables", cmd_env},
    {"setenv", "setenv [var] [value]: set an environment var", cmd_setenv},
    {"unsetenv", "unsetenv [var]: unset an environment variable", cmd_unsetenv},
    {"sys", "sys [command]: execute a system command", cmd_sys},
    {"dspawn", "dspawn [command]: spawn a new process", cmd_dspawn},
    {"dcheck", "dcheck [command]: check the status of a process", cmd_dcheck},
    {NULL, NULL, NULL}};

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