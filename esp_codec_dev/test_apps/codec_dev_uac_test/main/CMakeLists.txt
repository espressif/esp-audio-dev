set(srcs
    "test_app_main.c"
    "test_uac_api.c"
    "mock_uac_host.c"
)

idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES unity esp_codec_dev esp_driver_gpio usb_host_uac
                       WHOLE_ARCHIVE TRUE)

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=uac_host_install"
    "-Wl,--wrap=uac_host_uninstall"
    "-Wl,--wrap=uac_host_device_open"
    "-Wl,--wrap=uac_host_device_close"
    "-Wl,--wrap=uac_host_get_device_info"
    "-Wl,--wrap=uac_host_get_device_alt_param"
    "-Wl,--wrap=uac_host_device_start"
    "-Wl,--wrap=uac_host_device_stop"
    "-Wl,--wrap=uac_host_device_read"
    "-Wl,--wrap=uac_host_device_write"
    "-Wl,--wrap=uac_host_device_set_volume"
    "-Wl,--wrap=uac_host_device_set_mute"
)

include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/strict_warnings.cmake)
esp_codec_dev_strict_warnings(${COMPONENT_LIB})
