/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* Small streaming digests for checksum tasks and ZIP CRC-32 fields. */

typedef struct md5_ctx {
  uint32_t state[4];
  uint64_t length;
  uint8_t buffer[64];
  size_t used;
} md5_ctx_t;

typedef struct sha256_ctx {
  uint32_t state[8];
  uint64_t length;
  uint8_t buffer[64];
  size_t used;
} sha256_ctx_t;

void md5_init(md5_ctx_t *ctx);
void md5_update(md5_ctx_t *ctx, const void *data, size_t size);
void md5_final(md5_ctx_t *ctx, uint8_t digest[16]);

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const void *data, size_t size);
void sha256_final(sha256_ctx_t *ctx, uint8_t digest[32]);

/* Start with crc = 0; feed the previous result to continue a stream. */
uint32_t crc32_update(uint32_t crc, const void *data, size_t size);

/* Writes 2 * size lowercase hex digits plus a terminator. */
void hash_hex(const uint8_t *digest, size_t size, char *out);
