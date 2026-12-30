#ifndef CRYPTO_LAYER_H
#define CRYPTO_LAYER_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <psa/crypto.h>

#if defined(CONFIG_PSA_NEED_CC3XX_STREAM_CIPHER_CHACHA20) && !defined(CONFIG_TFM_PROFILE_TYPE_MINIMAL)
#define CRYPTO_LAYER_USE_PSA_CC3XX 1
#else
#define CRYPTO_LAYER_USE_PSA_CC3XX 0
#include <ocrypto_chacha20.h>
#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
#include <ocrypto_chacha20_poly1305.h>
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file crypto_layer.h
 * @brief Memory-Efficient & Power-Optimal Hardware-Accelerated Cryptography Layer
 *        for Nordic Thingy:91 X (nRF9151 ARM TrustZone CryptoCell-310 via TF-M PSA).
 *
 * Step 1 implements 256-bit ChaCha20 (RFC 8439) in three zero-heap modes tailored
 * for upcoming TCP stream and UDP datagram socket communications:
 *   1. One-shot & in-place buffer encryption/decryption (zero duplicate packet buffer).
 *   2. Self-framing socket packet seal/open ([12-byte Nonce || Ciphertext]) with a
 *      deterministic low-power monotonic nonce generator (zero per-packet TRNG wakeups).
 *   3. Multi-part chunked streaming encryption/decryption for continuous TCP streams.
 *   4. Optional ChaCha20-256-Poly1305 AEAD (128-bit MAC tag + AAD header authentication).
 */

#define CRYPTO_CHACHA20_KEY_SIZE        32U  /**< 256-bit ChaCha20 key size in bytes */
#define CRYPTO_CHACHA20_KEY_BITS        256U /**< 256-bit ChaCha20 key size in bits */
#define CRYPTO_CHACHA20_NONCE_SIZE      12U  /**< 96-bit RFC 8439 nonce size in bytes */
#define CRYPTO_CHACHA20_BLOCK_SIZE      64U  /**< 512-bit internal ChaCha20 state block */
#define CRYPTO_CHACHA20_POLY1305_TAG    16U  /**< 128-bit Poly1305 authentication tag */

/** Wire overhead added by crypto_chacha20_packet_seal() (12-byte prepended nonce) */
#define CRYPTO_CHACHA20_PACKET_OVERHEAD CRYPTO_CHACHA20_NONCE_SIZE

/**
 * @brief Compact ChaCha20-256 session context (24 bytes, stack/static allocatable).
 *
 * Raw 256-bit key material is isolated inside TF-M Secure Partition RAM and never
 * retained in Non-Secure application memory; only the opaque PSA key handle is stored.
 */
struct crypto_chacha20_ctx {
#if CRYPTO_LAYER_USE_PSA_CC3XX
    psa_key_id_t stream_key_id; /**< TF-M Secure key handle for PSA_ALG_STREAM_CIPHER */
#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
    psa_key_id_t aead_key_id;   /**< TF-M Secure key handle for PSA_ALG_CHACHA20_POLY1305 */
#endif
#else
    uint8_t key[CRYPTO_CHACHA20_KEY_SIZE]; /**< 256-bit ChaCha20 key (wiped on destroy_ctx) */
#endif
    uint32_t nonce_salt;        /**< 32-bit random session salt seeded once from CC310 TRNG */
    uint64_t tx_counter;        /**< 64-bit monotonic packet counter (zero TRNG draw per packet) */
    bool key_loaded;            /**< True when valid 256-bit key is active */
};

/**
 * @brief Streaming ChaCha20-256 state for chunked TCP socket transmission/reception.
 */
struct crypto_chacha20_stream {
#if CRYPTO_LAYER_USE_PSA_CC3XX
    psa_cipher_operation_t op;  /**< Underlying PSA multi-part cipher operation handle */
#else
    ocrypto_chacha20_ctx op;    /**< Nordic Oberon ARMv8-M incremental ChaCha20-256 state */
#endif
    bool active;                /**< True while stream operation is open */
};

