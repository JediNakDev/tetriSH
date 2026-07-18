#include <stdio.h>
#include "libtetrissh/tetrissh.h"
#include "common.h"

/* Sanity caps on attacker-controlled handshake length fields — anything
 * larger is a malformed/hostile peer, not a real message (S2). */
#define TSSH_NONCE_LEN 32
#define TSSH_MAX_NONCE_LEN 64
#define TSSH_MAX_SIG_LEN 512
#define TSSH_MAX_CERT_LEN 8192

/* --- Handshake ----------------------------------------------------------- */

/* Client side. fd = already-connected socket. ca_path = trusted CA cert used
 * to verify the server's X.509 cert. Runs: send nonce → verify RSA-PSS sig +
 * cert chain → generate session key → send it RSA-OAEP-wrapped.
 * SESSION_ERR_AUTH on forged/self-signed cert or bad signature.
 * All heap objects are freed through the single fail: exit path (free/
 * X509_free/EVP_PKEY_free are NULL-safe); s is only written on success. */
int session_connect(session_t *s, int fd, const char *ca_path)
{
    int rc = SESSION_OK;
    unsigned char *signed_nonce_len_buf = NULL;
    unsigned char *signed_nonce = NULL;
    unsigned char *server_cert_len_buf = NULL;
    unsigned char *server_cert_buf = NULL;
    unsigned char *sym_key = NULL;
    X509 *server_cert = NULL;
    EVP_PKEY *server_pub = NULL;

    unsigned char nonce[TSSH_NONCE_LEN];
    if (RAND_bytes(nonce, sizeof(nonce)) != 1)
        return SESSION_ERR_CRYPTO;
    size_t nonce_len = sizeof(nonce);

    if (send_int(fd, nonce_len) < 0 || send_all(fd, nonce, nonce_len) < 0)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }

    signed_nonce_len_buf = read_bytes(fd, INT_BYTES);
    if (!signed_nonce_len_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    uint64_t signed_nonce_len = bytes_to_int(signed_nonce_len_buf);
    if (signed_nonce_len == 0 || signed_nonce_len > TSSH_MAX_SIG_LEN)
    {
        rc = SESSION_ERR_PROTO;
        goto fail;
    }
    signed_nonce = read_bytes(fd, signed_nonce_len);
    if (!signed_nonce)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }

    server_cert_len_buf = read_bytes(fd, INT_BYTES);
    if (!server_cert_len_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    uint64_t server_cert_len = bytes_to_int(server_cert_len_buf);
    if (server_cert_len == 0 || server_cert_len > TSSH_MAX_CERT_LEN)
    {
        rc = SESSION_ERR_PROTO;
        goto fail;
    }
    server_cert_buf = read_bytes(fd, server_cert_len);
    if (!server_cert_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }

    server_cert = load_cert_bytes(server_cert_buf, server_cert_len);
    if (!server_cert || !verify_server_cert(server_cert, ca_path))
    {
        fprintf(stderr, "server cert not verified\n");
        rc = SESSION_ERR_AUTH;
        goto fail;
    }
    printf("Verified Server Cert\n");

    if (!verify_message_pss(server_cert, signed_nonce, signed_nonce_len, nonce, nonce_len))
    {
        fprintf(stderr, "signed message not verified\n");
        rc = SESSION_ERR_AUTH;
        goto fail;
    }
    printf("Verified Signed Nonce\n");

    server_pub = X509_get_pubkey(server_cert);
    if (!server_pub)
    {
        rc = SESSION_ERR_CRYPTO;
        goto fail;
    }

    unsigned char session_key[SESSION_KEY_LEN];
    if (generate_session_key(session_key) < 0)
    {
        rc = SESSION_ERR_CRYPTO;
        goto fail;
    }
    size_t sym_key_len;
    sym_key = rsa_encrypt_block(server_pub, session_key, sizeof(session_key), &sym_key_len, 1);
    if (!sym_key)
    {
        rc = SESSION_ERR_CRYPTO;
        goto fail;
    }
    if (send_int(fd, sym_key_len) < 0 || send_all(fd, sym_key, sym_key_len) < 0)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }

    s->fd = fd;
    memcpy(s->key, session_key, SESSION_KEY_LEN);
    s->established = 1;
    printf("Finished Session Handshake!\n");

fail:
    free(signed_nonce_len_buf);
    free(signed_nonce);
    free(server_cert_len_buf);
    free(server_cert_buf);
    free(sym_key);
    X509_free(server_cert);
    EVP_PKEY_free(server_pub);
    return rc;
}

/* Server side. priv = server RSA private key, cert_path = server's X.509
 * cert file. Runs: receive nonce → RSA-PSS-sign it, send sig + cert →
 * receive and unwrap the client's session key.
 * Same single-exit cleanup discipline as session_connect. */
