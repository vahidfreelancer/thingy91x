# src/libraries/ekf/CMakeLists.txt

zephyr_library()
zephyr_library_sources(ekf.c)
zephyr_library_include_directories(. ../math)