/**
 * @brief Diagnostic benchmark and hardware verification metrics.
 */
struct crypto_chacha20_diag {
    bool kat_passed;            /**< True if RFC 8439 Sec 2.4.2 256-bit KAT matched bit-for-bit */
    bool inplace_passed;        /**< True if in-place encrypt/decrypt round-trip succeeded */
    bool packet_passed;         /**< True if TCP/UDP framed packet seal/open succeeded */
    uint32_t elapsed_us;        /**< Execution time in microseconds on nRF9151 CC310 */
    bool hw_cc310_active;       /**< True when CryptoCell-310 hardware driver is enabled */
};

/**
 * @brief Initialize the nRF9151 PSA / CryptoCell-310 Cryptography Layer (idempotent).
 *
 * Initializes the TF-M PSA Crypto subsystem (which keeps CryptoCell-310 clock-gated
 * when idle for minimal quiescent current) and optionally runs the RFC 8439 self-test.
 *
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_layer_init(void);

/**
 * @brief Securely wipe sensitive stack/RAM buffers against compiler dead-store elimination.
 *
 * @param buf Pointer to memory buffer to zeroize.
 * @param len Number of bytes to wipe.
 */
void crypto_zeroize(void *buf, size_t len);

/**
 * @brief Generate cryptographically secure random bytes from nRF9151 CC310 hardware TRNG.
 *
 * @param buf Destination buffer.
 * @param len Number of random bytes requested.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_random_bytes(uint8_t *buf, size_t len);

/**
 * @brief Initialize an empty ChaCha20-256 session context.
 *
 * @param ctx Pointer to context structure.
 * @return 0 on success, -EINVAL if ctx is NULL.
 */
int crypto_chacha20_init_ctx(struct crypto_chacha20_ctx *ctx);

/**
 * @brief Load a 256-bit (32-byte) ChaCha20 key into TF-M Secure Key Storage.
 *
 * Replaces any previously loaded key in @p ctx, seeds a fresh 32-bit random nonce
 * salt from hardware TRNG, and resets the 64-bit monotonic packet counter to 0.
 * Caller should call crypto_zeroize() on its local @p key buffer immediately after.
 *
 * @param ctx Pointer to initialized session context.
 * @param key 32-byte (256-bit) raw ChaCha20 key.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_set_key(struct crypto_chacha20_ctx *ctx,
                            const uint8_t key[CRYPTO_CHACHA20_KEY_SIZE]);

/**
 * @brief Generate a fresh random 256-bit ChaCha20 key inside TF-M using CC310 TRNG.
 *
 * @param ctx Pointer to initialized session context.
 * @param exported_key Optional 32-byte output buffer to receive raw key bytes for key
 *                     exchange, or NULL to keep the key strictly non-exportable inside TF-M.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_generate_key(struct crypto_chacha20_ctx *ctx,
                                 uint8_t *exported_key);

/**
 * @brief Destroy TF-M key handles and zeroize all session state in @p ctx.
 *
 * @param ctx Pointer to session context.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_destroy_ctx(struct crypto_chacha20_ctx *ctx);

/**
 * @brief Derive the next unique 96-bit (12-byte) packet nonce without waking TRNG.
 *
 * Format: [32-bit TRNG session salt || 64-bit big-endian monotonic counter].
 * Prevents per-packet TRNG energy consumption while guaranteeing uniqueness for 2^64 packets.
 *
 * @param ctx Pointer to active session context.
 * @param nonce Output 12-byte nonce buffer.
 * @return 0 on success, -EOVERFLOW if counter exhausted, -EINVAL on bad arguments.
 */
int crypto_chacha20_next_nonce(struct crypto_chacha20_ctx *ctx,
                               uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE]);

