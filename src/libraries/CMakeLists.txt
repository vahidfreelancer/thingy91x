# src/libraries/CMakeLists.txt

if(CONFIG_APP_LIB_MATH)
    target_sources(app PRIVATE
        math/matrix.c
        math/quaternion.c
    )
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/math)
endif()

if(CONFIG_APP_LIB_EKF)
    target_sources(app PRIVATE ekf/ekf.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ekf)
endif()

if(CONFIG_APP_LIB_KALMAN)
    target_sources(app PRIVATE kalman/kalman.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/kalman)
endif()

if(CONFIG_APP_LIB_ATTITUDE)
    target_sources(app PRIVATE attitude/attitude.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/attitude)
endif()