int session_accept(session_t *s, int fd, EVP_PKEY *priv, const char *cert_path)
{
    int rc = SESSION_OK;
    unsigned char *nonce_len_buf = NULL;
    unsigned char *nonce = NULL;
    unsigned char *signed_nonce = NULL;
    unsigned char *cert_data = NULL;
    unsigned char *symkey_len_buf = NULL;
    unsigned char *symkey_buf = NULL;
    unsigned char *key_buf = NULL;
    FILE *cert_fp = NULL;

    nonce_len_buf = read_bytes(fd, INT_BYTES);
    if (!nonce_len_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    uint64_t nonce_len = bytes_to_int(nonce_len_buf);
    if (nonce_len == 0 || nonce_len > TSSH_MAX_NONCE_LEN)
    {
        rc = SESSION_ERR_PROTO;
        goto fail;
    }

    nonce = read_bytes(fd, nonce_len);
    if (!nonce)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    size_t signed_len;
    signed_nonce = sign_message_pss(priv, nonce, nonce_len, &signed_len);
    if (!signed_nonce)
    {
        rc = SESSION_ERR_CRYPTO;
        goto fail;
    }

    if (send_int(fd, signed_len) < 0 || send_all(fd, signed_nonce, signed_len) < 0)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }

    cert_fp = fopen(cert_path, "rb");
    if (!cert_fp)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    fseek(cert_fp, 0, SEEK_END);
    uint64_t cert_size = ftell(cert_fp);
    fseek(cert_fp, 0, SEEK_SET);

    cert_data = malloc(cert_size);
    if (!cert_data)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    fread(cert_data, 1, cert_size, cert_fp);
    fclose(cert_fp);
    cert_fp = NULL;

    if (send_int(fd, cert_size) < 0 || send_all(fd, cert_data, cert_size) < 0)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    printf("Finished Authentication!\n");

    symkey_len_buf = read_bytes(fd, INT_BYTES);
    if (!symkey_len_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    uint64_t symkey_len = bytes_to_int(symkey_len_buf);
    if (symkey_len != RSA_KEY_BYTES)
    {
        rc = SESSION_ERR_PROTO;
        goto fail;
    }

    symkey_buf = read_bytes(fd, symkey_len);
    if (!symkey_buf)
    {
        rc = SESSION_ERR_IO;
        goto fail;
    }
    size_t session_key_len = 0;
    key_buf = rsa_decrypt_block(priv, symkey_buf, symkey_len, &session_key_len, 1);
    if (!key_buf || session_key_len != SESSION_KEY_LEN)
    {
        fprintf(stderr, "Session Key handshake failed!\n");
        rc = SESSION_ERR_CRYPTO;
        goto fail;
    }
    memcpy(s->key, key_buf, SESSION_KEY_LEN);
    s->fd = fd;
    s->established = 1;
    printf("Finished Session Key Handshake!\n");

fail:
    if (cert_fp)
        fclose(cert_fp);
    free(nonce_len_buf);
    free(nonce);
    free(signed_nonce);
    free(cert_data);
    free(symkey_len_buf);
    free(symkey_buf);
    free(key_buf);
    return rc;
}

/* --- Traffic (only valid after handshake) -------------------------------- */

/* Encrypt buf with the session key, prepend 4-byte BE length, write all.
 * len > SESSION_MAX_FRAME → SESSION_ERR_TOOBIG (nothing written).
 * Handles partial writes internally (loops until whole frame sent). */
int session_send(session_t *s, const uint8_t *buf, uint32_t len)
{
    if (!s->established)
    {
        fprintf(stderr, "Server-Client Handshake has not been done!\n");
        return SESSION_ERR_PROTO;
    }
    if (len > SESSION_MAX_FRAME)
        return SESSION_ERR_TOOBIG;
    size_t enc_block;
    unsigned char *message = session_encrypt(s->key, buf, len, &enc_block);
    if (!message)
        return SESSION_ERR_CRYPTO;
    if (send_int(s->fd, enc_block) < 0 || send_all(s->fd, message, enc_block) < 0)
    {
        free(message);
        return SESSION_ERR_IO;
    }
    free(message);
    return SESSION_OK;
}

/* Read one frame: 4-byte BE length, then exactly that many ciphertext
 * bytes; decrypt into buf. On entry *len = capacity of buf; on success
 * *len = plaintext length. Advertised length > SESSION_MAX_FRAME →
 * SESSION_ERR_TOOBIG (connection must then be closed — stream is no
 * longer in sync). Handles short reads internally. */
int session_recv(session_t *s, uint8_t *buf, uint32_t *len)
{
    if (!s->established)
    {
        fprintf(stderr, "Server-Client Handshake has not been done!\n");
        return SESSION_ERR_PROTO;
    }
    unsigned char *len_buf = read_bytes(s->fd, INT_BYTES);
    if (!len_buf)
        return SESSION_ERR_IO;
    uint64_t token_len = bytes_to_int(len_buf);
    free(len_buf);

    if (token_len > SESSION_MAX_FRAME)
        return SESSION_ERR_TOOBIG;

    unsigned char *token = read_bytes(s->fd, token_len);
    if (!token)
        return SESSION_ERR_IO;
    size_t plain_len;
    unsigned char *plain = session_decrypt(s->key, token, token_len, &plain_len);
    free(token);
    if (!plain)
        return SESSION_ERR_CRYPTO;

    if (plain_len > *len)
    {
        free(plain);
        return SESSION_ERR_TOOBIG;
    }
    memcpy(buf, plain, plain_len);
    *len = (uint32_t)plain_len;
    free(plain);
    return SESSION_OK;
}

/* --- Teardown ------------------------------------------------------------ */

/* Zero key material, mark session dead. Does NOT close fd (caller owns it). */
void session_close(session_t *s)
{
    OPENSSL_cleanse(s->key, SESSION_KEY_LEN);
    s->established = 0;
}
