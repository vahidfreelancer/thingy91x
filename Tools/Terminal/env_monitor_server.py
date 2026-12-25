#!/usr/bin/env python3
"""
Thingy:91 X Environmental Monitor TCP Ingestion Server.

Receives ChaCha20-256 encrypted frames from the Thingy:91 X `env_monitor`
firmware, decrypts each payload using the shared 256-bit key (RFC 8439,
initial block counter = 0, matching TF-M PSA `PSA_ALG_STREAM_CIPHER` in
`src/services/crypto/crypto_layer.c`), validates JSON, and appends each
record as a single line (JSON Lines / `.jsonl`) to an output file.

Wire format sent by firmware:
    [4-byte big-endian uint32: packet_len]
    [12-byte RFC 8439 nonce]
    [ciphertext (packet_len - 12 bytes)]

Zero external dependencies (uses a pure-Python RFC 8439 ChaCha20 implementation).

Example:
    python3 Tools/Terminal/env_monitor_server.py \
        --host 0.0.0.0 --port 1200 \
        --output env_monitor_records.jsonl
"""

import argparse
import datetime as dt
import json
import socket
import struct
import sys
import threading
import time
import uuid
from pathlib import Path

DEFAULT_HOST = "0.0.0.0"
DEFAULT_PORT = 1200
DEFAULT_OUTPUT = "env_monitor_records.jsonl"
DEFAULT_SECURITY_LOG = "env_monitor_security.jsonl"
DEFAULT_KEY_HEX = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"

CHACHA20_KEY_SIZE = 32
CHACHA20_NONCE_SIZE = 12
MAX_FRAME_SIZE = 65536
MAX_RAW_PREVIEW = 128


def _rotl32(value: int, shift: int) -> int:
    return ((value << shift) | (value >> (32 - shift))) & 0xFFFFFFFF


def _quarter_round(state: list[int], a: int, b: int, c: int, d: int) -> None:
    state[a] = (state[a] + state[b]) & 0xFFFFFFFF
    state[d] = _rotl32(state[d] ^ state[a], 16)
    state[c] = (state[c] + state[d]) & 0xFFFFFFFF
    state[b] = _rotl32(state[b] ^ state[c], 12)
    state[a] = (state[a] + state[b]) & 0xFFFFFFFF
    state[d] = _rotl32(state[d] ^ state[a], 8)
    state[c] = (state[c] + state[d]) & 0xFFFFFFFF
    state[b] = _rotl32(state[b] ^ state[c], 7)


def _chacha20_block(key: bytes, counter: int, nonce: bytes) -> bytes:
    constants = (0x61707865, 0x3320646E, 0x79622D32, 0x6B206574)
    key_words = struct.unpack("<8I", key)
    nonce_words = struct.unpack("<3I", nonce)

    initial = [
        *constants,
        *key_words,
        counter & 0xFFFFFFFF,
        *nonce_words,
    ]
    working = initial.copy()

    for _ in range(10):
        # Column rounds
        _quarter_round(working, 0, 4, 8, 12)
        _quarter_round(working, 1, 5, 9, 13)
        _quarter_round(working, 2, 6, 10, 14)
        _quarter_round(working, 3, 7, 11, 15)
        # Diagonal rounds
        _quarter_round(working, 0, 5, 10, 15)
        _quarter_round(working, 1, 6, 11, 12)
        _quarter_round(working, 2, 7, 8, 13)
        _quarter_round(working, 3, 4, 9, 14)

    output = [(w + i) & 0xFFFFFFFF for w, i in zip(working, initial)]
    return struct.pack("<16I", *output)


