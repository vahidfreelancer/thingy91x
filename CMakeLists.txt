# Root CMakeLists.txt - Nordic Thingy:91 X Firmware Platform

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(thingy91x_framework)

# Modular Layers: Math/Filter Libraries -> Platform HAL Drivers -> Services -> Active App Profile
add_subdirectory(src/libraries)
add_subdirectory(src/platform/drivers)
add_subdirectory(src/services)
add_subdirectory(src/app)
