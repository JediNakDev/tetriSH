#include <stdio.h>
#include "tetrisd/ctl.h"

/* Control-plane listener on the unix stream socket (status, shutdown). */
void ctl_init(void) {
    printf("tetrisd: ctl\n");
}