def chacha20_crypt(key: bytes, nonce: bytes, data: bytes, initial_counter: int = 0) -> bytes:
    """RFC 8439 ChaCha20-256 stream cipher (counter=0 matches PSA_ALG_STREAM_CIPHER)."""
    if len(key) != CHACHA20_KEY_SIZE:
        raise ValueError(f"Key must be {CHACHA20_KEY_SIZE} bytes, got {len(key)}")
    if len(nonce) != CHACHA20_NONCE_SIZE:
        raise ValueError(f"Nonce must be {CHACHA20_NONCE_SIZE} bytes, got {len(nonce)}")

    out = bytearray(len(data))
    counter = initial_counter
    for offset in range(0, len(data), 64):
        keystream = _chacha20_block(key, counter, nonce)
        block = data[offset:offset + 64]
        for i, byte in enumerate(block):
            out[offset + i] = byte ^ keystream[i]
        counter = (counter + 1) & 0xFFFFFFFF
    return bytes(out)


def decrypt_packet(key: bytes, packet: bytes) -> bytes:
    """Decrypt a `[12-byte Nonce || Ciphertext]` frame."""
    if len(packet) < CHACHA20_NONCE_SIZE:
        raise ValueError(f"Encrypted packet too short ({len(packet)} bytes)")
    nonce = packet[:CHACHA20_NONCE_SIZE]
    ciphertext = packet[CHACHA20_NONCE_SIZE:]
    return chacha20_crypt(key, nonce, ciphertext, initial_counter=0)


def parse_hex_key(key_hex: str) -> bytes:
    key_hex = key_hex.strip()
    if len(key_hex) != CHACHA20_KEY_SIZE * 2:
        raise ValueError(
            f"Expected {CHACHA20_KEY_SIZE * 2} hex characters for 256-bit key, got {len(key_hex)}"
        )
    return bytes.fromhex(key_hex)


def recv_exact(conn: socket.socket, num_bytes: int) -> bytes | None:
    """Read exactly `num_bytes` from TCP socket, or return None on clean EOF."""
    buf = bytearray()
    while len(buf) < num_bytes:
        chunk = conn.recv(num_bytes - len(buf))
        if not chunk:
            return None if not buf else (_ for _ in ()).throw(EOFError("Truncated frame"))
        buf.extend(chunk)
    return bytes(buf)


def _ascii_preview(data: bytes) -> str:
    clipped = data[:MAX_RAW_PREVIEW]
    return "".join(chr(b) if 32 <= b <= 126 else "." for b in clipped)


def write_jsonl(path: Path, record: dict, lock: threading.Lock) -> None:
    line = json.dumps(record, separators=(",", ":"))
    with lock:
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("a", encoding="utf-8") as fp:
            fp.write(line + "\n")


def log_security_event(
    security_path: Path,
    lock: threading.Lock,
    addr: tuple[str, int],
    connected_mono: float,
    event_type: str,
    reason: str,
    raw_data: bytes = b"",
) -> None:
    event_id = str(uuid.uuid4())
    socket_uptime_sec = round(time.monotonic() - connected_mono, 3)
    received_at = dt.datetime.now(dt.timezone.utc).isoformat()
    resolved_security = str(security_path.resolve())
    entry = {
        "event_id": event_id,
        "received_at_utc": received_at,
        "event_type": event_type,
        "reason": reason,
        "source_ip": addr[0],
        "source_port": addr[1],
        "socket_uptime_sec": socket_uptime_sec,
        "server_file": resolved_security,
        "bytes_received": len(raw_data),
        "raw_hex_preview": raw_data[:MAX_RAW_PREVIEW].hex(),
        "raw_ascii_preview": _ascii_preview(raw_data),
    }
    write_jsonl(security_path, entry, lock)
    print(
        f"[SEC] {received_at} | id={event_id} | type={event_type} | ip={addr[0]}:{addr[1]} "
        f"| socket_uptime={socket_uptime_sec:.3f}s | bytes={len(raw_data)} | reason={reason} "
        f"| file={resolved_security}",
        flush=True,
    )


