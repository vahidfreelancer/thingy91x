# src/libraries/CMakeLists.txt

add_subdirectory_ifdef(CONFIG_APP_LIB_MATH     math)
add_subdirectory_ifdef(CONFIG_APP_LIB_EKF      ekf)
add_subdirectory_ifdef(CONFIG_APP_LIB_KALMAN   kalman)
add_subdirectory_ifdef(CONFIG_APP_LIB_ATTITUDE attitude)

if(CONFIG_APP_LIB_MATH)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/math)
endif()
if(CONFIG_APP_LIB_EKF)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ekf)
endif()
if(CONFIG_APP_LIB_KALMAN)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kalman)
endif()
if(CONFIG_APP_LIB_ATTITUDE)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/attitude)
endif()
