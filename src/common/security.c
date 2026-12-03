#include "security.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

static void to_hex(const unsigned char *in, size_t n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[in[i] >> 4];
        out[2 * i + 1] = hx[in[i] & 15];
    }
    out[2 * n] = '\0';
}

static int from_hex(const char *in, unsigned char *out, size_t max)
{
    size_t n = strlen(in);
    if (n % 2 || n / 2 > max)
        return -1;
    for (size_t i = 0; i < n / 2; i++) {
        unsigned v;
        if (sscanf(in + 2 * i, "%2x", &v) != 1)
            return -1;
        out[i] = (unsigned char)v;
    }
    return (int)(n / 2);
}

int random_hex(char *out, size_t nbytes)
{
    unsigned char raw[64];
    if (nbytes > sizeof raw || RAND_bytes(raw, (int)nbytes) != 1)
        return -1;
    to_hex(raw, nbytes, out);
    return 0;
}

void sha256_hex(const char *s, char out[65])
{
    unsigned char d[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)s, strlen(s), d);
    to_hex(d, sizeof d, out);
}

static int derive(const char *pw, const unsigned char *salt, int saltlen, int iter,
                  unsigned char out[32])
{
    return PKCS5_PBKDF2_HMAC(pw, (int)strlen(pw), salt, saltlen, iter,
                             EVP_sha256(), 32, out) == 1 ? 0 : -1;
}

int password_hash(const char *password, char out[RS_HASH_MAX])
{
    unsigned char salt[16], dk[32];
    char salt_hex[33], dk_hex[65];
    if (RAND_bytes(salt, sizeof salt) != 1)
        return -1;
    if (derive(password, salt, sizeof salt, RS_PBKDF2_ITER, dk) != 0)
        return -1;
    to_hex(salt, sizeof salt, salt_hex);
    to_hex(dk, sizeof dk, dk_hex);
    snprintf(out, RS_HASH_MAX, "pbkdf2_sha256$%d$%s$%s", RS_PBKDF2_ITER, salt_hex, dk_hex);
    return 0;
}

int password_verify(const char *password, const char *stored)
{
    char copy[RS_HASH_MAX];
    if (!stored || strlen(stored) >= sizeof copy)
        return 0;
    strcpy(copy, stored);

    char *save = NULL;
    char *alg = strtok_r(copy, "$", &save);
    char *it = strtok_r(NULL, "$", &save);
    char *salt_hex = strtok_r(NULL, "$", &save);
    char *hash_hex = strtok_r(NULL, "$", &save);
    if (!alg || !it || !salt_hex || !hash_hex || strcmp(alg, "pbkdf2_sha256") != 0)
        return 0;

    int iter = atoi(it);
    unsigned char salt[64], expect[32], got[32];
    int sl = from_hex(salt_hex, salt, sizeof salt);
    if (iter < 1000 || sl <= 0 || from_hex(hash_hex, expect, sizeof expect) != 32)
        return 0;
    if (derive(password, salt, sl, iter, got) != 0)
        return 0;
    return CRYPTO_memcmp(got, expect, sizeof got) == 0;
}

int password_acceptable(const char *pw)
{
    size_t n = strlen(pw);
    int alpha = 0, digit = 0;
    if (n < 8 || n > 128)
        return 0;
    for (const char *p = pw; *p; p++) {
        if (isalpha((unsigned char)*p)) alpha = 1;
        if (isdigit((unsigned char)*p)) digit = 1;
    }
    return alpha && digit;
}