def handle_client(
    conn: socket.socket,
    addr: tuple[str, int],
    key: bytes,
    output_path: Path,
    security_path: Path,
    file_lock: threading.Lock,
) -> None:
    connected_mono = time.monotonic()
    resolved_output = str(output_path.resolve())
    raw_seen = bytearray()
    valid_packets = 0
    connected_mono = time.monotonic()
    resolved_output = str(output_path.resolve())
    raw_seen = bytearray()
    valid_packets = 0
    try:
        conn.settimeout(15.0)
        while True:
            raw_seen.clear()
            header = bytearray()
            while len(header) < 4:
                chunk = conn.recv(4 - len(header))
                if not chunk:
                    break
                header.extend(chunk)
                raw_seen.extend(chunk)

            if len(header) == 0:
                if valid_packets == 0:
                    log_security_event(
                        security_path, file_lock, addr, connected_mono,
                        "empty_probe", "Client disconnected without sending data"
                    )
                break

            if len(header) < 4:
                log_security_event(
                    security_path, file_lock, addr, connected_mono,
                    "invalid_frame_header",
                    f"Truncated 4-byte header (got {len(header)} bytes)",
                    bytes(raw_seen),
                )
                break

            (frame_len,) = struct.unpack(">I", bytes(header))
            if frame_len < CHACHA20_NONCE_SIZE or frame_len > MAX_FRAME_SIZE:
                # Drain a small sample so HTTP crawlers / scanners show up in the audit preview
                try:
                    conn.settimeout(0.5)
                    extra = conn.recv(MAX_RAW_PREVIEW)
                    raw_seen.extend(extra)
                except OSError:
                    pass
                log_security_event(
                    security_path, file_lock, addr, connected_mono,
                    "invalid_frame_header",
                    f"Invalid frame length {frame_len} (allowed {CHACHA20_NONCE_SIZE}..{MAX_FRAME_SIZE})",
                    bytes(raw_seen),
                )
                break

            packet = bytearray()
            while len(packet) < frame_len:
                chunk = conn.recv(frame_len - len(packet))
                if not chunk:
                    break
                packet.extend(chunk)
                if len(raw_seen) < MAX_RAW_PREVIEW:
                    raw_seen.extend(chunk[:MAX_RAW_PREVIEW - len(raw_seen)])

            if len(packet) < frame_len:
                log_security_event(
                    security_path, file_lock, addr, connected_mono,
                    "truncated_frame",
                    f"Connection closed mid-frame (got {len(packet)}/{frame_len} bytes)",
                    bytes(raw_seen),
                )
                break

            try:
                plaintext = decrypt_packet(key, bytes(packet))
                text = plaintext.decode("utf-8").strip()
                record = json.loads(text)
            except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
                log_security_event(
                    security_path, file_lock, addr, connected_mono,
                    "decrypt_or_json_error",
                    str(exc),
                    bytes(raw_seen),
                )
                break

            if not isinstance(record, dict) or record.get("profile") != "env_monitor":
                log_security_event(
                    security_path, file_lock, addr, connected_mono,
                    "invalid_schema",
                    "Decrypted JSON missing expected profile='env_monitor'",
                    bytes(raw_seen),
                )
                break

            valid_packets += 1
            packet_id = str(uuid.uuid4())
            socket_uptime_sec = round(time.monotonic() - connected_mono, 3)
            packet_id = str(uuid.uuid4())
            socket_uptime_sec = round(time.monotonic() - connected_mono, 3)
            received_at = dt.datetime.now(dt.timezone.utc).isoformat()
            envelope = {
                "packet_id": packet_id,
                "received_at_utc": received_at,
                "source_ip": addr[0],
                "source_port": addr[1],
                "socket_uptime_sec": socket_uptime_sec,
                "server_file": resolved_output,
                "payload": record,
            }

            write_jsonl(output_path, envelope, file_lock)

            seq = record.get("seq", "?")
            att_count = record.get("attitude_count", len(record.get("attitude", [])))
            print(
                f"[OK] {received_at} | id={packet_id} | ip={addr[0]}:{addr[1]} "
                f"| socket_uptime={socket_uptime_sec:.3f}s | seq={seq} "
                f"| attitude_samples={att_count} | bytes={len(plaintext)} "
                f"| file={resolved_output}",
                flush=True,
            )
    except TimeoutError as exc:
        log_security_event(
            security_path, file_lock, addr, connected_mono,
            "timeout", str(exc), bytes(raw_seen)
        )
    except OSError as exc:
        log_security_event(
            security_path, file_lock, addr, connected_mono,
            "socket_error", str(exc), bytes(raw_seen)
        )
    finally:
        conn.close()


