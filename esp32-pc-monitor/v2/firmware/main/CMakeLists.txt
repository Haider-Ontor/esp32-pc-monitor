idf_component_register(SRCS "main.c" "usb_hci.c" "ble_hid.c" "stream.c" "link.c" "ui.c"
                       INCLUDE_DIRS "." "tusb"
                       REQUIRES json esp_timer usb nvs_flash bt esp_hid app_update)

# TinyUSB is configured by our own tusb_config.h and descriptors.
idf_build_get_property(build_components BUILD_COMPONENTS)
if(tinyusb IN_LIST build_components)
    set(tinyusb_name tinyusb)
else()
    set(tinyusb_name espressif__tinyusb)
endif()
idf_component_get_property(tusb_lib ${tinyusb_name} COMPONENT_LIB)
target_include_directories(${tusb_lib} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tusb")
target_sources(${tusb_lib} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tusb/usb_descriptors.c")
cmake_policy(SET CMP0079 NEW)
target_link_libraries(${tusb_lib} PRIVATE ${COMPONENT_LIB})

if("lvgl__lvgl" IN_LIST build_components)
    idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
    target_compile_options(${LVGL_LIB} PRIVATE -Wno-error=attributes -Wno-error=cpp)
endif()
