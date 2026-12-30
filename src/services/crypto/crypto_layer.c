#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <string.h>
#include "crypto_layer.h"

LOG_MODULE_REGISTER(crypto_layer);

static K_MUTEX_DEFINE(crypto_mutex);
static bool crypto_initialized = false;

#define INPLACE_CHUNK_BYTES CRYPTO_CHACHA20_BLOCK_SIZE

static int psa_status_to_errno(psa_status_t status)
{
    switch (status) {
    case PSA_SUCCESS:
        return 0;
    case PSA_ERROR_INVALID_SIGNATURE:
        return -EBADMSG;
    case PSA_ERROR_INVALID_ARGUMENT:
        return -EINVAL;
    case PSA_ERROR_BUFFER_TOO_SMALL:
        return -ENOBUFS;
    case PSA_ERROR_INSUFFICIENT_MEMORY:
    case PSA_ERROR_INSUFFICIENT_STORAGE:
        return -ENOMEM;
    case PSA_ERROR_INSUFFICIENT_ENTROPY:
        return -EAGAIN;
    case PSA_ERROR_NOT_SUPPORTED:
        return -ENOTSUP;
    case PSA_ERROR_BAD_STATE:
        return -EALREADY;
    default:
        return -EIO;
    }
}

void crypto_zeroize(void *buf, size_t len)
{
    if (!buf || len == 0U) {
        return;
    }

    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len-- > 0U) {
        *p++ = 0U;
    }
}

int crypto_layer_init(void)
{
    k_mutex_lock(&crypto_mutex, K_FOREVER);

    if (crypto_initialized) {
        k_mutex_unlock(&crypto_mutex);
        return 0;
    }

    psa_status_t status = psa_crypto_init();
    if (status != PSA_SUCCESS) {
        int err = psa_status_to_errno(status);
        LOG_ERR("psa_crypto_init failed (psa=%d, err=%d)", (int)status, err);
        k_mutex_unlock(&crypto_mutex);
        return err;
    }

    crypto_initialized = true;
    k_mutex_unlock(&crypto_mutex);

    LOG_INF("nRF9151 Cryptography Layer initialized (ChaCha20-256: %s + CC310 HW TRNG).",
            CRYPTO_LAYER_USE_PSA_CC3XX ? "TF-M CryptoCell-310 PSA" : "Nordic Oberon ARMv8-M");

#if defined(CONFIG_APP_CRYPTO_SELFTEST_ON_INIT)
    struct crypto_chacha20_diag diag = {0};
    int st_err = crypto_chacha20_selftest(&diag);
    if (st_err < 0) {
        LOG_ERR("ChaCha20-256 boot self-test failed (err: %d)", st_err);
        return st_err;
    }
    LOG_INF("ChaCha20-256 KAT & socket framing self-test PASSED (%u us).", diag.elapsed_us);
#endif

    return 0;
}

