# Refactored Platform Build & Verification Results

**Build Environment:** nRF Connect SDK `v3.2.1` (`Zephyr v4.2.99`, `west v1.4.0`, `GNU ARM Embedded GCC 12.2.0`)  
**Target Board:** `thingy91x/nrf9151/ns` (TF-M Secure/Non-Secure + MCUboot + B0 Secure Bootloader via Sysbuild)  
**Verification Date:** 2026-12-23

---

## 1. Multi-Profile Sysbuild Verification Matrix

Every application profile in `src/app/` was compiled, linked, and signed via NCS v3.2.1 Sysbuild:

| Profile Kconfig Symbol | Subsystems Linked (`CONFIG_APP_*`) | Build Status | Output Artifacts |
| :--- | :--- | :--- | :--- |
| **`CONFIG_APP_PROFILE_HW_TEST=y`** | `EVENT_BUS`, `BUTTONS`, `LED`, `ENVIRONMENT`, `HIGH_G`, `IMU`, `MAGNETOMETER`, `PMIC`, `WIFI_SCAN`, `CELLULAR`, `FUSION`, `EKF`, `MATH` | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `dfu_mcuboot.zip`, `merged.hex` |
| **`CONFIG_APP_PROFILE_ASSET_TRACKER=y`** | `EVENT_BUS`, `BUTTONS`, `LED`, `HIGH_G`, `IMU`, `MAGNETOMETER`, `PMIC`, `WIFI_SCAN`, `CELLULAR`, `FUSION`, `EKF`, `MATH` | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `merged.hex` |
| **`CONFIG_APP_PROFILE_AUTOPILOT=y`** | `IMU`, `MAGNETOMETER`, `EKF`, `MATH` (Cooperative Thread Priority `-10`) | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `merged.hex` |
| **`CONFIG_APP_PROFILE_ENV_MONITOR=y`** | `EVENT_BUS`, `ENVIRONMENT`, `PMIC`, `LED`, `STORAGE` | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `merged.hex` |
| **`CONFIG_APP_PROFILE_TRAVEL_HISTORY=y`** | `IMU`, `GNSS`, `ATTITUDE`, `KALMAN`, `STORAGE` | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `merged.hex` |
| **`CONFIG_APP_PROFILE_HELLO_WORLD=y`** | Minimal workqueue baseline | **PASS (Exit 0)** | `zephyr.elf`, `dfu_application.zip`, `merged.hex` |

---

## 2. Memory Footprint (`APP_PROFILE_HW_TEST` Full-Hardware Build)

Full Non-Secure application image (`build/thingy91x/zephyr/zephyr.elf`) with TF-M, LTE-M offloaded sockets, nRF7002 Wi-Fi 6 companion IC driver, LittleFS, `app_event_manager`, 9-DOF Jacobian EKF, and all onboard I2C/SPI/PWM sensor drivers enabled:

| Memory Region | Used Size | Region Capacity | Utilization |
| :--- | :---: | :---: | :---: |
| **FLASH (`app` non-secure)** | `256,668 B` | `768 KB` (`786,432 B`) | **32.64%** |
| **RAM (`sram_primary`)** | `96,424 B` | `227,992 B` | **42.29%** |
| **B0 Bootloader (`s1_image` / `mcuboot`)** | `43,580 B` | `81,408 B` | **53.53%** |

---

## 3. Verified Hardware Kconfig & Devicetree Bindings

Verified directly in `build/thingy91x/zephyr/.config` and `build/thingy91x/zephyr/zephyr.dts`:

```ini
CONFIG_APP_EVENT_MANAGER=y
CONFIG_PWM_NRFX=y
CONFIG_ADXL367=y
CONFIG_BME680=y
CONFIG_BMI270=y
CONFIG_BMM350=y
CONFIG_NPM13XX_CHARGER=y
CONFIG_REGULATOR_NPM13XX=y
CONFIG_WIFI_NRF70=y
CONFIG_NRF_MODEM_LIB=y
CONFIG_LTE_LINK_CONTROL=y
CONFIG_LTE_LC_PSM_MODULE=y
CONFIG_LTE_LC_EDRX_MODULE=y
CONFIG_FILE_SYSTEM_LITTLEFS=y
```

