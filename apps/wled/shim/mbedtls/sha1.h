// SHA-1 for WLED's device id (a small implementation in the glue, arduino.cpp)
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint32_t h[5]; uint64_t bits; uint8_t buf[64]; uint32_t len; } mbedtls_sha1_context;
extern "C" {
void mbedtls_sha1_init(mbedtls_sha1_context *c);
void mbedtls_sha1_free(mbedtls_sha1_context *c);
int mbedtls_sha1_starts_ret(mbedtls_sha1_context *c);
int mbedtls_sha1_update_ret(mbedtls_sha1_context *c, const unsigned char *in, size_t len);
int mbedtls_sha1_finish_ret(mbedtls_sha1_context *c, unsigned char out[20]);
}
