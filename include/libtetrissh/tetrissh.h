#ifndef TETRISSH_H
#define TETRISSH_H

#include <stdint.h>
#include <openssl/x509.h>
#include <openssl/evp.h>

/* Frame limit: 4-byte BE length prefix, payload capped at 64 KiB */
#define SESSION_MAX_FRAME (64 * 1024)

/* Return codes — all functions return SESSION_OK (0) or a negative error */
typedef enum {
    SESSION_OK          = 0,
    SESSION_ERR_IO      = -1,  /* socket read/write failed or peer closed   */
    SESSION_ERR_AUTH    = -2,  /* cert verification or signature check fail */
    SESSION_ERR_CRYPTO  = -3,  /* encrypt/decrypt failure (common.c layer)  */
    SESSION_ERR_TOOBIG  = -4,  /* frame length > SESSION_MAX_FRAME → app sends 413 */
    SESSION_ERR_PROTO   = -5,  /* malformed handshake message               */
} session_err_t;

typedef struct {
    int      fd;                       /* connected TCP socket (owned by caller) */
    uint8_t  key[/* per common.c */ 32]; /* session key — split HMAC/AES per common.c (verify!) */
    int      established;              /* 1 after successful handshake */
    /* IV / cipher-state fields TBD — mirror whatever common.c expects */
} session_t;

/* --- Handshake ----------------------------------------------------------- */

/* Client side. fd = already-connected socket. ca = trusted CA cert used to
 * verify the server's X.509 cert. Runs: send nonce → verify RSA-PSS sig +
 * cert chain → generate session key → send it RSA-OAEP-wrapped.
 * SESSION_ERR_AUTH on forged/self-signed cert or bad signature. */
int session_connect(session_t *s, int fd, const char *ca_path);

/* Server side. priv = server RSA private key, cert = server's X.509 cert.
 * Runs: receive nonce → RSA-PSS-sign it, send sig + cert → receive and
 * unwrap the client's session key. */
int session_accept(session_t *s, int fd, EVP_PKEY *priv, const char *cert_path);

/* --- Traffic (only valid after handshake) -------------------------------- */

/* Encrypt buf with the session key, prepend 4-byte BE length, write all.
 * len > SESSION_MAX_FRAME → SESSION_ERR_TOOBIG (nothing written).
 * Handles partial writes internally (loops until whole frame sent). */
int session_send(session_t *s, const uint8_t *buf, uint32_t len);

/* Read one frame: 4-byte BE length, then exactly that many ciphertext
 * bytes; decrypt into buf. On entry *len = capacity of buf; on success
 * *len = plaintext length. Advertised length > SESSION_MAX_FRAME →
 * SESSION_ERR_TOOBIG (connection must then be closed — stream is no
 * longer in sync). Handles short reads internally. */
int session_recv(session_t *s, uint8_t *buf, uint32_t *len);

/* --- Teardown ------------------------------------------------------------ */

/* Zero key material, mark session dead. Does NOT close fd (caller owns it). */
void session_close(session_t *s);

#endif /* TETRISSH_H */