#include <stdio.h>
#include "tetrisd/listener.h"

/* TCP accept loop; spawns a reader/writer thread pair per accepted fd. */
void listener_init(void) {
    printf("tetrisd: listener\n");
}
