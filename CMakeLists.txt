cmake_minimum_required(VERSION 3.13)

# Board variant selection: BOARD=pico2 (default), pico2_w (Pico 2 W), or xxl (Olimex RP2350-XXL)
set(BOARD "pico2" CACHE STRING "Board variant: pico2, pico2_w or xxl")
if(BOARD STREQUAL "xxl")
    set(PICO_BOARD olimex_rp2350_xxl CACHE STRING "Board type" FORCE)
    set(BOARD_NAME "Olimex RP2350-XXL")
elseif(BOARD STREQUAL "pico2_w")
    # Pico 2 W: onboard LED is on the CYW43 wireless chip (PICO_DEFAULT_LED_PIN
    # is undefined), so the firmware's status LED no-ops rather than driving
    # GP25 (= CYW43 WL_CS on this board). No wireless stack is pulled in.
    set(PICO_BOARD pico2_w CACHE STRING "Board type" FORCE)
    set(BOARD_NAME "Raspberry Pi Pico 2 W")
else()
    set(PICO_BOARD pico2 CACHE STRING "Board type" FORCE)
    set(BOARD_NAME "Raspberry Pi Pico 2")
endif()
message(STATUS "Building for ${BOARD_NAME} (PICO_BOARD=${PICO_BOARD})")

# Pull in SDK (must be before project)
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(raiden_pico C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# Initialize the SDK
pico_sdk_init()

# Main executable
add_executable(raiden_pico
    src/main.c
    src/uart_cli.c
    src/command_parser.c
    src/glitch.c
    src/chipshot_uart.c
    src/target_uart.c
    src/grbl.c
    src/swd.c
    src/jtag.c
    src/stm32_target.c
    src/stm32_breakpoints.c
    src/lpc_target.c
    src/nrf_target.c
    src/psu.c
    src/uart_mux.c
    src/i2c_bootloader.c
    src/board_config.c
    src/usb_descriptors.c
)

# Include directories
target_include_directories(raiden_pico PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/include
)

# Generate PIO headers
pico_generate_pio_header(raiden_pico ${CMAKE_CURRENT_LIST_DIR}/src/glitch.pio)
# grbl.pio not used - Grbl now uses hardware UART1 on GP8/GP9 (alternate function)
# pico_generate_pio_header(raiden_pico ${CMAKE_CURRENT_LIST_DIR}/src/grbl.pio)
# uart.pio not used - target UART uses hardware UART (uart1), not PIO
# pico_generate_pio_header(raiden_pico ${CMAKE_CURRENT_LIST_DIR}/src/uart.pio)

# Link libraries
target_link_libraries(raiden_pico
    pico_stdlib
    hardware_pio
    hardware_uart
    hardware_pwm
    hardware_gpio
    hardware_timer
    hardware_adc
    hardware_dma
    hardware_flash
)

# Enable USB-only serial output (no UART stdio)
pico_enable_stdio_usb(raiden_pico 1)
pico_enable_stdio_uart(raiden_pico 0)

# Block on USB-CDC stdout instead of dropping bytes when the host is briefly not
# reading. The SDK default (500ms) discards the tail of large outputs (HELP, and
# SWD SNAPSHOT's ~55 lines) if a reader pauses. The write loop still bails
# immediately on host disconnect, so this never hangs a headless board.
target_compile_definitions(raiden_pico PRIVATE
    PICO_STDIO_USB_STDOUT_TIMEOUT_US=10000000
    # We supply our own USB descriptors (src/usb_descriptors.c) so each board
    # can advertise a per-board product alias. This disables the SDK's built-in
    # pico_stdio_usb descriptors, whose tud_descriptor_*_cb functions are not
    # weak and would otherwise collide at link time.
    PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0
)

# Create map/bin/hex/uf2 files
pico_add_extra_outputs(raiden_pico)

# Add flash target
add_custom_target(flash
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/flash.sh ${CMAKE_CURRENT_BINARY_DIR}
    DEPENDS raiden_pico
    COMMENT "Flashing firmware to ${BOARD_NAME}"
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
