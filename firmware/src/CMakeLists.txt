idf_component_register(
    SRCS
        "main.c"
        "lockfree_ringbuf.c"
        "usb_descriptors.c"
        "usb_uac_producer.c"
        "wifi_udp_consumer.c"
    INCLUDE_DIRS
        "."
        "include"
    REQUIRES
        driver
        esp_event
        esp_hw_support
        esp_netif
        esp_psram
        esp_timer
        esp_wifi
        lwip
        nvs_flash
        tinyusb
        usb
)

# Ensure TinyUSB descriptor & UAC2 callbacks in libsrc.a are always linked
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-u tud_descriptor_device_cb"
    "-u tud_descriptor_configuration_cb"
    "-u tud_descriptor_string_cb"
    "-u tud_audio_rx_done_post_read_cb"
    "-u tud_audio_set_itf_cb"
    "-u tud_audio_set_itf_close_EP_cb"
    "-u tud_audio_get_req_entity_cb"
    "-u tud_audio_set_req_entity_cb"
)
