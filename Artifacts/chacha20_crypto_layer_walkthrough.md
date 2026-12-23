# Walkthrough: nRF9151 CryptoCell-310 Hardware-Accelerated Cryptography Layer (ChaCha20-256)

The modular **Cryptography Software Layer** ([`crypto_layer.h`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.h), [`crypto_layer.c`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.c)) has been implemented under `src/services/crypto/`, backed by the **nRF9151 ARM TrustZone CryptoCell-310 (`CC310`)** hardware accelerator inside TF-M's Secure Processing Environment (`SPE`).

---

## 1. Hardware-Accelerated TrustZone Architecture

```mermaid
flowchart LR
    subgraph NS["Non-Secure Firmware Domain (Zephyr App & Sockets)"]
        SOCK["Future TCP / UDP Socket Layer\n(zsock_send / zsock_sendto)"]
        CL["Cryptography Software Layer\nsrc/services/crypto/crypto_layer.c\n(Zero Heap | 24B Static RAM | In-Place 64B Block)"]
        CTX["struct crypto_chacha20_ctx\nOnly 32-bit psa_key_id_t Handle\n+ 32-bit Salt + 64-bit Counter"]
    end

    subgraph TFM["TF-M Secure Partition (ARMv8-M TrustZone SPE)"]
        KS["Isolated Secure Key Store\n256-bit ChaCha20 Key Material"]
        CC310["nRF9151 CryptoCell-310 Silicon\n• Hardware ChaCha20-256 Engine\n• Hardware Poly1305 MAC Engine\n• Hardware TRNG (Clock-Gated Idle)"]
    end

    SOCK <-->|"Plaintext / Framed Wire Packet"| CL
    CL <--> CTX
    CL ==>|"TF-M PSA IPC Veneer\n(psa_cipher_* / psa_aead_*)"| KS
    KS <==> CC310
```

---

## 2. How to Use `crypto_layer` in Upcoming TCP & UDP Sockets

### Pattern A: UDP Datagrams or Framed TCP Messages (`[12-Byte Nonce || Ciphertext]`)
Uses **zero extra heap**, **zero per-packet TRNG wakeups**, and only **12 bytes** of wire header:

```c
#include "crypto_layer.h"

static struct crypto_chacha20_ctx tx_rx_ctx;

/* 1. Boot / Session Setup */
void socket_crypto_setup(const uint8_t psk[CRYPTO_CHACHA20_KEY_SIZE])
{
    crypto_layer_init();
    crypto_chacha20_init_ctx(&tx_rx_ctx);
    crypto_chacha20_set_key(&tx_rx_ctx, psk);
}

/* 2. Encrypt & Transmit UDP Datagram / Framed TCP Packet */
int send_encrypted_packet(int sock_fd, const uint8_t *payload, size_t payload_len)
{
    uint8_t wire_buf[CRYPTO_CHACHA20_PACKET_OVERHEAD + 256];
    size_t wire_len = 0;

    int err = crypto_chacha20_packet_seal(&tx_rx_ctx, payload, payload_len,
                                          wire_buf, sizeof(wire_buf), &wire_len);
    if (err < 0) {
        return err;
    }
    return zsock_send(sock_fd, wire_buf, wire_len, 0);
}

/* 3. Receive & Decrypt In-Place (Zero Extra Buffer!) */
int recv_encrypted_packet(int sock_fd, uint8_t *rx_buf, size_t rx_cap, size_t *plain_len)
{
    int recved = zsock_recv(sock_fd, rx_buf, rx_cap, 0);
    if (recved < (int)CRYPTO_CHACHA20_PACKET_OVERHEAD) {
        return -EMSGSIZE;
    }
    /* Decrypts directly into rx_buf in-place! */
    return crypto_chacha20_packet_open(&tx_rx_ctx, rx_buf, (size_t)recved,
                                       rx_buf, rx_cap, plain_len);
}
```

### Pattern B: Continuous TCP Byte Stream (Arbitrary-Length Chunked Payload)
```c
struct crypto_chacha20_stream tx_stream;
uint8_t stream_nonce[CRYPTO_CHACHA20_NONCE_SIZE];

crypto_chacha20_next_nonce(&tx_rx_ctx, stream_nonce);
zsock_send(tcp_fd, stream_nonce, sizeof(stream_nonce), 0);

crypto_chacha20_stream_start(&tx_stream, &tx_rx_ctx, stream_nonce, true);
/* Encrypt chunks in-place as they stream out */
size_t out_len = 0;
crypto_chacha20_stream_update(&tx_stream, chunk_buf, chunk_len, chunk_buf, chunk_len, &out_len);
zsock_send(tcp_fd, chunk_buf, out_len, 0);
crypto_chacha20_stream_finish(&tx_stream);
```

---

## 3. Files Added & Modified

- **New Cryptography Service:**
  - [`src/services/crypto/crypto_layer.h`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.h)
  - [`src/services/crypto/crypto_layer.c`](file:///d:/Projects/thingy91x/src/services/crypto/crypto_layer.c)
- **Build, Kconfig & SPU Partition Configuration:**
  - [`Kconfig`](file:///d:/Projects/thingy91x/Kconfig) (`CONFIG_APP_SERVICE_CRYPTO`, `CONFIG_APP_CRYPTO_CHACHA20_POLY1305`, `CONFIG_APP_CRYPTO_SELFTEST_ON_INIT`)
  - [`prj.conf`](file:///d:/Projects/thingy91x/prj.conf) (`CONFIG_PSA_CRYPTO_DRIVER_CC3XX=y`, lean TF-M SFN settings, `CONFIG_TFM_LOG_LEVEL_SILENCE=y`)
  - [`src/services/CMakeLists.txt`](file:///d:/Projects/thingy91x/src/services/CMakeLists.txt)
  - [`sysbuild.conf`](file:///d:/Projects/thingy91x/sysbuild.conf) & [`pm_static.yml`](file:///d:/Projects/thingy91x/pm_static.yml) (factory-DFU-compatible `mcuboot_primary` with 32 KB SPU-aligned TF-M boundary at `0x48000`)
- **Application Integration & Remote Diagnostics:**
  - [`src/app/hw_test/app.c`](file:///d:/Projects/thingy91x/src/app/hw_test/app.c) (`crypto_layer_init()` + `GET_CRYPTO_TEST` TCP JSON command)
  - [`src/app/asset_tracker/app.c`](file:///d:/Projects/thingy91x/src/app/asset_tracker/app.c) (`crypto_layer_init()`)
