# src/platform/drivers/CMakeLists.txt

if(CONFIG_APP_DRIVER_BUTTONS)
    target_sources(app PRIVATE buttons/buttons.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/buttons)
endif()

if(CONFIG_APP_DRIVER_LED)
    target_sources(app PRIVATE led/led.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/led)
endif()

if(CONFIG_APP_DRIVER_ENVIRONMENT)
    target_sources(app PRIVATE environment/environment.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/environment)
endif()

if(CONFIG_APP_DRIVER_HIGH_G)
    target_sources(app PRIVATE high_g/high_g.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/high_g)
endif()

if(CONFIG_APP_DRIVER_IMU)
    target_sources(app PRIVATE imu/imu.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/imu)
endif()

if(CONFIG_APP_DRIVER_MAGNETOMETER)
    target_sources(app PRIVATE magnetometer/magnetometer.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/magnetometer)
endif()

if(CONFIG_APP_DRIVER_PMIC)
    target_sources(app PRIVATE pmic/pmic.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/pmic)
endif()

if(CONFIG_APP_DRIVER_CELLULAR)
    target_sources(app PRIVATE cellular/cellular.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/cellular)
endif()

if(CONFIG_APP_DRIVER_GNSS)
    target_sources(app PRIVATE gnss/gnss.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gnss)
endif()

if(CONFIG_APP_DRIVER_WIFI_SCAN)
    target_sources(app PRIVATE wifi_scan/wifi_scan.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/wifi_scan)
endif()
