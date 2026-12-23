# Implementation Plan: Hardware-Accelerated Cryptography Layer (ChaCha20-256)

Design and implement a dedicated, memory-efficient, and power-optimal **Cryptography Software Layer** (`src/services/crypto/`) leveraging the **nRF9151 ARM TrustZone CryptoCell-310 (`CC310`)** hardware accelerator via TF-M PSA Crypto, starting with **256-bit ChaCha20 (`ChaCha20-256`)** for upcoming **TCP stream** and **UDP datagram** socket communications.

---

## 1. Why ChaCha20-256 on nRF9151 CryptoCell-310?

1. **True 256-Bit Silicon Acceleration on CC310**:
   - On the nRF9151's ARM CryptoCell-310 hardware block, the AES hardware engine only accelerates 128-bit keys in silicon (256-bit AES falls back to software), whereas **CryptoCell-310 includes dedicated silicon hardware engines for 256-bit ChaCha20 (`PSA_NEED_CC3XX_STREAM_CIPHER_CHACHA20`) and ChaCha20-256-Poly1305 (`PSA_NEED_CC3XX_STREAM_CIPHER_CHACHA20_POLY1305`)**.
2. **Power Optimum ($\mu\text{J}/\text{byte}$)**:
   - TF-M automatically clock-gates `CRYPTOCELL->ENABLE` to `0` when idle ($0\ \mu\text{A}$ quiescent draw) and activates the CC310 DMA engine only during microsecond cipher bursts, returning the Cortex-M33 immediately to low-power `WFI` sleep.
   - Secure world debug logging (`CONFIG_TFM_LOG_LEVEL_SILENCE=y`) is disabled so `UART1` is not held powered in the Secure domain.
   - Per-packet nonces use a **deterministic 96-bit monotonic construction** (`[32-bit TRNG Session Salt || 64-bit Big-Endian Packet Counter]`), seeding the salt **once** per session from the CC310 hardware TRNG and eliminating per-packet TRNG ring-oscillator energy overhead across $2^{64}$ packets.
3. **Memory Optimum (`24 Bytes` Static Non-Secure RAM, Zero Heap)**:
   - Zero `malloc()` / `k_malloc()` calls in Non-Secure RAM.
   - Raw 256-bit keys live inside TF-M's isolated Secure Partition (`SPE`) and are wiped immediately from Non-Secure stack buffers via volatile `crypto_zeroize()`; Non-Secure application contexts hold only 4-byte `psa_key_id_t` handles (`sizeof(struct crypto_chacha20_ctx) == 24..28` bytes).
   - **In-place processing (`input == output`)** uses a 64-byte stack block (`1` ChaCha20 block) so UDP/TCP socket buffers never require duplicate allocation.

---

## 2. Planned Components & API Surface

### 2.1 Cryptography Service (`src/services/crypto/`)
- **[NEW]** [`crypto_layer.h`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.h) & [`crypto_layer.c`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.c):
  - **Initialization & Hardware Verification:** `crypto_layer_init()`, `crypto_chacha20_selftest()` (IETF RFC 8439 256-bit keystream KAT + in-place round-trip + framed packet seal/open benchmark).
  - **Key & Entropy Management:** `crypto_chacha20_init_ctx()`, `crypto_chacha20_set_key()`, `crypto_chacha20_generate_key()`, `crypto_chacha20_destroy_ctx()`, `crypto_random_bytes()`, `crypto_zeroize()`.
  - **Low-Power Monotonic Nonce Generator:** `crypto_chacha20_next_nonce()`.
  - **One-Shot & In-Place Stream Cipher (UDP / Framed Packets):** `crypto_chacha20_crypt()`.
  - **Wire-Framed Socket Helpers (`[12B Nonce || Ciphertext]`):** `crypto_chacha20_packet_seal()`, `crypto_chacha20_packet_open()`.
  - **Multi-Part Chunked Cipher (Continuous TCP Streams):** `crypto_chacha20_stream_start()`, `crypto_chacha20_stream_update()`, `crypto_chacha20_stream_finish()`, `crypto_chacha20_stream_abort()`.
  - **Authenticated AEAD Extension (`CONFIG_APP_CRYPTO_CHACHA20_POLY1305`):** `crypto_chacha20_poly1305_encrypt()`, `crypto_chacha20_poly1305_decrypt()`.

### 2.2 Build, Partitioning & Kconfig Integration
- **[MODIFY]** [`Kconfig`](file:///d:/Projects/thingy91x/Kconfig): Add `CONFIG_APP_SERVICE_CRYPTO`, `CONFIG_APP_CRYPTO_CHACHA20_POLY1305`, and `CONFIG_APP_CRYPTO_SELFTEST_ON_INIT`.
- **[MODIFY]** [`prj.conf`](file:///d:/Projects/thingy91x/prj.conf): Enable `CONFIG_PSA_CRYPTO_DRIVER_CC3XX=y`, `CONFIG_PSA_WANT_KEY_TYPE_CHACHA20=y`, `CONFIG_PSA_WANT_ALG_STREAM_CIPHER=y`, and lean TF-M SFN buffer tuning.
- **[NEW]** [`sysbuild.conf`](file:///d:/Projects/thingy91x/sysbuild.conf) & [`pm_static.yml`](file:///d:/Projects/thingy91x/pm_static.yml): Preserve 100% factory USB MCUboot DFU slot compatibility (`mcuboot_primary @ 0x30000`, `size 0xD0000`) while aligning the internal TF-M / Non-Secure SPU boundary at `0x48000` (`3 × 32 KB` SPU blocks) for CC310 Secure drivers.
- **[MODIFY]** [`src/app/hw_test/app.c`](file:///d:/Projects/thingy91x/src/app/hw_test/app.c): Expose live `GET_CRYPTO_TEST` JSON diagnostic command.
