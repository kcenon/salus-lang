/* Canonical self-contained FIPS 180-4 SHA-256 & RFC 2104 HMAC-SHA256 helpers
 * shared across compiler/prototype, standalone C99 shims, and kcenon C++20 adapters.
 */
#ifndef SALUS_RT_SHA256_H
#define SALUS_RT_SHA256_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#define SALUS_SHA_CAST(T, expr) (static_cast<T>(expr))
extern "C" {
#else
#define SALUS_SHA_CAST(T, expr) ((T)(expr))
#endif

typedef struct salus_sha256_ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} salus_sha256_ctx;

static inline void salus_sha256_wipe(void* ptr, size_t len) {
    volatile uint8_t* p = SALUS_SHA_CAST(volatile uint8_t*, ptr);
    size_t i = 0;
    if (!p) return;
    for (i = 0; i < len; ++i) p[i] = 0u;
}

static inline uint32_t salus_sha256_rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32u - n));
}

static inline void salus_sha256_transform(salus_sha256_ctx* ctx, const uint8_t block[64]) {
    static const uint32_t kRound[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    int i = 0;
    for (i = 0; i < 16; ++i) {
        w[i] = (SALUS_SHA_CAST(uint32_t, block[i * 4]) << 24) |
               (SALUS_SHA_CAST(uint32_t, block[i * 4 + 1]) << 16) |
               (SALUS_SHA_CAST(uint32_t, block[i * 4 + 2]) << 8) |
               SALUS_SHA_CAST(uint32_t, block[i * 4 + 3]);
    }
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = salus_sha256_rotr32(w[i - 15], 7) ^ salus_sha256_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = salus_sha256_rotr32(w[i - 2], 17) ^ salus_sha256_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (i = 0; i < 64; ++i) {
        uint32_t s1 = salus_sha256_rotr32(e, 6) ^ salus_sha256_rotr32(e, 11) ^ salus_sha256_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + kRound[i] + w[i];
        uint32_t s0 = salus_sha256_rotr32(a, 2) ^ salus_sha256_rotr32(a, 13) ^ salus_sha256_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
    salus_sha256_wipe(w, sizeof(w));
}

static inline void salus_sha256_init(salus_sha256_ctx* ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0u;
    ctx->buflen = 0u;
}

static inline void salus_sha256_update(salus_sha256_ctx* ctx, const uint8_t* data, size_t len) {
    size_t i = 0;
    if (!data || len == 0u) return;
    for (i = 0; i < len; ++i) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64u) {
            salus_sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512u;
            ctx->buflen = 0u;
        }
    }
}

