set(src_dirs
    "."
    "app"
    "app/diagnostics"
    "app/storage"
    "audio"
    "base"
    "hal"
    "hal/ppa"
    "hal/providers"
    "ui"
    "ui/animation"
    "ui/input"
    "ui/resources/fonts/icons"
    "ui/resources/fonts/text"
    "ui/resources/images"
    "ui/theme"
    "ui/views"
    "ui/views/settings"
    "ui/widgets"
    "ui/widgets/prompt")

if(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4)
    list(APPEND src_dirs
        "hal/device/common"
        "hal/device/t_display_p4"
        "hal/usb")
    if(CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
        list(APPEND src_dirs "hal/device/t_display_p4/v2" "hal/usb/ethernet")
        list(APPEND ethernet_requires iot_eth iot_usbh_ecm iot_usbh_cdc)
    else()
        list(APPEND src_dirs "hal/device/t_display_p4/v1")
        list(APPEND usb_device_requires esp_tinyusb)
    endif()
elseif(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4_AIR)
    list(APPEND src_dirs
        "hal/device/common"
        "hal/device/t_display_p4_air"
        "hal/usb")
elseif(CONFIG_LILYGO_DEVICE_DRIVER_T_GLASSES_P4)
    list(APPEND src_dirs
        "hal/device/common"
        "hal/device/t_glasses_p4"
        "hal/usb")
    # T-Glasses 无需依赖 NFC/RFAL。
    list(APPEND exclude_srcs "hal/device/common/st25r3916_nfc.cpp")
endif()

idf_component_register(
    SRC_DIRS ${src_dirs}
    EXCLUDE_SRCS ${exclude_srcs}
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_ppa
        esp_lcd
        esp_timer
        esp_video
        lvgl
        lilygo_device_driver
    PRIV_REQUIRES
        ${ethernet_requires}
        ${usb_device_requires}
        app_update
        bootloader_support
        bt
        esp_app_format
        esp_common
        esp_audio_codec
        esp-sr
        esp_driver_gpio
        esp_driver_jpeg
        esp_driver_uart
        esp_driver_rmt
        esp_eth
        esp_event
        esp_hosted
        esp_http_client
        esp_http_server
        esp_https_server
        esp_https_ota
        esp_new_jpeg
        fatfs
        esp_hw_support
        esp_netif
        nvs_flash
        esp_system
        esp_wifi
        freertos
        heap
        littlefs
        lwip
        mbedtls
        json
        spi_flash
        usb
        usb_host_msc)

if(CONFIG_IDF_TARGET_ESP32P4 AND CONFIG_LV_USE_CLIB_MALLOC)
    # 使用 hal/lvgl_memory.cpp 的分配策略，避免 WLAN 启动后 LVGL 落入 RTC RAM。
    foreach(symbol lv_malloc_core lv_realloc_core lv_free_core)
        target_link_options(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=${symbol}" "-Wl,--undefined=__wrap_${symbol}")
    endforeach()
endif()

if(CONFIG_LILYGO_DEVICE_DRIVER_T_DISPLAY_P4 AND
   CONFIG_LILYGO_DEVICE_DRIVER_DEVICE_VERSION_V2)
    # 板载 Hub 端口筛选、已有设备补扫、RTL8152B 帧尾短包和软件 MAC 接收过滤。
    foreach(symbol usb_host_client_register usb_host_client_handle_events
                   usb_host_transfer_submit usbh_cdc_send_custom_request)
        target_link_options(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=${symbol}" "-Wl,--undefined=__wrap_${symbol}")
    endforeach()
endif()
