/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 ImDella
 */
#ifndef SW2_SHA256_H
#define SW2_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buf_len;
} Sha256Ctx;

#define sha256_init    ov_sha256_init
#define sha256_update  ov_sha256_update
#define sha256_final   ov_sha256_final
#define sha256_oneshot ov_sha256_oneshot

#ifdef __cplusplus
extern "C" {
#endif
void sha256_init(Sha256Ctx *ctx);
void sha256_update(Sha256Ctx *ctx, const void *data, size_t len);
void sha256_final(Sha256Ctx *ctx, uint8_t out_hash[32]);
void sha256_oneshot(const void *data, size_t len, uint8_t out_hash[32]);

#ifdef __cplusplus
}
#endif
#endif /* SW2_SHA256_H */
