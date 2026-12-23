# Walkthrough: Modular Architecture & Hardware HAL Refactoring

This walkthrough documents the refactored layered architecture, event-driven communication bus, Kconfig/CMake build hierarchy, and file-by-file changes across the **Nordic Thingy:91 X (`PCA20065`)** firmware framework.

---

## 1. Refactored Layered System Architecture

```mermaid
flowchart TD
    subgraph Profiles["Application Profiles (src/app/ - CONFIG_APP_PROFILE_*)"]
        HW["hw_test\nCommand-Responsive TCP & 60s Deep Sleep"]
        AT["asset_tracker\nLow-Power LTE-M + Wi-Fi LBS + 9-DOF EKF"]
        AP["autopilot\nCooperative (-10 prio) 50 Hz EKF Loop"]
        EM["env_monitor\nUltra-Low-Power BME688 + PM Sleep"]
        TH["travel_history\n1 Hz GNSS + Kalman LittleFS Logger"]
        HWLD["hello_world\nMinimal Workqueue Baseline"]
    end

    subgraph Services["Modular Services (src/services/ - CONFIG_APP_SERVICE_* / EVENT_BUS)"]
        EV["events/app_events\napp_event_manager + Static k_mem_slab"]
        FUS["fusion/ekf_fusion\n9-DOF Tilt-Compensated AHRS"]
        STO["storage/storage\nLittleFS (littlefs_storage partition)"]
    end

    subgraph HAL["Platform Hardware Abstraction Layer (src/platform/drivers/ - CONFIG_APP_DRIVER_*)"]
        BTN["buttons\n30ms Debounce + Long Press"]
        LED["led\nPWM 8-bit RGB + Auto-Stop Timer"]
        ENV["environment\nBosch BME688 (I2C2 0x76)"]
        MAG["magnetometer\nBosch BMM350 (I2C2 0x14)"]
        HG["high_g\nADI ADXL367 (I2C2 0x1D)"]
        IMU["imu\nBosch BMI270 (SPI3 CS2)"]
        PMIC["pmic\nnPM1300 Charger & LDO2 Rail"]
        WIFI["wifi_scan\nnRF7002 Wi-Fi 6 (SPI3 CS1)"]
        CELL["cellular\nnRF9151 LTE-M/NB-IoT + AT"]
        GNSS["gnss\nnRF9151 GNSS PVT"]
    end

    subgraph Libs["Estimation & Math Libraries (src/libraries/ - CONFIG_APP_LIB_*)"]
        EKF["ekf\n7-State Quaternion Jacobian EKF"]
        KAL["kalman\n1D Angle/Bias Kalman Filter"]
        ATT["attitude\nComplementary Filter"]
        MATH["math\nMatrix (Gauss-Jordan) & Quaternion"]
    end

    Profiles <-->|"Publish / Subscribe"| EV
    Profiles --> FUS
    Profiles --> STO
    Profiles --> HAL
    FUS --> EKF
    AP --> EKF
    TH --> KAL
    TH --> ATT
    EKF --> MATH
    BTN -->|"app_button_event"| EV
    MAG -->|"app_sensor_alert_event"| EV
    HG -->|"app_sensor_alert_event"| EV
    PMIC -->|"app_sensor_alert_event"| EV
    WIFI -->|"app_network_event"| EV
    CELL -->|"app_network_event"| EV
```

---

## 2. File-by-File Summary of Changes

