#include <stdio.h>

#include "tetrisd/tetrisd.h"
#include "tetrisd/sigthread.h"
#include "tetrisd/logship.h"
#include "tetrisd/garbage.h"
#include "tetrisd/room.h"
#include "tetrisd/dispatch.h"
#include "tetrisd/ctl.h"
#include "tetrisd/client.h"
#include "tetrisd/listener.h"

/*
 * Startup order (see tetrisd.h for the concurrency contract):
 *   parse .tetrishrc -> block signals (before any thread exists) ->
 *   logship -> garbage pipe -> rooms table -> dispatch table ->
 *   ctl listener -> signal thread -> TCP accept loop (main thread).
 */
int main(void) {
  printf("tetrisd\n");
  sigthread_init();
  logship_init();
  garbage_init();
  room_init();
  dispatch_init();
  ctl_init();
  client_init();
  listener_init();
  return 0;
}
