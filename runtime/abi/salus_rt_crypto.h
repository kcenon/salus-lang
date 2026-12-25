#ifndef SALUS_RT_CRYPTO_H
#define SALUS_RT_CRYPTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Built-in exception-free C ABI cryptographic primitives backed by Monocypher,
 * SHA-256, and fail-closed OS CSPRNG inside libsalus_rt.a (stdlib/salus/crypto.sal). */

const char* salus_rt_crypto_blake2b_hex_n(const char* data, int64_t len);
const char* salus_rt_crypto_blake2b_hex(const char* data);
const char* salus_rt_crypto_hmac_blake2b_hex_n(const char* key, int64_t key_len,
                                               const char* data, int64_t data_len);
const char* salus_rt_crypto_hmac_blake2b_hex(const char* key, const char* data);

int32_t salus_rt_crypto_ct_eq_n(const char* a, int64_t len_a,
                                const char* b, int64_t len_b);
int32_t salus_rt_crypto_ct_eq(const char* a, const char* b);

const char* salus_rt_crypto_sha256_hex_n(const char* data, int64_t len);
const char* salus_rt_crypto_sha256_hex(const char* data);
const char* salus_rt_crypto_hmac_sha256_hex_n(const char* key, int64_t key_len,
                                              const char* data, int64_t data_len);
const char* salus_rt_crypto_hmac_sha256_hex(const char* key, const char* data);

const char* salus_rt_crypto_random_hex(int32_t num_bytes);
const char* salus_rt_crypto_uuid_v4(void);

const char* salus_rt_crypto_aead_seal_bytes_hex_n(
    const char* key_hex, int64_t key_len,
    const char* nonce_hex, int64_t nonce_len,
    const char* ad, int64_t ad_len,
    const char* pt_hex, int64_t pt_hex_len);
const char* salus_rt_crypto_aead_seal_hex_n(
    const char* key_hex, int64_t key_len,
    const char* nonce_hex, int64_t nonce_len,
    const char* ad, int64_t ad_len,
    const char* pt, int64_t pt_len);
const char* salus_rt_crypto_aead_open_bytes_hex_n(
    const char* key_hex, int64_t key_len,
    const char* nonce_hex, int64_t nonce_len,
    const char* ad, int64_t ad_len,
    const char* sealed_hex, int64_t sealed_len);
const char* salus_rt_crypto_aead_open_str_n(
    const char* key_hex, int64_t key_len,
    const char* nonce_hex, int64_t nonce_len,
    const char* ad, int64_t ad_len,
    const char* sealed_hex, int64_t sealed_len);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_CRYPTO_H */