| Physical Component on Thingy:91 X (`PCA20065`) | Bus / Interface | Devicetree Node / Alias | Active Zephyr Driver |
| :--- | :--- | :--- | :--- |
| **Bosch BME688** (Temp, Hum, Press, VOC Gas) | `i2c2 @ 0x76` | `&bme680` (`env-sensor`) | `bosch,bme680` (`CONFIG_BME680=y`) |
| **Bosch BMM350** (3-Axis Geomagnetic Sensor) | `i2c2 @ 0x14` | `&magnetometer` (`mag-sensor`) | `bosch,bmm350` (`CONFIG_BMM350=y`) |
| **Analog Devices ADXL367** (Low-Power 3-Axis Accel) | `i2c2 @ 0x1d` | `&accelerometer_lp` (`accel-lp`) | `adi,adxl367` (`CONFIG_ADXL367=y`) |
| **Bosch BMI270** (6-Axis Accel + Gyro IMU) | `spi3 @ CS2` | `&accelerometer_hp` (`imu-sensor`) | `bosch,bmi270` (`CONFIG_BMI270=y`) |
| **Nordic nPM1300** (Charger, Fuel Gauge, LDO2 Rail) | `i2c2 @ 0x6b` | `&npm1300_charger`, `&ldsw_sensors` | `nordic,npm1300-charger` (`CONFIG_NPM13XX_CHARGER=y`) |
| **Nordic nRF7002** (Wi-Fi 6 Companion IC) | `spi3 @ CS1` | `&nrf70` / `&nordic_wlan0` | `nordic,nrf7002-spi` (`CONFIG_WIFI_NRF70=y`) |
| **Nordic nRF9151** (LTE-M / NB-IoT / GNSS SiP) | Internal IPC | `nrf_modem` | `CONFIG_NRF_MODEM_LIB=y` |
| **RGB Status LED** | `pwm0` (`P0.29/30/31`) | `&pwm_led0`, `&pwm_led1`, `&pwm_led2` | `pwm-leds` (`CONFIG_PWM_NRFX=y`) |
| **User Push Button (`BUTTON1`)** | `gpio0` (`P0.26`) | `&button0` (`sw0`) | `gpio-keys` (`GPIO_INT_EDGE_BOTH` + 30 ms debounce) |
| **LittleFS Non-Volatile Flash** | Internal Flash `0xf8000` | `littlefs_storage` (`0x6000` B) | `CONFIG_FILE_SYSTEM_LITTLEFS=y` |

---

## 4. Build & Flashing Commands

### Build Any Profile (PowerShell with NCS v3.2.1 Toolchain)
```powershell
west build -p -b thingy91x/nrf9151/ns -d build -- -DCONFIG_APP_PROFILE_HW_TEST=y
```
*(Replace `CONFIG_APP_PROFILE_HW_TEST` with `CONFIG_APP_PROFILE_ASSET_TRACKER`, `CONFIG_APP_PROFILE_AUTOPILOT`, `CONFIG_APP_PROFILE_ENV_MONITOR`, `CONFIG_APP_PROFILE_TRAVEL_HISTORY`, or `CONFIG_APP_PROFILE_HELLO_WORLD`, or pass `-DEXTRA_CONF_FILE=src/configs/production.conf`.)*

### Flash via MCUboot USB DFU (`nrfutil`)
```powershell
.\Tools\nrfutil.exe device program --firmware build/dfu_application.zip --traits mcuboot
```

### Monitor Live Serial Output
```powershell
python Tools/Terminal/monitor.py --baud 115200
```