/**
 * @brief One-shot ChaCha20-256 stream cipher encrypt/decrypt (supports in-place buffers).
 *
 * Because ChaCha20-256 is a symmetric XOR keystream cipher, encryption and decryption
 * are identical operations given the same 256-bit key and 12-byte nonce (initial block
 * counter = 0 per PSA Crypto specification). Supports `input == output` for zero-copy
 * in-place socket buffer processing.
 *
 * @param ctx Pointer to active session context with loaded 256-bit key.
 * @param nonce 12-byte (96-bit) unique per-message nonce.
 * @param input Input plaintext (or ciphertext) buffer.
 * @param length Payload length in bytes.
 * @param output Output ciphertext (or plaintext) buffer (may equal @p input).
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_crypt(const struct crypto_chacha20_ctx *ctx,
                          const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                          const uint8_t *input,
                          size_t length,
                          uint8_t *output);

/**
 * @brief Seal a payload into a wire-ready UDP/TCP packet: [12-byte Nonce || Ciphertext].
 *
 * Automatically generates a unique monotonic 12-byte nonce, writes it to `packet_out[0..11]`,
 * and encrypts @p plaintext into `packet_out[12 .. 12 + plaintext_len - 1]`.
 *
 * @param ctx Pointer to active session context.
 * @param plaintext Input plaintext payload.
 * @param plaintext_len Length of plaintext in bytes.
 * @param packet_out Destination wire buffer (must be >= plaintext_len + 12 bytes, may not
 *                   overlap plaintext unless `packet_out + 12 == plaintext`).
 * @param packet_cap Capacity of @p packet_out in bytes.
 * @param packet_len Output total framed wire length (`plaintext_len + 12`).
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_packet_seal(struct crypto_chacha20_ctx *ctx,
                                const uint8_t *plaintext,
                                size_t plaintext_len,
                                uint8_t *packet_out,
                                size_t packet_cap,
                                size_t *packet_len);

/**
 * @brief Open a wire-framed UDP/TCP packet: [12-byte Nonce || Ciphertext] -> Plaintext.
 *
 * Extracts the 12-byte nonce prefix and decrypts the remaining payload.
 *
 * @param ctx Pointer to active session context.
 * @param packet_in Incoming wire buffer containing [12-byte Nonce || Ciphertext].
 * @param packet_len Total length of incoming packet (must be >= 12 bytes).
 * @param plaintext_out Output buffer for decrypted plaintext (may equal `packet_in + 12`
 *                      or `packet_in` for zero-extra-buffer in-place socket decoding).
 * @param plaintext_cap Capacity of @p plaintext_out in bytes.
 * @param plaintext_len Output decrypted payload length (`packet_len - 12`).
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_packet_open(const struct crypto_chacha20_ctx *ctx,
                                const uint8_t *packet_in,
                                size_t packet_len,
                                uint8_t *plaintext_out,
                                size_t plaintext_cap,
                                size_t *plaintext_len);

/**
 * @brief Start a multi-part ChaCha20-256 streaming operation for continuous TCP sockets.
 *
 * @param stream Pointer to stream operation state.
 * @param ctx Pointer to active session context.
 * @param nonce 12-byte unique stream session nonce.
 * @param encrypt True for encryption stream, false for decryption stream.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_stream_start(struct crypto_chacha20_stream *stream,
                                 const struct crypto_chacha20_ctx *ctx,
                                 const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                 bool encrypt);

/**
 * @brief Process a chunk of bytes through an active ChaCha20-256 TCP stream (supports in-place).
 *
 * @param stream Pointer to active stream state.
 * @param input Input chunk bytes.
 * @param length Number of input bytes in chunk.
 * @param output Output chunk buffer (may equal @p input).
 * @param output_cap Capacity of @p output buffer (must be >= @p length).
 * @param output_len Output number of processed bytes written.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_stream_update(struct crypto_chacha20_stream *stream,
                                  const uint8_t *input,
                                  size_t length,
                                  uint8_t *output,
                                  size_t output_cap,
                                  size_t *output_len);

/**
 * @brief Finalize and release a multi-part ChaCha20-256 stream operation.
 *
 * @param stream Pointer to active stream state.
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_stream_finish(struct crypto_chacha20_stream *stream);

/**
 * @brief Abort an active multi-part ChaCha20-256 stream operation on socket error/reset.
 *
 * @param stream Pointer to stream state.
 */
