#ifndef LIBTETRISUTIL_AUTHBUDGET_H
#define LIBTETRISUTIL_AUTHBUDGET_H

#include <stdbool.h>

/**
 * What one auth response means.
 *
 * The order matters to nothing; branch on the value, never on its number.
 */
typedef enum
{
    AUTH_VERDICT_OK,      /**< 2xx: the exchange resolved, identity is fixed. */
    AUTH_VERDICT_REFUSED, /**< Refused, and it did not count. */
    AUTH_VERDICT_COUNTED  /**< Refused because the credentials were wrong. */
} auth_verdict_t;

typedef struct
{
    int failures; /**< Counted refusals so far on this connection. */
    bool armed;   /**< The last verdict was a counted 401, so a hangup now
                       would be cap exhaustion. Consumed by
                       auth_budget_hangup_is_cap(). */
} auth_budget_t;

/* Records one auth response and says what it meant. */
auth_verdict_t auth_budget_reply(auth_budget_t *b, int status);

#endif /* LIBTETRISUTIL_AUTHBUDGET_H */