static inline void salus_sha256_final(salus_sha256_ctx* ctx, uint8_t out[32]) {
    int i = 0;
    ctx->bitlen += SALUS_SHA_CAST(uint64_t, ctx->buflen) * 8u;
    ctx->buf[ctx->buflen++] = 0x80u;
    if (ctx->buflen > 56u) {
        while (ctx->buflen < 64u) ctx->buf[ctx->buflen++] = 0u;
        salus_sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0u;
    }
    while (ctx->buflen < 56u) ctx->buf[ctx->buflen++] = 0u;
    for (i = 7; i >= 0; --i) {
        ctx->buf[56 + (7 - i)] = SALUS_SHA_CAST(uint8_t, (ctx->bitlen >> (i * 8)) & 0xFFu);
    }
    salus_sha256_transform(ctx, ctx->buf);
    for (i = 0; i < 8; ++i) {
        out[i * 4]     = SALUS_SHA_CAST(uint8_t, (ctx->state[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = SALUS_SHA_CAST(uint8_t, (ctx->state[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = SALUS_SHA_CAST(uint8_t, (ctx->state[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = SALUS_SHA_CAST(uint8_t, ctx->state[i] & 0xFFu);
    }
    salus_sha256_wipe(ctx, sizeof(*ctx));
}

static inline void salus_sha256_oneshot(const uint8_t* data, size_t len, uint8_t out[32]) {
    salus_sha256_ctx ctx;
    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, data, len);
    salus_sha256_final(&ctx, out);
}

static inline void salus_hmac_sha256(const uint8_t* key, size_t key_len,
                                     const uint8_t* data, size_t data_len,
                                     uint8_t out[32]) {
    uint8_t kblock[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner[32];
    salus_sha256_ctx ctx;
    size_t i = 0;
    memset(kblock, 0, sizeof(kblock));
    if (key && key_len > 64u) {
        salus_sha256_oneshot(key, key_len, kblock);
    } else if (key && key_len > 0u) {
        memcpy(kblock, key, key_len);
    }
    for (i = 0; i < 64u; ++i) {
        ipad[i] = SALUS_SHA_CAST(uint8_t, kblock[i] ^ 0x36u);
        opad[i] = SALUS_SHA_CAST(uint8_t, kblock[i] ^ 0x5cu);
    }
    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, ipad, 64u);
    if (data && data_len > 0u) salus_sha256_update(&ctx, data, data_len);
    salus_sha256_final(&ctx, inner);

    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, opad, 64u);
    salus_sha256_update(&ctx, inner, 32u);
    salus_sha256_final(&ctx, out);

    salus_sha256_wipe(kblock, sizeof(kblock));
    salus_sha256_wipe(ipad, sizeof(ipad));
    salus_sha256_wipe(opad, sizeof(opad));
    salus_sha256_wipe(inner, sizeof(inner));
}

static inline void salus_hmac_sha256_domain(const uint8_t* key, size_t key_len,
                                            const uint8_t* domain, size_t domain_len,
                                            const uint8_t* data, size_t data_len,
                                            uint8_t out[32]) {
    uint8_t kblock[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner[32];
    const uint8_t sep = 0x1fu;
    salus_sha256_ctx ctx;
    size_t i = 0;
    memset(kblock, 0, sizeof(kblock));
    if (key && key_len > 64u) {
        salus_sha256_oneshot(key, key_len, kblock);
    } else if (key && key_len > 0u) {
        memcpy(kblock, key, key_len);
    }
    for (i = 0; i < 64u; ++i) {
        ipad[i] = SALUS_SHA_CAST(uint8_t, kblock[i] ^ 0x36u);
        opad[i] = SALUS_SHA_CAST(uint8_t, kblock[i] ^ 0x5cu);
    }
    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, ipad, 64u);
    if (domain && domain_len > 0u) salus_sha256_update(&ctx, domain, domain_len);
    salus_sha256_update(&ctx, &sep, 1u);
    if (data && data_len > 0u) salus_sha256_update(&ctx, data, data_len);
    salus_sha256_final(&ctx, inner);

    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, opad, 64u);
    salus_sha256_update(&ctx, inner, 32u);
    salus_sha256_final(&ctx, out);

    salus_sha256_wipe(kblock, sizeof(kblock));
    salus_sha256_wipe(ipad, sizeof(ipad));
    salus_sha256_wipe(opad, sizeof(opad));
    salus_sha256_wipe(inner, sizeof(inner));
}

static inline void salus_sha256_to_hex(const uint8_t* bytes, size_t len, char* out_hex) {
    static const char kHex[] = "0123456789abcdef";
    size_t i = 0;
    if (!out_hex) return;
    for (i = 0; i < len; ++i) {
        out_hex[i * 2u] = kHex[(bytes[i] >> 4) & 0x0Fu];
        out_hex[i * 2u + 1u] = kHex[bytes[i] & 0x0Fu];
    }
    out_hex[len * 2u] = '\0';
}

static inline int salus_sha256_hex_nibble(char ch) {
    if (ch >= '0' && ch <= '9') return SALUS_SHA_CAST(int, ch - '0');
    if (ch >= 'a' && ch <= 'f') return 10 + SALUS_SHA_CAST(int, ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + SALUS_SHA_CAST(int, ch - 'A');
    return -1;
}

static inline int salus_sha256_from_hex(const char* hex, size_t hex_len, uint8_t* out_bytes, size_t out_len) {
    size_t i = 0;
    if (!hex || !out_bytes || (hex_len != out_len * 2u)) return 0;
    for (i = 0; i < out_len; ++i) {
        int hi = salus_sha256_hex_nibble(hex[i * 2u]);
        int lo = salus_sha256_hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return 0;
        out_bytes[i] = SALUS_SHA_CAST(
            uint8_t, (SALUS_SHA_CAST(unsigned int, hi) << 4) | SALUS_SHA_CAST(unsigned int, lo));
    }
    return 1;
}

static inline int salus_sha256_ct_eq(const void* a, const void* b, size_t len) {
    const volatile uint8_t* pa = SALUS_SHA_CAST(const volatile uint8_t*, a);
    const volatile uint8_t* pb = SALUS_SHA_CAST(const volatile uint8_t*, b);
    uint8_t diff = 0u;
    size_t i = 0;
    if (!pa || !pb) return 0;
    for (i = 0; i < len; ++i) diff = SALUS_SHA_CAST(uint8_t, diff | SALUS_SHA_CAST(uint8_t, pa[i] ^ pb[i]));
    return diff == 0u ? 1 : 0;
}

#undef SALUS_SHA_CAST

#ifdef __cplusplus
}
#endif

#endif