### 2.1 Root Build System, Kconfig & Devicetree
- **Modified** [`CMakeLists.txt`](file:///d:/Projects/thingy91x/CMakeLists.txt): Added layered subdirectories (`src/libraries`, `src/platform/drivers`, `src/services`, `src/app`).
- **Modified** [`Kconfig`](file:///d:/Projects/thingy91x/Kconfig): Defined `CONFIG_APP_EVENT_BUS`, `CONFIG_APP_DRIVER_*`, `CONFIG_APP_SERVICE_*`, `CONFIG_APP_LIB_*`, and `CONFIG_APP_HW_TEST_*` options; each `CONFIG_APP_PROFILE_*` automatically `select`s its required subsystems.
- **Modified** [`prj.conf`](file:///d:/Projects/thingy91x/prj.conf): Enabled `CONFIG_LOG_MODE_DEFERRED=y` (ISR-safe non-blocking logging), `CONFIG_APP_EVENT_MANAGER=y`, `CONFIG_SPI=y`, `CONFIG_PWM=y`, `CONFIG_LED_PWM=y`, `CONFIG_REGULATOR=y`, `CONFIG_LTE_LC_PSM_MODULE=y`, `CONFIG_LTE_LC_EDRX_MODULE=y`, and `CONFIG_HEAP_MEM_POOL_SIZE=32768`.
- **Modified** [`boards/thingy91x_nrf9151_ns.overlay`](file:///d:/Projects/thingy91x/boards/thingy91x_nrf9151_ns.overlay): Enabled `&bme680`, `&accelerometer_lp` (`adxl367@1d`), `&magnetometer` (`bmm350@14`), and `&accelerometer_hp` (`bmi270@2`), and defined board aliases (`env-sensor`, `mag-sensor`, `accel-lp`, `imu-sensor`, `ext-flash`).
- **Populated** [`src/configs/development.conf`](file:///d:/Projects/thingy91x/src/configs/development.conf), [`src/configs/production.conf`](file:///d:/Projects/thingy91x/src/configs/production.conf), and [`src/configs/testing.conf`](file:///d:/Projects/thingy91x/src/configs/testing.conf).

### 2.2 Services & Libraries
- **Added** [`src/services/events/app_events.h`](file:///d:/Projects/thingy91x/src/services/events/app_events.h) & [`src/services/events/app_events.c`](file:///d:/Projects/thingy91x/src/services/events/app_events.c): Decoupled NCS `app_event_manager` event definitions (`app_button_event`, `app_sensor_alert_event`, `app_network_event`) using a 16-block static `k_mem_slab`.
- **Added** [`src/services/CMakeLists.txt`](file:///d:/Projects/thingy91x/src/services/CMakeLists.txt), [`src/platform/drivers/CMakeLists.txt`](file:///d:/Projects/thingy91x/src/platform/drivers/CMakeLists.txt), and [`src/libraries/CMakeLists.txt`](file:///d:/Projects/thingy91x/src/libraries/CMakeLists.txt).
- **Refactored** [`src/services/fusion/ekf_fusion.h`](file:///d:/Projects/thingy91x/src/services/fusion/ekf_fusion.h) & [`src/services/fusion/ekf_fusion.c`](file:///d:/Projects/thingy91x/src/services/fusion/ekf_fusion.c): Delegated state/covariance propagation and Kalman gain computation to [`src/libraries/ekf/ekf.c`](file:///d:/Projects/thingy91x/src/libraries/ekf/ekf.c) with 3D tilt-compensated magnetometer yaw updates.
- **Refactored** [`src/services/storage/storage.c`](file:///d:/Projects/thingy91x/src/services/storage/storage.c): Added NCS Partition Manager `FIXED_PARTITION_ID(littlefs_storage)` resolution and safe CSV formatting guards.
- **Refactored** [`src/libraries/math/matrix.c`](file:///d:/Projects/thingy91x/src/libraries/math/matrix.c): Standardized error returns to negative POSIX codes (`-EINVAL`, `-EDOM`).

### 2.3 Platform HAL Drivers (`src/platform/drivers/`)
- [`magnetometer.c`](file:///d:/Projects/thingy91x/src/platform/drivers/magnetometer/magnetometer.c): Added `bosch_bmm350` support, fixed `100.0f` Gauss-to-µT factor, added PM resume on read, and published tamper alerts.
- [`pmic.c`](file:///d:/Projects/thingy91x/src/platform/drivers/pmic/pmic.c): Bound to `npm1300_charger`, implemented LDO2 `ldsw_sensors` rail switching, and published low-battery alerts.
- [`environment.c`](file:///d:/Projects/thingy91x/src/platform/drivers/environment/environment.c): Bound to `env-sensor` (`bme680`) and added automatic PM resume before sample fetches.
- [`high_g.c`](file:///d:/Projects/thingy91x/src/platform/drivers/high_g/high_g.c): Bound to `accel-lp` (`adi_adxl367`) / `bosch_bmi270`, added PM resume, and published impact/freefall events.
- [`imu.h`](file:///d:/Projects/thingy91x/src/platform/drivers/imu/imu.h) & [`imu.c`](file:///d:/Projects/thingy91x/src/platform/drivers/imu/imu.c): Bound to `imu-sensor` (`bosch_bmi270`), converted `rad/s` to `deg/s`, and added `imu_sleep()` + PM resume.
- [`buttons.c`](file:///d:/Projects/thingy91x/src/platform/drivers/buttons/buttons.c): Moved button handling out of ISR into a 30 ms debounced `k_work_delayable` + 1500 ms long-press handler with `GPIO_INT_EDGE_BOTH` and `app_button_event` publishing.
- [`led.c`](file:///d:/Projects/thingy91x/src/platform/drivers/led/led.c): Added hardware PWM RGB support (`pwm_led0`..`2`) and a self-scheduling 100 ms animation work item that stops during `OFF` and `SOLID` states.
- [`wifi_scan.c`](file:///d:/Projects/thingy91x/src/platform/drivers/wifi_scan/wifi_scan.c): Selected Wi-Fi `net_if` via `net_if_get_first_wifi()`, added `net_if_up()`/`net_if_down()` power control, and published `APP_NET_WIFI_SCAN_COMPLETE`.
- [`cellular.c`](file:///d:/Projects/thingy91x/src/platform/drivers/cellular/cellular.c): Implemented async `lte_lc_connect_async()`, live AT signal/operator/IP queries (`+CESQ`, `%XMONITOR`, `+COPS?`, `+CGPADDR`), and real PSM/eDRX/offline calls.
- [`gnss.h`](file:///d:/Projects/thingy91x/src/platform/drivers/gnss/gnss.h) & [`gnss.c`](file:///d:/Projects/thingy91x/src/platform/drivers/gnss/gnss.c): Integrated `nrf_modem_gnss` 1 Hz PVT fixes with simulation fallback and `gnss_sleep()`.

### 2.4 Application Entry & Profiles (`src/app/`)
- **Added** [`src/app/app.h`](file:///d:/Projects/thingy91x/src/app/app.h) & [`src/app/app_config.h`](file:///d:/Projects/thingy91x/src/app/app_config.h) (removed 6 duplicate per-profile `app.h`/`app_config.h` copies and `*.c_example`/`*.h_example` clutter).
- **Updated** [`src/app/main.c`](file:///d:/Projects/thingy91x/src/app/main.c): Initialized `app_events_init()` prior to `app_init()` and validated return codes.
- **Refactored** [`src/app/hw_test/app.c`](file:///d:/Projects/thingy91x/src/app/hw_test/app.c), [`src/app/asset_tracker/app.c`](file:///d:/Projects/thingy91x/src/app/asset_tracker/app.c), [`src/app/autopilot/app.c`](file:///d:/Projects/thingy91x/src/app/autopilot/app.c), [`src/app/env_monitor/app.c`](file:///d:/Projects/thingy91x/src/app/env_monitor/app.c), [`src/app/travel_history/app.c`](file:///d:/Projects/thingy91x/src/app/travel_history/app.c), [`src/app/hello_world/app.c`](file:///d:/Projects/thingy91x/src/app/hello_world/app.c), and [`src/README.md`](file:///d:/Projects/thingy91x/src/README.md).
