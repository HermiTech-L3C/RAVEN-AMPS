# RAVEN AMPS firmware: the Tulpa program (app.rav and its modules) on the main board's Pico H (RP2040).
#   export PICO_SDK_PATH=/path/to/pico-sdk        (Pico SDK 2.x)
#   cmake -B build && cmake --build build         ->  build/raven.uf2
# Needs `tulpa` (Tulpa 3.8 or later) and the Arm GNU toolchain on PATH.
cmake_minimum_required(VERSION 3.13)
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(raven C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(PICO_BOARD pico CACHE STRING "Raspberry Pi Pico H on the main board")
pico_sdk_init()

find_program(TULPA tulpa REQUIRED)
file(GLOB APP_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/*.rav ${CMAKE_CURRENT_SOURCE_DIR}/drivers/*.rav)
set(APP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/app.rav)
set(APP_OBJ ${CMAKE_CURRENT_BINARY_DIR}/app.o)
add_custom_command(
    OUTPUT ${APP_OBJ} ${CMAKE_CURRENT_BINARY_DIR}/app.h
    COMMAND ${TULPA} build --target rp2040 ${APP_SRC} -o ${APP_OBJ}
    DEPENDS ${APP_SOURCES}
    COMMENT "tulpa build --target rp2040 app.rav"
    VERBATIM)

add_executable(raven main.c tulpa/tulpa_rt.c tulpa/tulpa_dyn.c tulpa/hal_pico.c ${APP_OBJ})
target_include_directories(raven PRIVATE tulpa ${CMAKE_CURRENT_BINARY_DIR})
# The program runs on the Tulpa VM (tulpa_dyn.c), which wants a deeper stack than the SDK's 2 KB.
# Pins match the main board: I2C0 on GPIO4/5, SPI1 on GPIO10/11/12, UART0 on GPIO0/1.
target_compile_definitions(raven PRIVATE
    PICO_STACK_SIZE=0xC000 TULPA_DYN_C_STACK=44000
    TULPA_I2C_HZ=100000
    TULPA_I2C0_SDA=4 TULPA_I2C0_SCL=5
    TULPA_SPI1_SCK=10 TULPA_SPI1_TX=11 TULPA_SPI1_RX=12
    TULPA_UART0_TX=0 TULPA_UART0_RX=1
    PICO_BOOT_STAGE2_CHOOSE_W25Q080=1 PICO_FLASH_SIZE_BYTES=2097152)   # Pico H: 2 MB W25Q16
target_link_libraries(raven pico_stdlib pico_rand hardware_i2c hardware_spi hardware_pwm hardware_uart)
pico_enable_stdio_usb(raven 1)
pico_enable_stdio_uart(raven 0)
pico_add_extra_outputs(raven)
