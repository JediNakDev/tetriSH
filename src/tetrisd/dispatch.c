#include <stdio.h>
#include "tetrisd/dispatch.h"

/* Route table {method, path_pattern, handler_fn} and path-param matcher. */
void dispatch_init(void) {
    printf("tetrisd: dispatch\n");
}
