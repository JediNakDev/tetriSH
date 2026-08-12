#include "libtetrisauth/auth.h"
#include "lib/auth.h"
#include "lib/jwt.h"
#include "lib/secret.h"
#include "libtetrisauth/budget.h"
#include "libtetrisutil/limits.h"
#include "libtetrisutil/logmsg.h"
#include "libtetrisutil/name.h"
#include <openssl/crypto.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SECRET_MAX 64
#define REPLY_MAX 1024

#define CRED_PASS_MIN 8
#define CRED_PASS_MAX 128

static session_t *glb_sh;
static char glb_name[MAX_USER_NAME];
static auth_budget_t glb_budget;

static void reply(int status, const char *body)
{
    htttp_response_t res;
    uint8_t out[REPLY_MAX];
    uint32_t out_len = sizeof out;

    memset(&res, 0, sizeof res);
    res.status = status;
    if (body != NULL)
    {
        res.body = (const uint8_t *)body;
        res.body_len = (uint32_t)strlen(body);
    }

    if (htttp_serialize_response(&res, out, &out_len) == HTTTP_OK)
        session_send(glb_sh, out, out_len);
    else
        /* Only reachable if a status reaches here that htttp_reason() has no
         * phrase for, which would be a bug in this file rather than in the
         * request: the serializer refuses those silently, so it is logged here
         * or it is invisible. */
        log_send(LOG_ERROR, "auth: could not serialize a %d response", status);

    OPENSSL_cleanse(out, sizeof out);
}

/**
 * The one place the counter moves. Returns its argument so it can wrap a call.
 *
 * Called only on responses to LOGIN and REGISTER, which is what keeps the rule
 * honest: a 401 refusing a JOIN that arrived before the client authenticated
 * is a desync, not a wrong password, and spending an attempt on it would also
 * put this count out of step with the client's, which runs the same
 * libtetrisutil/authbudget.h and reports the number to the user.
 */
static int counted(int status)
{
    (void)auth_budget_reply(&glb_budget, status);
    return status;
}

static int credential_flow(const htttp_request_t *req, bool is_register)
{
    log_send(LOG_DEBUG, "authentication request method=%s body_len=%u",
             is_register ? "REGISTER" : "LOGIN", req->body_len);
    unsigned char secret[SECRET_MAX];
    char token[JWT_MAX_LEN];
    char name[MAX_USER_NAME];
    cred_t c;
    jwt_claims_t claims;
    long long id = 0;
    int secret_len;
    int status;

    memset(token, 0, sizeof token);
    memset(secret, 0, sizeof secret);

    if (auth_conf_load() != 0)
    {
        status = 500; /* authconf.c already named the file and the defect */
        goto done;
    }
    if (cred_split(req->body, req->body_len, &c) != 0 ||
        user_name_fold(name, sizeof name, c.user, c.user_len) != 0)
    {
        status = 400;
        goto done;
    }
    log_send(LOG_DEBUG, "authentication credentials parsed method=%s user=%s",
             is_register ? "REGISTER" : "LOGIN", name);

    if (is_register &&
        (c.pass_len < CRED_PASS_MIN || c.pass_len > CRED_PASS_MAX))
    {
        status = 400;
        goto done;
    }

    secret_len = auth_secret_load(".", secret, sizeof secret);
    if (secret_len < 0)
    {
        status = 500; /* secret.c already named the file and the defect */
        goto done;
    }

    switch (is_register ? account_register(name, &c, &id)
                        : account_login(name, &c, &id))
    {
    case ACCT_OK:
        break;
    case ACCT_NO_USER:
        status = 404;
        goto done;
    case ACCT_BAD_PASSWORD:
        status = 401;
        goto done;
    case ACCT_TAKEN:
        status = 409;
        goto done;
    case ACCT_UNAVAILABLE:
    default:
        status = 500;
        goto done;
    }

    memset(&claims, 0, sizeof claims);
    claims.sub = id;
    snprintf(claims.name, sizeof claims.name, "%s", name);
    claims.iat = (long long)time(NULL);
    claims.exp = claims.iat + auth_conf()->token_ttl;

    if (jwt_mint(token, sizeof token, &claims, secret, (size_t)secret_len) != 0)
    {
        log_send(LOG_DEBUG, "auth: could not mint a token for '%s'", name);
        status = 500;
        goto done;
    }

    /* The account is this client's identity from here to process exit. Written
     * only on the path where the row is known to exist and the token is known
     * to have been produced. */
    snprintf(glb_name, sizeof glb_name, "%s", name);
    status = 200;

done:
    (void)log_send(status >= 500   ? LOG_ERROR
                   : status >= 400 ? LOG_WARN
                                   : LOG_INFO,
                   "operation=credential_flow phase=complete method=%s "
                   "status=%d",
                   is_register ? "REGISTER" : "LOGIN", status);
    OPENSSL_cleanse(secret, sizeof secret);
    /* The token goes out in the 200's body and the client discards it (#46
     * decision 5). Nothing in tetriSH ever verifies one. */
    reply(status, status == 200 ? token : NULL);
    OPENSSL_cleanse(token, sizeof token);
    return status;
}

