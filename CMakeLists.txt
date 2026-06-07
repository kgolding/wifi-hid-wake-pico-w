cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico_w)

include(pico_sdk_import.cmake)

project(wifi_hid_wake C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(wifi_hid_wake
    main.c
    usb_descriptors.c
)

target_include_directories(wifi_hid_wake PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)

# target_compile_definitions(wifi_hid_wake PRIVATE
#     WIFI_SSID=\"YOUR_WIFI_SSID\"
#     WIFI_PASSWORD=\"YOUR_WIFI_PASSWORD\"
# )

target_link_libraries(wifi_hid_wake
    pico_stdlib
    tinyusb_device
    tinyusb_board
    pico_cyw43_arch_lwip_poll
)

pico_enable_stdio_usb(wifi_hid_wake 0)
pico_enable_stdio_uart(wifi_hid_wake 1)

pico_add_extra_outputs(wifi_hid_wake)
