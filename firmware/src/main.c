#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "nvs_flash.h"

#include "lockfree_ringbuf.h"
#include "usb_uac_producer.h"
#include "wifi_udp_consumer.h"

static const char *TAG = "audio_bridge_main";

static lockfree_ringbuf_t s_audio_ringbuf;

static void init_status_led(void)
{
#if CONFIG_AUDIO_BRIDGE_STATUS_LED_GPIO >= 0
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << CONFIG_AUDIO_BRIDGE_STATUS_LED_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level((gpio_num_t)CONFIG_AUDIO_BRIDGE_STATUS_LED_GPIO, 0);
#endif
}

static void set_status_led(int level)
{
#if CONFIG_AUDIO_BRIDGE_STATUS_LED_GPIO >= 0
    gpio_set_level((gpio_num_t)CONFIG_AUDIO_BRIDGE_STATUS_LED_GPIO, level);
#else
    (void)level;
#endif
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== ESP32-S3 Lossless USB-C to Wi-Fi Live Audio Bridge ===");

    /* Initialize NVS required by Wi-Fi PHY calibration & STA credentials */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    size_t psram_size = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    ESP_LOGI(TAG, "Detected PSRAM: %u KB", (unsigned)(psram_size / 1024U));

    init_status_led();

    /* Allocate internal SRAM lock-free SPSC ring buffer between Core 0 and Core 1 */
    if (!lockfree_ringbuf_init(&s_audio_ringbuf, CONFIG_AUDIO_BRIDGE_RINGBUF_SIZE)) {
        ESP_LOGE(TAG, "Ring buffer initialization failed; halting");
        return;
    }

    /* Core 0 (PRO_CPU): Native USB OTG UAC2 Producer + Async Feedback */
    ESP_ERROR_CHECK(usb_uac_producer_start(&s_audio_ringbuf));

    /* Core 1 (APP_CPU): Low-Latency Wi-Fi STA (WIFI_PS_NONE) + LwIP UDP Consumer */
    ESP_ERROR_CHECK(wifi_udp_consumer_start(&s_audio_ringbuf));

    /* Periodic UART0 telemetry (GPIO 43/44) */
    bool led_state = false;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(2000));

        uac_producer_stats_t uac;
        wifi_consumer_stats_t wifi;
        usb_uac_producer_get_stats(&uac);
        wifi_udp_consumer_get_stats(&wifi);

        if (uac.streaming_active && wifi.wifi_connected) {
            led_state = !led_state;
            set_status_led(led_state ? 1 : 0);
        } else if (wifi.wifi_connected) {
            set_status_led(1);
        } else {
            set_status_led(0);
        }

        ESP_LOGI(
            TAG,
            "UAC[%s %u-bit/%luHz rx=%lu fb=%lu] RB=%lu%% (ovf=%lu) | WiFi[%s %ddBm] UDP tx=%lu err=%lu",
            uac.streaming_active ? "STREAM" : "IDLE",
            uac.bit_depth,
            (unsigned long)uac.sample_rate_hz,
            (unsigned long)uac.rx_packets,
            (unsigned long)uac.fb_updates,
            (unsigned long)(lockfree_ringbuf_fill_permille(&s_audio_ringbuf) / 10U),
            (unsigned long)s_audio_ringbuf.overrun_count,
            wifi.wifi_connected ? "UP" : "DOWN",
            (int)wifi.rssi_dbm,
            (unsigned long)wifi.tx_packets,
            (unsigned long)wifi.tx_errors
        );
    }
}