void crypto_chacha20_stream_abort(struct crypto_chacha20_stream *stream);

#if defined(CONFIG_APP_CRYPTO_CHACHA20_POLY1305)
/**
 * @brief Authenticated ChaCha20-256-Poly1305 AEAD Encryption (RFC 8439) for tamper-proof packets.
 *
 * @param ctx Pointer to active session context.
 * @param nonce 12-byte unique nonce.
 * @param aad Optional Associated Authenticated Data (e.g. unencrypted UDP/TCP header), or NULL.
 * @param aad_len Length of @p aad in bytes.
 * @param plaintext Input plaintext payload.
 * @param plaintext_len Length of @p plaintext in bytes.
 * @param ciphertext_out Output buffer receiving `[Ciphertext || 16-byte Poly1305 Tag]`.
 * @param ciphertext_cap Capacity of @p ciphertext_out (must be >= `plaintext_len + 16`).
 * @param ciphertext_len Output length written (`plaintext_len + 16`).
 * @return 0 on success, negative POSIX error code on failure.
 */
int crypto_chacha20_poly1305_encrypt(const struct crypto_chacha20_ctx *ctx,
                                     const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                     const uint8_t *aad,
                                     size_t aad_len,
                                     const uint8_t *plaintext,
                                     size_t plaintext_len,
                                     uint8_t *ciphertext_out,
                                     size_t ciphertext_cap,
                                     size_t *ciphertext_len);

/**
 * @brief Authenticated ChaCha20-256-Poly1305 AEAD Decryption & Tag Verification (RFC 8439).
 *
 * Rejects tampered or forged UDP/TCP packets with `-EBADMSG` before exposing plaintext.
 *
 * @param ctx Pointer to active session context.
 * @param nonce 12-byte packet nonce.
 * @param aad Optional Associated Authenticated Data, or NULL.
 * @param aad_len Length of @p aad in bytes.
 * @param ciphertext Input `[Ciphertext || 16-byte Poly1305 Tag]`.
 * @param ciphertext_len Length of @p ciphertext (must be >= 16).
 * @param plaintext_out Output buffer for verified plaintext.
 * @param plaintext_cap Capacity of @p plaintext_out (must be >= `ciphertext_len - 16`).
 * @param plaintext_len Output verified plaintext length.
 * @return 0 on authentic decryption, -EBADMSG if Poly1305 MAC fails, negative errno otherwise.
 */
int crypto_chacha20_poly1305_decrypt(const struct crypto_chacha20_ctx *ctx,
                                     const uint8_t nonce[CRYPTO_CHACHA20_NONCE_SIZE],
                                     const uint8_t *aad,
                                     size_t aad_len,
                                     const uint8_t *ciphertext,
                                     size_t ciphertext_len,
                                     uint8_t *plaintext_out,
                                     size_t plaintext_cap,
                                     size_t *plaintext_len);
#endif /* CONFIG_APP_CRYPTO_CHACHA20_POLY1305 */

/**
 * @brief Execute hardware ChaCha20-256 Known-Answer Self-Test (KAT) & round-trip diagnostics.
 *
 * Verifies the nRF9151 CryptoCell-310 / PSA ChaCha20-256 engine against RFC 8439 test
 * vectors (initial counter = 0), in-place buffer symmetry, and framed socket seal/open.
 *
 * @param diag Optional pointer to populate timing and pass/fail diagnostic metrics.
 * @return 0 if all self-tests pass, negative POSIX error code on failure.
 */
int crypto_chacha20_selftest(struct crypto_chacha20_diag *diag);

#ifdef __cplusplus
}
#endif

#endif /* CRYPTO_LAYER_H */
