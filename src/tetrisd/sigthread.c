#include <stdio.h>
#include "tetrisd/sigthread.h"

/* Signal mask setup + the sigwait loop thread. */
void sigthread_init(void) {
    printf("tetrisd: sigthread\n");
}
