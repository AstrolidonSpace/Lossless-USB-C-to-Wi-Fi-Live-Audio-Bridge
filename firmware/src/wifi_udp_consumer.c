#include "wifi_udp_consumer.h"
#include "usb_uac_producer.h"
#include "audio_bridge_protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "wifi_udp_core1";

#define WIFI_CONNECTED_BIT BIT0

static EventGroupHandle_t  s_wifi_events = NULL;
static lockfree_ringbuf_t *s_ringbuf     = NULL;

static volatile bool     s_wifi_connected = false;
static volatile uint32_t s_tx_packets     = 0;
static volatile uint32_t s_tx_bytes       = 0;
static volatile uint32_t s_tx_errors      = 0;
static volatile uint32_t s_seq_num        = 0;
static volatile int8_t   s_rssi_dbm       = 0;

/* Pre-allocated packet buffer: 12-byte header + max PCM payload */
static uint8_t s_tx_buf[AUDIO_BRIDGE_HEADER_SIZE + AUDIO_BRIDGE_MAX_PAYLOAD_BYTES];

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
        s_wifi_connected = false;
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason=%d, rssi=%d), reconnecting...",
                 disc ? (int)disc->reason : -1, disc ? (int)disc->rssi : 0);
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Wi-Fi got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        esp_wifi_set_ps(WIFI_PS_NONE);
        s_wifi_connected = true;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t init_wifi_sta_low_latency(void)
{
    s_wifi_events = xEventGroupCreate();
    if (!s_wifi_events) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = CONFIG_AUDIO_BRIDGE_WIFI_SSID,
            .password = CONFIG_AUDIO_BRIDGE_WIFI_PASS,
            .threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK,
            .pmf_cfg = {
                .capable = true,
                .required = false,
            },
            .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
        },
    };
    if (strlen(CONFIG_AUDIO_BRIDGE_WIFI_PASS) == 0) {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20));
    ESP_ERROR_CHECK(esp_wifi_start());

    /* CRITICAL SPEC REQUIREMENT: Disable Wi-Fi modem sleep to prevent 100-300 ms spikes */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_LOGI(TAG, "Wi-Fi initialized (SSID=%s, HT20, WIFI_PS_NONE)", CONFIG_AUDIO_BRIDGE_WIFI_SSID);

    return ESP_OK;
}

static size_t compute_frame_aligned_chunk(uint8_t bit_depth, uint8_t channels)
{
    size_t target = (size_t)CONFIG_AUDIO_BRIDGE_UDP_CHUNK_BYTES;
    if (target > AUDIO_BRIDGE_MAX_PAYLOAD_BYTES) {
        target = AUDIO_BRIDGE_MAX_PAYLOAD_BYTES;
    }
    size_t frame_bytes = (size_t)(bit_depth / 8U) * (size_t)channels;
    if (frame_bytes == 0) {
        frame_bytes = 4U;
    }
    /* Align down to whole stereo frame so packet loss never misaligns 24-bit samples */
    size_t aligned = (target / frame_bytes) * frame_bytes;
    return (aligned > 0) ? aligned : frame_bytes;
}

static void send_metadata_packet(int sock, const struct sockaddr_in *dest,
                                 const uac_producer_stats_t *uac, uint16_t chunk_bytes)
{
    audio_bridge_meta_pkt_t meta = {
        .magic          = AUDIO_BRIDGE_MAGIC_META,
        .sample_rate_hz = uac->sample_rate_hz,
        .bit_depth      = uac->bit_depth,
        .channels       = uac->channels,
        .target_chunk_b = chunk_bytes,
        .reserved       = 0,
    };
    (void)sendto(sock, &meta, sizeof(meta), MSG_DONTWAIT,
                 (const struct sockaddr *)dest, sizeof(*dest));
}

