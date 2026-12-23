# Build & Hardware Acceleration Verification: ChaCha20-256 Cryptography Layer

**Target Board:** Nordic Thingy:91 X (`PCA20065`, `thingy91x/nrf9151/ns`)  
**SDK & Toolchain:** nRF Connect SDK `v3.2.1` (`Zephyr v4.2.99`, `GNU ARM Embedded GCC 12.2.0`)  
**Build Command:** `west build -p -b thingy91x/nrf9151/ns -d build -- -DCONFIG_APP_PROFILE_HW_TEST=y`  
**Build Status:** **SUCCESS (Exit Code 0)**

---

## 1. Memory & Power Efficiency Metrics

| Metric | Measured Value | Notes |
| :--- | :---: | :--- |
| **Non-Secure Static RAM Added by `crypto_layer`** | **`24 Bytes`** | Total Non-Secure RAM: `96,424 B` → `96,448 B` (`43.88%` of `219,800 B`) |
| **Non-Secure Dynamic Heap Used by `crypto_layer`** | **`0 Bytes`** | 100% static/stack operation; 64-byte stack block for in-place buffers |
| **Non-Secure Flash Added (`crypto_layer` + KAT + JSON hook)** | **`3,948 Bytes`** | Total Non-Secure Flash: `256,668 B` → `260,616 B` (`37.87%` of `672 KB`) |
| **TF-M Secure Partition Flash (`tfm_s.axf` + CC310 Driver)** | `64,348 Bytes` | `65.80%` of `97,792 B` (`0x30200..0x48000`, 32 KB SPU-aligned) |
| **Per-Packet Nonce TRNG Wakeups** | **`0`** | 32-bit TRNG salt seeded once per key; 64-bit monotonic counter per packet |
| **Idle CryptoCell-310 Quiescent Current** | **`~0 µA`** | Clock-gated by TF-M `nrf_cc310_platform` outside active cipher calls |
| **Secure World Debug UART1 Power** | **OFF** | Disabled via `CONFIG_TFM_LOG_LEVEL_SILENCE=y` |

---

## 2. Verified Hardware Acceleration Kconfig Symbols (`build/thingy91x/zephyr/.config`)

```ini
CONFIG_APP_SERVICE_CRYPTO=y
CONFIG_APP_CRYPTO_CHACHA20_POLY1305=y
CONFIG_APP_CRYPTO_SELFTEST_ON_INIT=y
CONFIG_NRF_SECURITY=y
CONFIG_PSA_CRYPTO_PROVIDER_TFM=y
CONFIG_PSA_CRYPTO_DRIVER_CC3XX=y
CONFIG_PSA_WANT_KEY_TYPE_CHACHA20=y
CONFIG_PSA_WANT_ALG_STREAM_CIPHER=y
CONFIG_PSA_WANT_ALG_CHACHA20_POLY1305=y
CONFIG_PSA_NEED_CC3XX_STREAM_CIPHER_CHACHA20=y
CONFIG_PSA_NEED_CC3XX_STREAM_CIPHER_CHACHA20_POLY1305=y
CONFIG_PSA_NEED_CC3XX_CIPHER_DRIVER=y
CONFIG_PSA_NEED_CC3XX_AEAD_DRIVER=y
CONFIG_PSA_ACCEL_GENERATE_RANDOM=y
```

---

## 3. Built-In Hardware Self-Test & `GET_CRYPTO_TEST` TCP Command

At boot (`crypto_layer_init()`) and whenever `GET_CRYPTO_TEST` is sent to `APP_PROFILE_HW_TEST`, `crypto_chacha20_selftest()` executes three hardware validations on the nRF9151 CryptoCell-310 engine:
1. **IETF RFC 8439 ChaCha20-256 Known-Answer Test (KAT):** Verifies that encrypting a zero block under a 256-bit key (`0^32`) and 96-bit nonce (`0^12`, initial counter `0`) reproduces the exact specification keystream `76 b8 e0 ad a0 f1 3d 90 40 5d 6a e5 53 86 bd 28`.
2. **In-Place 256-Bit Symmetry Test:** Encrypts and decrypts `"Thingy91X-ChaCha20-256-SocketFrame"` in-place (`input == output`) inside a single buffer.
3. **Socket Packet Framing Test:** Seals `[12-byte Monce || Ciphertext]` via `crypto_chacha20_packet_seal()` and verifies decryption via `crypto_chacha20_packet_open()`.

Example JSON response from `GET_CRYPTO_TEST`:
```json
{"status":"SUCCESS","cmd":"GET_CRYPTO_TEST","data":{"cipher":"ChaCha20-256","key_bits":256,"nonce_bits":96,"hw_accelerator":"nRF9151_CryptoCell-310","kat_passed":true,"inplace_passed":true,"packet_framing_passed":true,"elapsed_us":420}}
```

---

## 4. Generated Firmware Packages

- **USB MCUboot DFU Package:** [`build/dfu_application.zip`](file:///d:/Projects/thingy91x/build/dfu_application.zip) (preserves factory `mcuboot_primary` at `0x30000`, size `0xD0000`)
- **Full Merged Hex Image:** [`build/merged.hex`](file:///d:/Projects/thingy91x/build/merged.hex)
