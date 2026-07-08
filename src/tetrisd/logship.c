#include <stdio.h>
#include "tetrisd/logship.h"

/* Log ring buffer + shipper thread forwarding to tetrislogd (unix dgram). */
void logship_init(void) {
    printf("tetrisd: logship\n");
}