def run_selftest() -> int:
    # Matches RFC 8439 / crypto_layer.c KAT: key=0^32, nonce=0^12, counter=0
    expected_prefix = bytes.fromhex("76b8e0ada0f13d90405d6ae55386bd28")
    actual = chacha20_crypt(bytes(32), bytes(12), bytes(16), initial_counter=0)
    if actual != expected_prefix:
        print(f"[FAIL] KAT mismatch: got {actual.hex()}, expected {expected_prefix.hex()}")
        return 1

    key = parse_hex_key(DEFAULT_KEY_HEX)
    sample = b'{"profile":"env_monitor","seq":1,"attitude":[{"t":0,"x":1.2,"y":-0.5,"z":0.1}]}\n'
    nonce = b"\x01\x02\x03\x04\x00\x00\x00\x00\x00\x00\x00\x01"
    packet = nonce + chacha20_crypt(key, nonce, sample, initial_counter=0)
    decrypted = decrypt_packet(key, packet)
    if decrypted != sample:
        print("[FAIL] Round-trip packet decrypt mismatch")
        return 1

    print("[PASS] ChaCha20-256 RFC 8439 KAT & framed packet round-trip passed.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="TCP server that decrypts ChaCha20-256 Thingy:91 X env_monitor JSON frames to JSONL."
    )
    parser.add_argument("--host", default=DEFAULT_HOST, help=f"Bind address (default: {DEFAULT_HOST})")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"TCP port (default: {DEFAULT_PORT})")
    parser.add_argument(
        "--output",
        default=DEFAULT_OUTPUT,
        help=f"Output JSON Lines file path for valid records (default: {DEFAULT_OUTPUT})",
    )
    parser.add_argument(
        "--security-log",
        default=DEFAULT_SECURITY_LOG,
        help=f"Separate JSON Lines audit log for scans/invalid/trash traffic (default: {DEFAULT_SECURITY_LOG})",
    )
    parser.add_argument(
        "--key",
        default=DEFAULT_KEY_HEX,
        help="256-bit ChaCha20 key as 64 hex chars (must match CONFIG_APP_ENV_MONITOR_CRYPTO_KEY_HEX)",
    )
    parser.add_argument(
        "--selftest",
        action="store_true",
        help="Run built-in RFC 8439 ChaCha20-256 Known-Answer Test and exit",
    )
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()

    try:
        key = parse_hex_key(args.key)
    except ValueError as exc:
        print(f"[ERR] Invalid --key: {exc}", file=sys.stderr)
        return 2

    output_path = Path(args.output)
    security_path = Path(args.security_log)
    file_lock = threading.Lock()

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((args.host, args.port))
        srv.listen(16)
        print(
            f"[LISTENING] {args.host}:{args.port} | ChaCha20-256 "
            f"| data={output_path.resolve()} | security_log={security_path.resolve()}",
            flush=True,
        )
        try:
            while True:
                conn, addr = srv.accept()
                t = threading.Thread(
                    target=handle_client,
                    args=(conn, addr, key, output_path, security_path, file_lock),
                    daemon=True,
                )
                t.start()
        except KeyboardInterrupt:
            print("\n[SHUTDOWN] Stopping env_monitor_server.", flush=True)
            return 0


if __name__ == "__main__":
    raise SystemExit(main())
