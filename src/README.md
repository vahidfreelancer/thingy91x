# Nordic Thingy:91 X Modular Firmware Architecture (`src/`)

## Layered Directory Structure

- `src/app/`: Entry point (`main.c`), shared profile interface (`app.h`), centralized Kconfig-backed thread/timing definitions (`app_config.h`), and deployment profiles selected via `CONFIG_APP_PROFILE_<NAME>`:
  - `hw_test/`: Command-responsive TCP diagnostic suite with 60s inactivity deep sleep.
  - `asset_tracker/`: Low-power LTE-M, Wi-Fi LBS, 9-DOF EKF fusion, and impact/tamper alerting.
  - `autopilot/`: Real-time cooperative (`priority -10`) 50 Hz IMU/magnetometer EKF attitude loop.
  - `env_monitor/`: Ultra-low-power BME688 environmental sensing & device PM sleep scheduling.
  - `travel_history/`: 1 Hz GNSS + Kalman attitude logger to LittleFS non-volatile storage.
  - `hello_world/`: Minimal workqueue-driven baseline diagnostic profile.
- `src/services/`:
  - `events/`: NCS `app_event_manager` bus backed by a static `k_mem_slab` allocator (`app_button_event`, `app_sensor_alert_event`, `app_network_event`).
  - `fusion/`: 9-DOF AHRS service wrapping the 7-state Jacobian EKF with tilt-compensated BMM350 compass heading.
  - `storage/`: LittleFS non-volatile storage service (`littlefs_storage` Partition Manager integration).
  - `crypto/`: Memory-efficient, power-optimal Cryptography Software Layer (`crypto_layer`) accelerated by nRF9151 ARM TrustZone CryptoCell-310 via TF-M PSA (ChaCha20-256 stream, in-place, and framed TCP/UDP socket packets + optional ChaCha20-Poly1305 AEAD).
- `src/platform/drivers/`: Hardware Abstraction Layer (HAL) drivers for BME688 (`environment`), BMM350 (`magnetometer`), ADXL367 (`high_g`), BMI270 (`imu`), nPM1300 (`pmic`), PWM/GPIO RGB LEDs (`led`), debounced GPIO buttons (`buttons`), nRF7002 (`wifi_scan`), and nRF9151 (`cellular`, `gnss`).
- `src/libraries/`: Standalone math (`matrix`, `quaternion`) and estimation (`ekf`, `kalman`, `attitude`) libraries.
- `src/configs/`: Optional Kconfig overlays (`development.conf`, `production.conf`, `testing.conf`, `travel_history.conf`).
