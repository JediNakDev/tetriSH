#include <stdio.h>
#include <string.h>

#include "execute_command.h"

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