int crypto_random_bytes(uint8_t *buf, size_t len)
{
    if (!buf || len == 0U) {
        return -EINVAL;
    }

    if (!crypto_initialized) {
        int err = crypto_layer_init();
        if (err < 0) {
            return err;
        }
    }

    psa_status_t status = psa_generate_random(buf, len);
    if (status != PSA_SUCCESS) {
        LOG_ERR("psa_generate_random failed (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }

    return 0;
}

int crypto_chacha20_init_ctx(struct crypto_chacha20_ctx *ctx)
{
    if (!ctx) {
        return -EINVAL;
    }

    memset(ctx, 0, sizeof(*ctx));
#if CRYPTO_LAYER_USE_PSA_CC3XX
    ctx->stream_key_id = PSA_KEY_ID_NULL;
#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
    ctx->aead_key_id = PSA_KEY_ID_NULL;
#endif
#endif
    ctx->key_loaded = false;
    return 0;
}

static void destroy_ctx_keys_unlocked(struct crypto_chacha20_ctx *ctx)
{
#if CRYPTO_LAYER_USE_PSA_CC3XX
    if (ctx->stream_key_id != PSA_KEY_ID_NULL) {
        (void)psa_destroy_key(ctx->stream_key_id);
        ctx->stream_key_id = PSA_KEY_ID_NULL;
    }
#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
    if (ctx->aead_key_id != PSA_KEY_ID_NULL) {
        (void)psa_destroy_key(ctx->aead_key_id);
        ctx->aead_key_id = PSA_KEY_ID_NULL;
    }
#endif
#else
    crypto_zeroize(ctx->key, sizeof(ctx->key));
#endif
    ctx->key_loaded = false;
}

int crypto_chacha20_destroy_ctx(struct crypto_chacha20_ctx *ctx)
{
    if (!ctx) {
        return -EINVAL;
    }

    k_mutex_lock(&crypto_mutex, K_FOREVER);
    destroy_ctx_keys_unlocked(ctx);
    crypto_zeroize(ctx, sizeof(*ctx));
    k_mutex_unlock(&crypto_mutex);

    return 0;
}

static int import_raw_key_pair(struct crypto_chacha20_ctx *ctx,
                               const uint8_t key[CRYPTO_CHACHA20_KEY_SIZE])
{
#if CRYPTO_LAYER_USE_PSA_CC3XX
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_lifetime(&attr, PSA_KEY_LIFETIME_VOLATILE);
    psa_set_key_type(&attr, PSA_KEY_TYPE_CHACHA20);
    psa_set_key_bits(&attr, CRYPTO_CHACHA20_KEY_BITS);
    psa_set_key_algorithm(&attr, PSA_ALG_STREAM_CIPHER);

    psa_status_t status = psa_import_key(&attr, key, CRYPTO_CHACHA20_KEY_SIZE, &ctx->stream_key_id);
    psa_reset_key_attributes(&attr);
    if (status != PSA_SUCCESS) {
        LOG_ERR("Failed to import ChaCha20-256 stream key (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }

#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
    psa_key_attributes_t aead_attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&aead_attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_lifetime(&aead_attr, PSA_KEY_LIFETIME_VOLATILE);
    psa_set_key_type(&aead_attr, PSA_KEY_TYPE_CHACHA20);
    psa_set_key_bits(&aead_attr, CRYPTO_CHACHA20_KEY_BITS);
    psa_set_key_algorithm(&aead_attr, PSA_ALG_CHACHA20_POLY1305);

    status = psa_import_key(&aead_attr, key, CRYPTO_CHACHA20_KEY_SIZE, &ctx->aead_key_id);
    psa_reset_key_attributes(&aead_attr);
    if (status != PSA_SUCCESS) {
        (void)psa_destroy_key(ctx->stream_key_id);
        ctx->stream_key_id = PSA_KEY_ID_NULL;
        LOG_ERR("Failed to import ChaCha20-256 AEAD key (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }
#endif
#else
    memcpy(ctx->key, key, CRYPTO_CHACHA20_KEY_SIZE);
#endif

    /* Seed 32-bit session salt once from CC310 hardware TRNG to avoid per-packet TRNG draw */
    psa_status_t rng_status = psa_generate_random((uint8_t *)&ctx->nonce_salt, sizeof(ctx->nonce_salt));
    if (rng_status != PSA_SUCCESS) {
        destroy_ctx_keys_unlocked(ctx);
        return psa_status_to_errno(rng_status);
    }

    ctx->tx_counter = 0ULL;
    ctx->key_loaded = true;
    return 0;
}

int crypto_chacha20_set_key(struct crypto_chacha20_ctx *ctx,
                            const uint8_t key[CRYPTO_CHACHA20_KEY_SIZE])
{
    if (!ctx || !key) {
        return -EINVAL;
    }

    if (!crypto_initialized) {
        int err = crypto_layer_init();
        if (err < 0) {
            return err;
        }
    }

    k_mutex_lock(&crypto_mutex, K_FOREVER);
    destroy_ctx_keys_unlocked(ctx);
    int err = import_raw_key_pair(ctx, key);
    k_mutex_unlock(&crypto_mutex);

    return err;
}

int crypto_chacha20_generate_key(struct crypto_chacha20_ctx *ctx,
                                 uint8_t *exported_key)
{
    if (!ctx) {
        return -EINVAL;
    }

    if (!crypto_initialized) {
        int err = crypto_layer_init();
        if (err < 0) {
            return err;
        }
    }

    uint8_t temp_key[CRYPTO_CHACHA20_KEY_SIZE];
    psa_status_t status = psa_generate_random(temp_key, sizeof(temp_key));
    if (status != PSA_SUCCESS) {
        crypto_zeroize(temp_key, sizeof(temp_key));
        return psa_status_to_errno(status);
    }

    int err = crypto_chacha20_set_key(ctx, temp_key);
    if (err == 0 && exported_key != NULL) {
        memcpy(exported_key, temp_key, sizeof(temp_key));
    }

    crypto_zeroize(temp_key, sizeof(temp_key));
    return err;
}

int crypto_chacha20_next_nonce(struct crypto_chacha20_ctx *ctx,
                               uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE])
{
    if (!ctx || !nonce || !ctx->key_loaded) {
        return -EINVAL;
    }

    k_mutex_lock(&crypto_mutex, K_FOREVER);
    if (ctx->tx_counter == UINT64_MAX) {
        k_mutex_unlock(&crypto_mutex);
        LOG_ERR("ChaCha20 nonce counter exhausted; rotate session key!");
        return -EOVERFLOW;
    }

    uint32_t salt = ctx->nonce_salt;
    uint64_t counter = ctx->tx_counter++;
    k_mutex_unlock(&crypto_mutex);

    sys_put_be32(salt, &nonce[0]);
    sys_put_be64(counter, &nonce[4]);
    return 0;
}

int crypto_chacha20_stream_start(struct crypto_chacha20_stream *stream,
                                 const struct crypto_chacha20_ctx *ctx,
                                 const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                 bool encrypt)
{
    if (!stream || !ctx || !nonce || !ctx->key_loaded) {
        return -EINVAL;
    }

    stream->active = false;

#if CRYPTO_LAYER_USE_PSA_CC3XX
    stream->op = psa_cipher_operation_init();
    psa_status_t status = encrypt
        ? psa_cipher_encrypt_setup(&stream->op, ctx->stream_key_id, PSA_ALG_STREAM_CIPHER)
        : psa_cipher_decrypt_setup(&stream->op, ctx->stream_key_id, PSA_ALG_STREAM_CIPHER);
    if (status != PSA_SUCCESS) {
        LOG_ERR("psa_cipher_setup failed (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }

    status = psa_cipher_set_iv(&stream->op, nonce, CRYPTO_CHACHA20_NONCE_SIZE);
    if (status != PSA_SUCCESS) {
        (void)psa_cipher_abort(&stream->op);
        LOG_ERR("psa_cipher_set_iv failed (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }
#else
    ARG_UNUSED(encrypt);
    ocrypto_chacha20_init(&stream->op, nonce, CRYPTO_CHACHA20_NONCE_SIZE, ctx->key, 0U);
#endif

    stream->active = true;
    return 0;
}

int crypto_chacha20_stream_update(struct crypto_chacha20_stream *stream,
                                  const uint8_t *input,
                                  size_t length,
                                  uint8_t *output,
                                  size_t output_cap,
                                  size_t *output_len)
{
    if (!stream || !stream->active || (!input && length > 0U) || (!output && length > 0U)) {
        return -EINVAL;
    }
    if (output_cap < length) {
        return -ENOBUFS;
    }
    if (length == 0U) {
        if (output_len) {
            *output_len = 0U;
        }
        return 0;
    }

#if CRYPTO_LAYER_USE_PSA_CC3XX
    if (input == output) {
        uint8_t scratch[INPLACE_CHUNK_BYTES];
        size_t offset = 0U;

        while (offset < length) {
            size_t chunk = length - offset;
            if (chunk > sizeof(scratch)) {
                chunk = sizeof(scratch);
            }

            size_t produced = 0U;
            psa_status_t status = psa_cipher_update(&stream->op,
                                                    input + offset,
                                                    chunk,
                                                    scratch,
                                                    sizeof(scratch),
                                                    &produced);
            if (status != PSA_SUCCESS) {
                crypto_zeroize(scratch, sizeof(scratch));
                crypto_chacha20_stream_abort(stream);
                return psa_status_to_errno(status);
            }

            memcpy(output + offset, scratch, produced);
            offset += chunk;
        }

        crypto_zeroize(scratch, sizeof(scratch));
        if (output_len) {
            *output_len = length;
        }
        return 0;
    }

    size_t produced = 0U;
    psa_status_t status = psa_cipher_update(&stream->op, input, length,
                                            output, output_cap, &produced);
    if (status != PSA_SUCCESS) {
        crypto_chacha20_stream_abort(stream);
        return psa_status_to_errno(status);
    }

    if (output_len) {
        *output_len = produced;
    }
    return 0;
#else
    ocrypto_chacha20_update(&stream->op, output, input, length);
    if (output_len) {
        *output_len = length;
    }
    return 0;
#endif
}

int crypto_chacha20_stream_finish(struct crypto_chacha20_stream *stream)
{
    if (!stream || !stream->active) {
        return -EINVAL;
    }

#if CRYPTO_LAYER_USE_PSA_CC3XX
    uint8_t tail[16];
    size_t tail_len = 0U;
    psa_status_t status = psa_cipher_finish(&stream->op, tail, sizeof(tail), &tail_len);
    stream->active = false;
    crypto_zeroize(tail, sizeof(tail));

    if (status != PSA_SUCCESS) {
        (void)psa_cipher_abort(&stream->op);
        return psa_status_to_errno(status);
    }
    return 0;
#else
    crypto_zeroize(&stream->op, sizeof(stream->op));
    stream->active = false;
    return 0;
#endif
}

void crypto_chacha20_stream_abort(struct crypto_chacha20_stream *stream)
{
    if (stream && stream->active) {
#if CRYPTO_LAYER_USE_PSA_CC3XX
        (void)psa_cipher_abort(&stream->op);
#else
        crypto_zeroize(&stream->op, sizeof(stream->op));
#endif
        stream->active = false;
    }
}

int crypto_chacha20_crypt(const struct crypto_chacha20_ctx *ctx,
                          const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                          const uint8_t *input,
                          size_t length,
                          uint8_t *output)
{
    if (!ctx || !ctx->key_loaded || !nonce || (!input && length > 0U) || (!output && length > 0U)) {
        return -EINVAL;
    }
    if (length == 0U) {
        return 0;
    }

#if CRYPTO_LAYER_USE_PSA_CC3XX
    struct crypto_chacha20_stream stream;
    int err = crypto_chacha20_stream_start(&stream, ctx, nonce, true);
    if (err < 0) {
        return err;
    }

    size_t out_len = 0U;
    err = crypto_chacha20_stream_update(&stream, input, length, output, length, &out_len);
    if (err < 0) {
        return err;
    }

    return crypto_chacha20_stream_finish(&stream);
#else
    ocrypto_chacha20_encode(output, input, length, nonce, CRYPTO_CHACHA20_NONCE_SIZE, ctx->key, 0U);
    return 0;
#endif
}

int crypto_chacha20_packet_seal(struct crypto_chacha20_ctx *ctx,
                                const uint8_t *plaintext,
                                size_t plaintext_len,
                                uint8_t *packet_out,
                                size_t packet_cap,
                                size_t *packet_len)
{
    if (!ctx || !ctx->key_loaded || (!plaintext && plaintext_len > 0U) || !packet_out || !packet_len) {
        return -EINVAL;
    }
    if (packet_cap < plaintext_len + CRYPTO_CHACHA20_PACKET_OVERHEAD) {
        return -ENOBUFS;
    }

    uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE];
    int err = crypto_chacha20_next_nonce(ctx, nonce);
    if (err < 0) {
        return err;
    }

    err = crypto_chacha20_crypt(ctx,
                                nonce,
                                plaintext,
                                plaintext_len,
                                packet_out + CRYPTO_CHACHA20_NONCE_SIZE);
    if (err < 0) {
        crypto_zeroize(nonce, sizeof(nonce));
        return err;
    }

    memcpy(packet_out, nonce, CRYPTO_CHACHA20_NONCE_SIZE);
    *packet_len = plaintext_len + CRYPTO_CHACHA20_PACKET_OVERHEAD;
    return 0;
}

int crypto_chacha20_packet_open(const struct crypto_chacha20_ctx *ctx,
                                const uint8_t *packet_in,
                                size_t packet_len,
                                uint8_t *plaintext_out,
                                size_t plaintext_cap,
                                size_t *plaintext_len)
{
    if (!ctx || !ctx->key_loaded || !packet_in || !plaintext_out || !plaintext_len) {
        return -EINVAL;
    }
    if (packet_len < CRYPTO_CHACHA20_PACKET_OVERHEAD) {
        return -EMSGSIZE;
    }

    size_t body_len = packet_len - CRYPTO_CHACHA20_PACKET_OVERHEAD;
    if (plaintext_cap < body_len) {
        return -ENOBUFS;
    }

    uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE];
    memcpy(nonce, packet_in, CRYPTO_CHACHA20_NONCE_SIZE);

    const uint8_t *ciphertext = packet_in + CRYPTO_CHACHA20_NONCE_SIZE;

    if (plaintext_out == packet_in && body_len > 0U) {
        memmove(plaintext_out, ciphertext, body_len);
        ciphertext = plaintext_out;
    }

    int err = crypto_chacha20_crypt(ctx, nonce, ciphertext, body_len, plaintext_out);
    if (err < 0) {
        return err;
    }

    *plaintext_len = body_len;
    return 0;
}

#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
int crypto_chacha20_poly1305_encrypt(const struct crypto_chacha20_ctx *ctx,
                                     const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                     const uint8_t *aad,
                                     size_t aad_len,
                                     const uint8_t *plaintext,
                                     size_t plaintext_len,
                                     uint8_t *ciphertext_out,
                                     size_t ciphertext_cap,
                                     size_t *ciphertext_len)
{
    if (!ctx || !ctx->key_loaded || !nonce || !ciphertext_out || !ciphertext_len) {
        return -EINVAL;
    }
    if (ciphertext_cap < plaintext_len + CRYPTO_CHACHA20_POLY1305_TAG) {
        return -ENOBUFS;
    }

#if CRYPTO_LAYER_USE_PSA_CC3XX
    psa_status_t status = psa_aead_encrypt(ctx->aead_key_id,
                                           PSA_ALG_CHACHA20_POLY1305,
                                           nonce,
                                           CRYPTO_CHACHA20_NONCE_SIZE,
                                           aad,
                                           aad_len,
                                           plaintext,
                                           plaintext_len,
                                           ciphertext_out,
                                           ciphertext_cap,
                                           ciphertext_len);
    if (status != PSA_SUCCESS) {
        LOG_ERR("psa_aead_encrypt failed (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }
#else
    ocrypto_chacha20_poly1305_encrypt(ciphertext_out + plaintext_len,
                                      ciphertext_out,
                                      plaintext, plaintext_len,
                                      aad, aad_len,
                                      nonce, CRYPTO_CHACHA20_NONCE_SIZE,
                                      ctx->key);
    *ciphertext_len = plaintext_len + CRYPTO_CHACHA20_POLY1305_TAG;
#endif
    return 0;
}

int crypto_chacha20_poly1305_decrypt(const struct crypto_chacha20_ctx *ctx,
                                     const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                     const uint8_t *aad,
                                     size_t aad_len,
                                     const uint8_t *ciphertext,
                                     size_t ciphertext_len,
                                     uint8_t *plaintext_out,
                                     size_t plaintext_cap,
                                     size_t *plaintext_len)
{
    if (!ctx || !ctx->key_loaded || !nonce || !ciphertext || !plaintext_out || !plaintext_len) {
        return -EINVAL;
    }
    if (ciphertext_len < CRYPTO_CHACHA20_POLY1305_TAG) {
        return -EMSGSIZE;
    }

    size_t body_len = ciphertext_len - CRYPTO_CHACHA20_POLY1305_TAG;
    if (plaintext_cap < body_len) {
        return -ENOBUFS;
    }

#if CRYPTO_LAYER_USE_PSA_CC3XX
    psa_status_t status = psa_aead_decrypt(ctx->aead_key_id,
                                           PSA_ALG_CHACHA20_POLY1305,
                                           nonce,
                                           CRYPTO_CHACHA20_NONCE_SIZE,
                                           aad,
                                           aad_len,
                                           ciphertext,
                                           ciphertext_len,
                                           plaintext_out,
                                           plaintext_cap,
                                           plaintext_len);
    if (status != PSA_SUCCESS) {
        LOG_WRN("ChaCha20-Poly1305 authentication/decryption failed (psa=%d)", (int)status);
        return psa_status_to_errno(status);
    }
#else
    int res = ocrypto_chacha20_poly1305_decrypt(ciphertext + body_len,
                                                plaintext_out,
                                                ciphertext, body_len,
                                                aad, aad_len,
                                                nonce, CRYPTO_CHACHA20_NONCE_SIZE,
                                                ctx->key);
    if (res != 0) {
        crypto_zeroize(plaintext_out, body_len);
        LOG_WRN("ChaCha20-Poly1305 authentication tag mismatch!");
        return -EBADMSG;
    }
    *plaintext_len = body_len;
#endif
    return 0;
}
#endif /* CONFIG_APP_CRYPTO_CHACHA20_POLY1305 */

int crypto_chacha20_selftest(struct crypto_chacha20_diag *diag)
{
    static const uint8_t kat_key[CRYPTO_CHACHA20_KEY_SIZE] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f
    };
    static const uint8_t zero_key[CRYPTO_CHACHA20_KEY_SIZE] = {0};
    static const uint8_t zero_nonce[CRYPTO_CHACHA20_NONCE_SIZE] = {0};
    static const uint8_t expected_ks0[16] = {
        0x76, 0xb8, 0xe0, 0xad, 0xa0, 0xf1, 0x3d, 0x90,
        0x40, 0x5d, 0x6a, 0xe5, 0x53, 0x86, 0xbd, 0x28
    };

    if (diag) {
        memset(diag, 0, sizeof(*diag));
        diag->hw_cc310_active = IS_ENABLED(CONFIG_PSA_ACCEL_GENERATE_RANDOM);
    }

    uint32_t start_cyc = k_cycle_get_32();

    struct crypto_chacha20_ctx ctx;
    crypto_chacha20_init_ctx(&ctx);

    int err = crypto_chacha20_set_key(&ctx, zero_key);
    if (err < 0) {
        return err;
    }

    uint8_t buf[64] = {0};
    err = crypto_chacha20_crypt(&ctx, zero_nonce, buf, 16U, buf);
    if (err < 0 || memcmp(buf, expected_ks0, sizeof(expected_ks0)) != 0) {
        crypto_chacha20_destroy_ctx(&ctx);
        LOG_ERR("ChaCha20-256 KAT vector mismatch!");
        return (err < 0) ? err : -EFAULT;
    }
    if (diag) {
        diag->kat_passed = true;
    }

    static const char sample_msg[] = "Thingy91X-ChaCha20-256-SocketFrame";
    const size_t msg_len = sizeof(sample_msg) - 1U;

    err = crypto_chacha20_set_key(&ctx, kat_key);
    if (err < 0) {
        crypto_chacha20_destroy_ctx(&ctx);
        return err;
    }

    uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE];
    err = crypto_chacha20_next_nonce(&ctx, nonce);
    if (err < 0) {
        crypto_chacha20_destroy_ctx(&ctx);
        return err;
    }

    memcpy(buf, sample_msg, msg_len);
    err = crypto_chacha20_crypt(&ctx, nonce, buf, msg_len, buf);
    if (err < 0 || memcmp(buf, sample_msg, msg_len) == 0) {
        crypto_chacha20_destroy_ctx(&ctx);
        return (err < 0) ? err : -EFAULT;
    }

    err = crypto_chacha20_crypt(&ctx, nonce, buf, msg_len, buf);
    if (err < 0 || memcmp(buf, sample_msg, msg_len) != 0) {
        crypto_chacha20_destroy_ctx(&ctx);
        return (err < 0) ? err : -EFAULT;
    }
    if (diag) {
        diag->inplace_passed = true;
    }

    uint8_t wire_pkt[CRYPTO_CHACHA20_PACKET_OVERHEAD + 48];
    uint8_t opened[48] = {0};
    size_t wire_len = 0U;
    size_t opened_len = 0U;

    err = crypto_chacha20_packet_seal(&ctx, (const uint8_t *)sample_msg, msg_len,
                                      wire_pkt, sizeof(wire_pkt), &wire_len);
    if (err < 0 || wire_len != msg_len + CRYPTO_CHACHA20_PACKET_OVERHEAD) {
        crypto_chacha20_destroy_ctx(&ctx);
        return (err < 0) ? err : -EFAULT;
    }

    err = crypto_chacha20_packet_open(&ctx, wire_pkt, wire_len,
                                      opened, sizeof(opened), &opened_len);
    crypto_chacha20_destroy_ctx(&ctx);

    if (err < 0 || opened_len != msg_len || memcmp(opened, sample_msg, msg_len) != 0) {
        return (err < 0) ? err : -EFAULT;
    }

    uint32_t elapsed_cyc = k_cycle_get_32() - start_cyc;
    if (diag) {
        diag->packet_passed = true;
        diag->elapsed_us = k_cyc_to_us_floor32(elapsed_cyc);
    }

    return 0;
}