static void wifi_udp_core1_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Core %d running LwIP UDP Consumer", xPortGetCoreID());

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create UDP socket: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }

    /* Non-blocking BSD socket */
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }

    int sndbuf = 32768;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    struct sockaddr_in dest_addr;
    memset(&dest_addr, 0, sizeof(dest_addr));
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port   = htons((uint16_t)CONFIG_AUDIO_BRIDGE_TARGET_PORT);
    inet_pton(AF_INET, CONFIG_AUDIO_BRIDGE_TARGET_IP, &dest_addr.sin_addr);

    ESP_LOGI(TAG, "Streaming target: %s:%d",
             CONFIG_AUDIO_BRIDGE_TARGET_IP, CONFIG_AUDIO_BRIDGE_TARGET_PORT);

    uint32_t last_meta_ms = 0;
    uint32_t last_rssi_ms = 0;
    uint32_t last_rate    = 0;
    uint8_t  last_bits    = 0;

    while (1) {
        if (!s_wifi_connected) {
            xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                                pdFALSE, pdTRUE, pdMS_TO_TICKS(250));
            continue;
        }

        uac_producer_stats_t uac;
        usb_uac_producer_get_stats(&uac);
        size_t chunk_bytes = compute_frame_aligned_chunk(uac.bit_depth, uac.channels);

        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
        if (uac.sample_rate_hz != last_rate || uac.bit_depth != last_bits ||
            (now_ms - last_meta_ms) >= 500U) {
            send_metadata_packet(sock, &dest_addr, &uac, (uint16_t)chunk_bytes);
            last_meta_ms = now_ms;
            last_rate    = uac.sample_rate_hz;
            last_bits    = uac.bit_depth;
        }

        if ((now_ms - last_rssi_ms) >= 1000U) {
            wifi_ap_record_t ap_info;
            if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                s_rssi_dbm = ap_info.rssi;
            }
            last_rssi_ms = now_ms;
        }

        size_t avail = lockfree_ringbuf_available(s_ringbuf);
        if (avail < chunk_bytes) {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        /* Drain all complete chunks currently queued */
        while (lockfree_ringbuf_available(s_ringbuf) >= chunk_bytes) {
            size_t read_bytes = lockfree_ringbuf_read(
                s_ringbuf,
                &s_tx_buf[AUDIO_BRIDGE_HEADER_SIZE],
                chunk_bytes
            );
            if (read_bytes == 0) {
                break;
            }

            uint32_t ts_us = (uint32_t)esp_timer_get_time();
            uint32_t seq   = s_seq_num++;

            audio_bridge_pkt_hdr_t hdr = {
                .magic        = AUDIO_BRIDGE_MAGIC_DATA,
                .seq_num      = seq,
                .timestamp_us = ts_us,
                .payload_len  = (uint16_t)read_bytes,
            };
            memcpy(s_tx_buf, &hdr, AUDIO_BRIDGE_HEADER_SIZE);

            ssize_t sent = sendto(
                sock,
                s_tx_buf,
                AUDIO_BRIDGE_HEADER_SIZE + read_bytes,
                MSG_DONTWAIT,
                (const struct sockaddr *)&dest_addr,
                sizeof(dest_addr)
            );

            if (sent < 0) {
                s_tx_errors++;
                if (errno == EWOULDBLOCK || errno == EAGAIN || errno == ENOMEM) {
                    vTaskDelay(pdMS_TO_TICKS(1));
                    break;
                }
            } else {
                s_tx_packets++;
                s_tx_bytes += (uint32_t)sent;
            }
        }
    }
}

esp_err_t wifi_udp_consumer_start(lockfree_ringbuf_t *ringbuf)
{
    if (!ringbuf) {
        return ESP_ERR_INVALID_ARG;
    }
    s_ringbuf = ringbuf;

    esp_err_t err = init_wifi_sta_low_latency();
    if (err != ESP_OK) {
        return err;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        wifi_udp_core1_task,
        "wifi_udp_core1",
        4096,
        NULL,
        configMAX_PRIORITIES - 3,
        NULL,
        1 /* Pin explicitly to Core 1 (APP_CPU) */
    );

    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create Core 1 Wi-Fi UDP task");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void wifi_udp_consumer_get_stats(wifi_consumer_stats_t *out_stats)
{
    if (!out_stats) {
        return;
    }
    out_stats->wifi_connected = s_wifi_connected;
    out_stats->tx_packets     = s_tx_packets;
    out_stats->tx_bytes       = s_tx_bytes;
    out_stats->tx_errors      = s_tx_errors;
    out_stats->seq_num        = s_seq_num;
    out_stats->rssi_dbm       = s_rssi_dbm;
}
