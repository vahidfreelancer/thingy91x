# Comprehensive Project Review & Root-Cause Audit Report

**Project:** Nordic Thingy:91 X Firmware Platform (`thingy91x_framework`)  
**Target Hardware:** Nordic Thingy:91 X (`PCA20065`, `thingy91x/nrf9151/ns`)  
**SDK & Toolchain:** nRF Connect SDK (NCS) `v3.2.1` / Zephyr RTOS `v4.2.99` (`C:\ncs\toolchains\66cdf9b75e`)  
**Date:** 2026-12-23

---

## 1. Executive Summary

A full-stack firmware audit was conducted across the Devicetree overlay, Kconfig/CMake build system, Hardware Abstraction Layer (HAL) drivers, services, mathematical estimation libraries, and all six deployment profiles against the architectural standards in [`GEMINI.md`](file:///d:/Projects/thingy91x/GEMINI.md) and the physical Nordic Thingy:91 X (`PCA20065`) hardware schematics / NCS board definitions (`thingy91x_common.dtsi` and `thingy91x_nrf9151_common.dtsi`).

### Headline Findings Resolved
1. **All physical I2C/SPI onboard sensors were previously inactive or unbound on real hardware**:
   - Redefining `bme680@76` without `status = "okay"` left the Bosch BME688 disabled in the compiled `zephyr.dts`.
   - Non-existent chips from older boards (`adxl372@53`, `bmm150@10`) and a duplicate `npm1300@6b` node were placed in the overlay, while the actual Thingy:91 X sensors (`adxl367@1d`, `bmm350@14`, `bmi270@2`) remained `status = "disabled"`.
   - `pmic.c` bound to the MFD parent (`nordic,npm1300`, `dev->api == NULL`) rather than the charger sensor child (`npm1300_charger`), permanently forcing battery telemetry into software simulation.
2. **Severe physical unit scaling bugs**:
   - `magnetometer.c` multiplied Zephyr's `SENSOR_CHAN_MAGN_XYZ` (reported in **Gauss**) by `1,000,000` instead of `100` (`1 G = 100 µT`) — a **10,000×** scaling error that caused false magnetic tamper alerts (`> 250 µT`) and `int16_t` truncation.
   - `imu.c` returned raw `SENSOR_CHAN_GYRO_XYZ` (`rad/s`) while documenting `deg/s` in `imu.h`, causing `autopilot/app.c` to multiply `rad/s` by `DEG_TO_RAD` a second time (**57.3×** attenuation).
3. **ISR & Power Management safety bugs**:
   - `buttons.c` invoked application callbacks (including blocking `lte_lc_connect()` and console prints) directly inside hardware GPIO ISR context (`button0_isr`), risking kernel panics on deep-sleep wakeup, and never cleared `button_pressed[]` on button release.
   - Sensor drivers implemented `*_sleep()` (`PM_DEVICE_ACTION_SUSPEND`) without calling `PM_DEVICE_ACTION_RESUME` prior to subsequent `sensor_sample_fetch()` calls.
4. **Architecture & `GEMINI.md` policy gaps**:
   - NCS `app_event_manager` was unused; modules communicated via direct callbacks instead of decoupled events.
   - Two divergent 7-state EKF implementations existed (`src/libraries/ekf/ekf.c` vs. `src/services/fusion/ekf_fusion.c`, where `ekf_fusion.c` never used its `cov_P[7][7]` matrix in measurement updates and computed `mag_heading` into an unused local variable).
   - `storage.c` checked `DT_HAS_FIXED_PARTITION_LABEL(storage)`, missing NCS Partition Manager's `littlefs_storage` partition (`0xf8000`).
   - Profile `CMakeLists.txt` files manually compiled relative `../../platform/drivers/.../*.c` paths instead of modular Kconfig-selected targets, and `app.h` was duplicated across all 6 profile directories.

---

## 2. Detailed Issue Matrix (Before vs. After)

| Subsystem / File | Pre-Refactor Issue | Root Cause | Refactored Solution |
| :--- | :--- | :--- | :--- |
| **Devicetree Overlay**<br>[`thingy91x_nrf9151_ns.overlay`](file:///d:/Projects/thingy91x/boards/thingy91x_nrf9151_ns.overlay) | Zero physical I2C/SPI sensors active in `zephyr.dts` | Missing `status = "okay"` on `&bme680`; fake `adxl372@53` & `bmm150@10` nodes; `&accelerometer_lp`, `&magnetometer`, `&accelerometer_hp` left disabled | Removed non-existent nodes; enabled real `&bme680` (BME688), `&accelerometer_lp` (ADXL367), `&magnetometer` (BMM350), and `&accelerometer_hp` (BMI270) with clean aliases |
| **Magnetometer HAL**<br>[`magnetometer.c`](file:///d:/Projects/thingy91x/src/platform/drivers/magnetometer/magnetometer.c) | 10,000× field error; BMM350 unsupported | Multiplied Gauss by `1e6f` instead of `100.0f`; only checked `bosch_bmm150` / `st_lis3mdl` | Added `bosch_bmm350` & `DT_ALIAS(mag_sensor)` support, fixed `GAUSS_TO_MICROTESLA = 100.0f`, added `PM_DEVICE_ACTION_RESUME`, and published `APP_ALERT_MAGNETIC_TAMPER` events |
| **PMIC & Fuel Gauge HAL**<br>[`pmic.c`](file:///d:/Projects/thingy91x/src/platform/drivers/pmic/pmic.c) | Always fell back to simulation; rail control stubbed | Bound to `nordic_npm1300` MFD parent (`api == NULL`) instead of `npm1300_charger` | Bound to `DT_NODELABEL(npm1300_charger)` (`nordic_npm1300_charger`), wired `pmic_set_rail_state()` to `ldsw_sensors` (LDO2) via `regulator.h`, and emitted `APP_ALERT_LOW_BATTERY` events |
| **Shock / Motion HAL**<br>[`high_g.c`](file:///d:/Projects/thingy91x/src/platform/drivers/high_g/high_g.c) | Always simulated on Thingy:91 X | Checked `adi_adxl372` / `adxl362`, missing Thingy:91 X's `adi_adxl367` & `bosch_bmi270` | Bound to `DT_ALIAS(accel_lp)` / `adi_adxl367` / `bosch_bmi270`, added `PM_DEVICE_ACTION_RESUME`, and published `APP_ALERT_HIGH_G_IMPACT` / `APP_ALERT_FREEFALL` events |
| **6-Axis IMU HAL**<br>[`imu.c`](file:///d:/Projects/thingy91x/src/platform/drivers/imu/imu.c), [`imu.h`](file:///d:/Projects/thingy91x/src/platform/drivers/imu/imu.h) | Gyro values 57.3× too small on hardware; no sleep API | Returned raw `SENSOR_CHAN_GYRO_XYZ` (`rad/s`) despite `deg/s` contract; no `PM_DEVICE` suspend/resume | Converted hardware gyro `rad/s` to `deg/s` (`* 180 / pi`), added null checks, and implemented `imu_sleep()` + automatic resume |
| **Environmental HAL**<br>[`environment.c`](file:///d:/Projects/thingy91x/src/platform/drivers/environment/environment.c) | Subsequent reads failed after `env_sensor_sleep()` | Suspended device via `PM_DEVICE_ACTION_SUSPEND` without resuming before next fetch | Added `env_resume_if_needed()` (`PM_DEVICE_ACTION_RESUME`) and `DT_ALIAS(env_sensor)` lookup |
| **Buttons HAL**<br>[`buttons.c`](file:///d:/Projects/thingy91x/src/platform/drivers/buttons/buttons.c) | Blocking modem calls in GPIO ISR; stuck pressed state; wrong pin log (`P0.18`) | Invoked `registered_cb` directly in `button0_isr` with `GPIO_INT_EDGE_TO_ACTIVE` only | Configured `GPIO_INT_EDGE_BOTH`, deferred 30 ms debounce + 1500 ms long-press detection to `k_work_delayable`, logged actual DT port/pin (`P0.26`), and published `app_button_event` |
| **RGB LED HAL**<br>[`led.c`](file:///d:/Projects/thingy91x/src/platform/drivers/led/led.c) | No true breathing or color mixing; 5 s lag in `hw_test` | Digital GPIO thresholding (`> 127`) and manual `led_update()` tied to 5 s loop | Added hardware PWM support (`pwm_led0`/`1`/`2`) for 8-bit RGB brightness + internal 100 ms `k_work_delayable` that auto-cancels in `OFF`/`SOLID` states |
| **Wi-Fi Scanner HAL**<br>[`wifi_scan.c`](file:///d:/Projects/thingy91x/src/platform/drivers/wifi_scan/wifi_scan.c) | Interface collision with cellular; no power-down in `wifi_scan_sleep()` | Used `net_if_get_default()` instead of `net_if_get_first_wifi()`; `wifi_scan_sleep()` was a log-only no-op | Used `net_if_get_first_wifi()`, added `net_if_up()`/`net_if_down()` power control, added WPA supplicant connect/disconnect, and emitted `APP_NET_WIFI_SCAN_COMPLETE` |
| **Cellular & GNSS HAL**<br>[`cellular.c`](file:///d:/Projects/thingy91x/src/platform/drivers/cellular/cellular.c), [`gnss.c`](file:///d:/Projects/thingy91x/src/platform/drivers/gnss/gnss.c) | Hardcoded fake Telenor strings; blocking boot attach; no-op `cellular_modem_sleep()` | Checked non-existent `nordic_nrf9151` DT node; never queried modem AT/link status | Switched to `lte_lc_connect_async()` + event handler, live `+CESQ` / `%XMONITOR` / `+COPS?` / `+CGPADDR` telemetry, real `lte_lc_psm_req()` / `lte_lc_edrx_req()` / `lte_lc_offline()`, and `nrf_modem_gnss` PVT support |
| **Event Bus Service**<br>[`app_events.c`](file:///d:/Projects/thingy91x/src/services/events/app_events.c) | Missing (`GEMINI.md` Section 1 & 2 violation) | `CONFIG_APP_EVENT_MANAGER` was disabled | Created `app_events` service with `app_button_event`, `app_sensor_alert_event`, and `app_network_event` backed by a static `K_MEM_SLAB_DEFINE_STATIC` allocator (zero post-boot `k_malloc`) |
| **9-DOF EKF Service**<br>[`ekf_fusion.c`](file:///d:/Projects/thingy91x/src/services/fusion/ekf_fusion.c) | Duplicate broken EKF; unused covariance & yaw | Separate simplified implementation ignored `cov_P` in `update` and discarded `mag_heading` | Wrapped `src/libraries/ekf/ekf.c` (7-state Jacobian + Gauss-Jordan 3×3 matrix inversion) and added tilt-compensated 3D magnetometer heading fusion into `ekf_update_yaw()` |
| **LittleFS Storage**<br>[`storage.c`](file:///d:/Projects/thingy91x/src/services/storage/storage.c) | Always fell back to console log simulator | Checked `DT_HAS_FIXED_PARTITION_LABEL(storage)` instead of Partition Manager's `littlefs_storage` | Added `FIXED_PARTITION_EXISTS(littlefs_storage)` (`FIXED_PARTITION_ID(littlefs_storage)`) support, null checks, and `snprintf` clamping |
| **HW Test Profile**<br>[`hw_test/app.c`](file:///d:/Projects/thingy91x/src/app/hw_test/app.c) | 5 s command latency; `snprintf` underflow risk; fake `fd=999` masked errors; stale EKF output | Single 5 s work handler drove heartbeat, LED, and TCP recv; `ekf_fusion` never updated after boot | Split into 1 s heartbeat (halted in deep sleep) + 200 ms non-blocking TCP poller; fixed `snprintf` bounds; removed `fd=999` masking; updated EKF from live BMI270+BMM350; suspended all peripherals on deep sleep |
| **Build System**<br>[`Kconfig`](file:///d:/Projects/thingy91x/Kconfig), [`CMakeLists.txt`](file:///d:/Projects/thingy91x/CMakeLists.txt) | Duplicated `../../` source lists & 6× `app.h` copies; empty `src/configs/*.conf` | No subsystem Kconfig symbols or per-layer `CMakeLists.txt` | Added `CONFIG_APP_DRIVER_*`, `CONFIG_APP_SERVICE_*`, `CONFIG_APP_LIB_*`, per-layer `CMakeLists.txt`, shared `src/app/app.h` & `src/app/app_config.h`, and populated `development.conf`, `production.conf`, `testing.conf` |

---

## 3. Mathematical & Algorithmic Corrections

### 3.1 Magnetometer Unit Conversion ([`magnetometer.c`](file:///d:/Projects/thingy91x/src/platform/drivers/magnetometer/magnetometer.c))
Zephyr's `SENSOR_CHAN_MAGN_XYZ` channel outputs magnetic flux density in **Gauss ($\text{G}$)**:
$$B_{\mu\text{T}} = B_{\text{Gauss}} \times 100.0$$
Previously, multiplying by $10^6$ scaled Earth's $\sim 0.45\text{ G}$ field to $450{,}000\ \mu\text{T}$ instead of $45.0\ \mu\text{T}$.

### 3.2 Tilt-Compensated 9-DOF Magnetometer Yaw Fusion ([`ekf_fusion.c`](file:///d:/Projects/thingy91x/src/services/fusion/ekf_fusion.c) & [`autopilot/app.c`](file:///d:/Projects/thingy91x/src/app/autopilot/app.c))
Using the EKF's current roll ($\phi$) and pitch ($\theta$) estimates, the normalized body-frame magnetic vector $\hat{\mathbf{m}} = [m_x, m_y, m_z]^T$ is projected onto the local horizontal plane before updating the 7-state EKF yaw Jacobian:
$$B_{xh} = m_x \cos\theta + m_y \sin\phi \sin\theta + m_z \cos\phi \sin\theta$$
$$B_{yh} = m_y \cos\phi - m_z \sin\phi$$
$$\psi_{\text{meas}} = \operatorname{atan2}(-B_{yh}, B_{xh}) \cdot \frac{180}{\pi}$$

### 3.3 Safe Bounded JSON Formatting ([`hw_test/app.c`](file:///d:/Projects/thingy91x/src/app/hw_test/app.c))
In `GET_WIFI_SCAN`, accumulating `offset += snprintf(buf + offset, sizeof(buf) - offset, ...)` previously risked unsigned `size_t` wrap-around if `snprintf` returned a truncated length $\ge \text{remaining}$. Each iteration now checks `offset + 1U < sizeof(ap_list_buf)` and clamps `offset` strictly within buffer bounds.

---

## 4. `GEMINI.md` Rule Compliance Checklist

- **Event-Driven Architecture (`app_event_manager`):** Enforced via [`app_events.h`](file:///d:/Projects/thingy91x/src/services/events/app_events.h) / [`app_events.c`](file:///d:/Projects/thingy91x/src/services/events/app_events.c); profiles subscribe via `APP_EVENT_LISTENER` & `APP_EVENT_SUBSCRIBE` with zero cross-profile header includes.
- **Zero Post-Boot Heap Fragmentation:** `app_event_manager_alloc()` and `app_event_manager_free()` overridden with `K_MEM_SLAB_DEFINE_STATIC(app_event_slab, 64, 16, 4)`.
- **Power Management (`CONFIG_PM_DEVICE`):** All worker loops yield via `k_work_delayable` or `k_sleep()`; no `k_busy_wait()` calls; unused sensors, Wi-Fi (`net_if_down`), cellular (`lte_lc_offline`), and LED timers suspend cleanly during idle/deep-sleep windows and resume safely on read.
- **Real-Time Cooperative Scheduling:** `APP_PROFILE_AUTOPILOT` runs its 50 Hz control loop in a negative-priority cooperative thread (`CONFIG_APP_MAIN_THREAD_PRIORITY = -10`) configured centrally in [`src/app/app_config.h`](file:///d:/Projects/thingy91x/src/app/app_config.h) and yields deterministically via `k_sleep(K_MSEC(CONTROL_LOOP_PERIOD_MS))`.
- **Storage Policy:** LittleFS mounted via Zephyr Flash Map / Partition Manager (`FIXED_PARTITION_ID(littlefs_storage)`) in [`storage.c`](file:///d:/Projects/thingy91x/src/services/storage/storage.c); zero raw flash writes.
- **Error Handling & Coding Standards:** C11 standard, `snake_case` module interfaces, `CONFIG_APP_*` Kconfig guards, Devicetree access via `DT_ALIAS` / `DT_NODELABEL` / `DEVICE_DT_GET`, and negative POSIX error codes (`-EINVAL`, `-ENODEV`, `-ENOMEM`, `-EDOM`) across drivers, services, and math libraries.