static void accept_guest(void)
{
    glb_name[0] = '\0';
    reply(200, NULL);
    log_send(LOG_INFO, "operation=accept_guest phase=complete status=200");
}

typedef enum
{
    AUTH_NONE = 0,
    AUTH_GUEST,
    AUTH_LOGIN,
    AUTH_REGISTER
} auth_method_t;

static auth_method_t auth_method_of(const htttp_request_t *req)
{
    if (strcmp(req->method, "GUEST") == 0)
        return AUTH_GUEST;
    if (strcmp(req->method, "LOGIN") == 0)
        return AUTH_LOGIN;
    if (strcmp(req->method, "REGISTER") == 0)
        return AUTH_REGISTER;
    return AUTH_NONE;
}

/* One frame during the pre-auth exchange. True once the client is an account
 * or an accepted guest. */
static bool pre_auth_frame(const htttp_request_t *req)
{
    log_send(LOG_DEBUG, "processing pre-authentication method=%s body_len=%u",
             req->method, req->body_len);
    switch (auth_method_of(req))
    {
    case AUTH_GUEST:
        accept_guest();
        (void)log_send(LOG_INFO,
                       "operation=pre_auth_frame phase=complete method=GUEST "
                       "status=1");
        return true;
    case AUTH_LOGIN:
    {
        return counted(credential_flow(req, false)) == 200;
    }
    case AUTH_REGISTER:
    {
        return counted(credential_flow(req, true)) == 200;
    }
    case AUTH_NONE:
    default:
        reply(401, NULL);
        (void)log_send(LOG_WARN,
                       "operation=pre_auth_frame phase=complete method=%s "
                       "status=401",
                       req->method);
        return false;
    }
}

int auth_login(session_t *sh)
{
    log_send(LOG_DEBUG, "authentication gate opened fd=%d", sh->fd);
    uint8_t buf[SESSION_MAX_FRAME];
    int verdict;

    glb_sh = sh;

    for (;;)
    {
        uint32_t len = sizeof buf;
        int rc = session_recv(sh, buf, &len);

        if (rc == SESSION_ERR_IO || rc == SESSION_ERR_TOOBIG)
        {
            verdict = AUTH_DROP;
            break;
        }
        if (rc != SESSION_OK)
        {
            OPENSSL_cleanse(buf, sizeof buf);
            continue;
        }

        htttp_request_t req;
        bool resolved = false;

        if (htttp_parse_request(buf, len, &req) != HTTTP_OK)
            reply(400, NULL);
        else
            resolved = pre_auth_frame(&req);

        OPENSSL_cleanse(buf, len);

        if (resolved)
        {
            verdict = AUTH_OK;
            break;
        }
        if (glb_budget.failures >= auth_conf()->max_attempts)
        {
            /* The final 401 or 404 has already gone out. */
            verdict = AUTH_DROP;
            break;
        }
    }

    OPENSSL_cleanse(buf, sizeof buf);
    (void)log_send(LOG_INFO, "operation=auth_login phase=complete status=%d",
                   verdict);
    return verdict;
}

bool auth_offer(const htttp_request_t *req, const SessionState *st)
{
    (void)st;

    if (auth_method_of(req) == AUTH_NONE)
        return false;

    if (glb_sh == NULL)
        return false;

    reply(409, NULL);
    (void)log_send(LOG_WARN,
                   "operation=auth_offer phase=complete method=%s status=409",
                   req->method);

    if (req->body != NULL && req->body_len > 0)
        OPENSSL_cleanse((void *)(uintptr_t)req->body, req->body_len);

    return true;
}

void auth_get_name(char *dst, size_t cap)
{
    if (dst == NULL || cap == 0)
        return;

    snprintf(dst, cap, "%s", glb_name);
}
