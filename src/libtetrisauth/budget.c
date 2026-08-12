#include "libtetrisauth/budget.h"
#include <string.h>

auth_verdict_t auth_budget_reply(auth_budget_t *b, int status)
{
    b->armed = false;

    if (status >= 200 && status < 300)
        return AUTH_VERDICT_OK;

    if (status != 401 && status != 404)
        return AUTH_VERDICT_REFUSED;

    b->failures++;
    if (status == 401)
        b->armed = true;
    return AUTH_VERDICT_COUNTED;
}
