#ifndef LIBTETRISAUTH_PROVISION_H
#define LIBTETRISAUTH_PROVISION_H

#include <stddef.h>

int auth_secret_load(const char *root, unsigned char *out, size_t outlen);

#endif /* LIBTETRISAUTH_PROVISION_H */
