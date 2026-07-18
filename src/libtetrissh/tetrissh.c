#include <stdio.h>
#include "libtetrissh/tetrissh.h"
#include "common.h"

/* --- Handshake ----------------------------------------------------------- */

/* Client side. fd = already-connected socket. ca = trusted CA cert used to
 * verify the server's X.509 cert. Runs: send nonce → verify RSA-PSS sig +
 * cert chain → generate session key → send it RSA-OAEP-wrapped.
 * SESSION_ERR_AUTH on forged/self-signed cert or bad signature. */
int session_connect(session_t *s, int fd, const char *ca_path)
{
    unsigned char nonce[32];
    RAND_bytes(nonce, 32);
    size_t nonce_len = sizeof(nonce);

    send_int(fd, nonce_len);
    send_all(fd, nonce, nonce_len);

    unsigned char *signed_nonce_len_buf = read_bytes(fd, INT_BYTES);
    if (!signed_nonce_len_buf)
        return SESSION_ERR_IO;
    uint64_t signed_nonce_len = bytes_to_int(signed_nonce_len_buf);
    unsigned char *signed_nonce = read_bytes(fd, signed_nonce_len);
    if (!signed_nonce)
        return SESSION_ERR_IO;
    unsigned char *server_cert_len_buf = read_bytes(fd, INT_BYTES);
    if (!server_cert_len_buf)
        return SESSION_ERR_IO;
    uint64_t server_cert_len = bytes_to_int(server_cert_len_buf);
    unsigned char *server_cert_buf = read_bytes(fd, server_cert_len);
    if (!server_cert_buf)
        return SESSION_ERR_IO;

    X509 *server_cert = load_cert_bytes(server_cert_buf, server_cert_len);
    if (!verify_server_cert(server_cert, ca_path))
    {
        fprintf(stderr, "server cert not verifed");
        return SESSION_ERR_AUTH;
    }
    printf("Verified Server Cert\n");

    if (!verify_message_pss(server_cert, signed_nonce, signed_nonce_len, nonce, nonce_len))
    {
        fprintf(stderr, "signed message not verified");
        return SESSION_ERR_AUTH;
    }
    printf("Verified Signed Nonce\n");

    free(server_cert_len_buf);
    free(signed_nonce_len_buf);
    free(signed_nonce);
    free(server_cert_buf);

    EVP_PKEY *server_pub = X509_get_pubkey(server_cert);
    X509_free(server_cert);

    unsigned char session_key[SESSION_KEY_LEN];
    generate_session_key(session_key);
    size_t sym_key_len;
    unsigned char *sym_key = rsa_encrypt_block(server_pub, session_key, sizeof(session_key), &sym_key_len, 1);
    send_int(fd, sym_key_len);
    send_all(fd, sym_key, sym_key_len);
    free(sym_key);
    s->fd = fd;
    memcpy(s->key, session_key, SESSION_KEY_LEN);
    s->established = 1;
    printf("Finished Session Handshake!\n");
    return SESSION_OK;
}

/* Server side. priv = server RSA private key, cert = server's X.509 cert.
 * Runs: receive nonce → RSA-PSS-sign it, send sig + cert → receive and
 * unwrap the client's session key. */
int session_accept(session_t *s, int fd, EVP_PKEY *priv, const char *cert_path)
{
    unsigned char *nonce_len_buf = read_bytes(fd, INT_BYTES);
    uint64_t nonce_len = bytes_to_int(nonce_len_buf);
    free(nonce_len_buf);

    unsigned char *nonce = read_bytes(fd, nonce_len);
    size_t signed_len;
    unsigned char *signed_nonce = sign_message_pss(priv, nonce, nonce_len, &signed_len);

    send_int(fd, signed_len);
    send_all(fd, signed_nonce, signed_len);
    free(nonce);

    FILE *cert_fp = fopen(cert_path, "rb");
    fseek(cert_fp, 0, SEEK_END);
    uint64_t cert_size = ftell(cert_fp);
    fseek(cert_fp, 0, SEEK_SET);

    unsigned char *cert_data = malloc(cert_size);
    fread(cert_data, 1, cert_size, cert_fp);
    fclose(cert_fp);

    send_int(fd, cert_size);
    send_all(fd, cert_data, cert_size);
    free(cert_data);
    free(signed_nonce);
    printf("Finished Authentication!\n");

    unsigned char *symkey_len_buf = read_bytes(fd, INT_BYTES);
    uint64_t symkey_len = bytes_to_int(symkey_len_buf);
    free(symkey_len_buf);

    unsigned char *symkey_buf = read_bytes(fd, symkey_len);
    size_t session_key_len = 0;
    unsigned char *key_buf = rsa_decrypt_block(priv, symkey_buf, symkey_len, &session_key_len, 1);
    if (session_key_len != SESSION_KEY_LEN)
    {
        fprintf(stderr, "Session Key handshake failed!\n");
        return SESSION_ERR_CRYPTO;
    }
    memcpy(s->key, key_buf, SESSION_KEY_LEN);
    s->fd = fd;
    s->established = 1;
    free(symkey_buf);
    free(key_buf);
    printf("Finished Session Key Handshake!\n");
    return SESSION_OK;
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
    size_t enc_block;
    if (len > SESSION_MAX_FRAME)
        return SESSION_ERR_TOOBIG;
    unsigned char *message = session_encrypt(s->key, buf, len, &enc_block);
    send_int(s->fd, enc_block);
    send_all(s->fd, message, enc_block);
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