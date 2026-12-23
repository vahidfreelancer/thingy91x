# src/services/CMakeLists.txt

if(CONFIG_APP_EVENT_BUS)
    target_sources(app PRIVATE events/app_events.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/events)
endif()

if(CONFIG_APP_SERVICE_FUSION)
    target_sources(app PRIVATE fusion/ekf_fusion.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/fusion)
endif()

if(CONFIG_APP_SERVICE_STORAGE)
    target_sources(app PRIVATE storage/storage.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/storage)
endif()

if(CONFIG_APP_SERVICE_CRYPTO)
    target_sources(app PRIVATE crypto/crypto_layer.c)
    target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/crypto)
endif()
