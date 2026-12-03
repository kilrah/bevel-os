// SHA-256 for WLED's metadata checks: a small implementation in the glue
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint32_t state[8]; uint64_t bits; uint8_t buf[64]; uint32_t len; } mbedtls_sha256_context;
extern "C" {
void mbedtls_sha256_init(mbedtls_sha256_context *c);
void mbedtls_sha256_free(mbedtls_sha256_context *c);
int mbedtls_sha256_starts(mbedtls_sha256_context *c, int is224);
int mbedtls_sha256_update(mbedtls_sha256_context *c, const unsigned char *in, size_t len);
int mbedtls_sha256_finish(mbedtls_sha256_context *c, unsigned char out[32]);
}
