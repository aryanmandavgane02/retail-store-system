/* security.h - password hashing and random tokens (OpenSSL libcrypto). */
#ifndef RS_SECURITY_H
#define RS_SECURITY_H

#include <stddef.h>

#define RS_HASH_MAX 160
#define RS_PBKDF2_ITER 120000

/* Produces "pbkdf2_sha256$<iter>$<salt-hex>$<hash-hex>". Returns 0 on success. */
int  password_hash(const char *password, char out[RS_HASH_MAX]);

/* Constant-time check of password against a stored hash. 1 = match. */
int  password_verify(const char *password, const char *stored);

/* Fills out with 2*nbytes hex chars of cryptographically secure randomness. */
int  random_hex(char *out, size_t nbytes);

/* Hex SHA-256 of s (65 bytes incl. NUL). */
void sha256_hex(const char *s, char out[65]);

/* Password policy: 8..128 chars with at least one letter and one digit. */
int  password_acceptable(const char *pw);

#endif
