#include "usb_uac_producer.h"
#include "usb_descriptors.h"
#include "audio_bridge_protocol.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_private/usb_phy.h"
#include "tusb.h"

static const char *TAG = "usb_uac_core0";

static lockfree_ringbuf_t *s_ringbuf = NULL;
static usb_phy_handle_t    s_phy_hdl = NULL;

static volatile uint32_t s_sample_rate_hz = 44100;
static volatile uint8_t  s_bit_depth      = 16;
static volatile uint8_t  s_channels       = 2;
static volatile bool     s_streaming      = false;
static volatile bool     s_muted          = false;
static volatile int16_t  s_volume_db_256  = 0; /* 0.0 dB */

static volatile uint32_t s_rx_packets     = 0;
static volatile uint32_t s_rx_bytes       = 0;
static volatile uint32_t s_fb_updates     = 0;
static volatile uint32_t s_last_fb_16_16  = (uint32_t)((44100ULL << 16) / 1000ULL);

/* Temporary per-1ms RX scratch buffer in internal DRAM (max 294 B) */
static uint8_t s_rx_scratch[CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX];

/* Supported discrete UAC2 sample rates */
static const uint32_t s_supported_rates[] = {44100U, 48000U};

/*--------------------------------------------------------------------+
 * Method A: USB Asynchronous Feedback Computation (16.16 fixed-point)
 * TinyUSB converts 16.16 Hz into 10.14 samples/frame automatically
 * on Full-Speed buses when CFG_TUD_AUDIO_ENABLE_FEEDBACK_FORMAT_CORRECTION=1.
 *--------------------------------------------------------------------*/
static void update_usb_async_feedback(void)
{
    if (!s_ringbuf || !s_streaming) {
        return;
    }

    uint32_t base_hz = s_sample_rate_hz;
    uint32_t fill_pm = lockfree_ringbuf_fill_permille(s_ringbuf);

    /*
     * TinyUSB tud_audio_n_fb_set() expects samples-per-USB-frame in 16.16 format
     * (e.g., 44100 Hz / 1000 ms = 44.1 samples/frame -> 44.1 * 65536).
     * Target ring buffer occupancy = 50% (500 permille), +/- 500 ppm bounded slew.
     */
    int32_t error_pm = (int32_t)fill_pm - 500; /* [-500, +500] */
    int64_t ppm_adj = -(int64_t)error_pm;
    if (ppm_adj > 500) {
        ppm_adj = 500;
    } else if (ppm_adj < -500) {
        ppm_adj = -500;
    }

    int64_t base_16_16 = (((int64_t)base_hz) << 16) / 1000LL;
    int64_t delta_16_16 = (base_16_16 * ppm_adj) / 1000000LL;
    uint32_t fb_16_16 = (uint32_t)(base_16_16 + delta_16_16);

    s_last_fb_16_16 = fb_16_16;
    s_fb_updates++;

    tud_audio_n_fb_set(0, fb_16_16);
}

/*--------------------------------------------------------------------+
 * TinyUSB UAC2 Callbacks (invoked on Core 0 inside tud_task context)
 *--------------------------------------------------------------------*/
bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    uint8_t const itf = tu_u16_low(p_request->wIndex);
    uint8_t const alt = tu_u16_low(p_request->wValue);

    if (itf == ITF_NUM_AUDIO_STREAMING) {
        if (alt == 0) {
            s_streaming = false;
            ESP_LOGI(TAG, "USB Audio Streaming stopped (Alt 0)");
        } else if (alt == 1) {
            s_bit_depth = 16;
            s_streaming = true;
            if (s_ringbuf) {
                lockfree_ringbuf_reset(s_ringbuf);
            }
            /* Clear stale ISO drop/incomplete flags when stream starts */
            *(volatile uint32_t *)0x60080014UL = (1UL << 14) | (1UL << 21);
            update_usb_async_feedback();
            ESP_LOGI(TAG, "USB Audio Streaming started: 16-bit / %lu Hz Stereo",
                     (unsigned long)s_sample_rate_hz);
        } else if (alt == 2) {
            s_bit_depth = 24;
            s_streaming = true;
            if (s_ringbuf) {
                lockfree_ringbuf_reset(s_ringbuf);
            }
            /* Clear stale ISO drop/incomplete flags when stream starts */
            *(volatile uint32_t *)0x60080014UL = (1UL << 14) | (1UL << 21);
            update_usb_async_feedback();
            ESP_LOGI(TAG, "USB Audio Streaming started: 24-bit / %lu Hz Stereo",
                     (unsigned long)s_sample_rate_hz);
        } else {
            return false;
        }
    }
    return true;
}

bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    (void)rhport;
    (void)p_request;
    s_streaming = false;
    /*
     * Workaround for TinyUSB 0.15 dcd_dwc2.c: dcd_edpt_close() does not clear
     * DOEPCTL/DIEPCTL and dcd_edpt_open() uses '|=', ORing Alt 1 (196B) and
     * Alt 2 (294B) MPSIZ bits into 486B and causing hardware ISOODRP drops.
     */
    *(volatile uint32_t *)0x60080B20UL = 0; /* DOEPCTL1 (already closed by audio_device.c before this cb) */
    return true;
}

bool tud_audio_rx_done_post_read_cb(uint8_t rhport, uint16_t n_bytes_received,
                                    uint8_t func_id, uint8_t ep_out, uint8_t cur_alt_setting)
{
    (void)rhport;
    (void)func_id;
    (void)ep_out;
    (void)cur_alt_setting;

    if (n_bytes_received == 0 || n_bytes_received > sizeof(s_rx_scratch)) {
        return true;
    }

    uint16_t bytes_read = tud_audio_read(s_rx_scratch, n_bytes_received);
    if (bytes_read > 0 && s_ringbuf) {
        if (s_muted) {
            memset(s_rx_scratch, 0, bytes_read);
        }
        lockfree_ringbuf_write(s_ringbuf, s_rx_scratch, bytes_read);
        s_rx_packets++;
        s_rx_bytes += bytes_read;
    }

    /* Update USB Isochronous IN feedback every 8 SOFs (~8 ms) */
    if ((s_rx_packets & 0x07U) == 0U) {
        update_usb_async_feedback();
    }

    return true;
}

/* Clock & Feature Unit GET Requests */
bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request)
{
    audio_control_request_t const *request = (audio_control_request_t const *)p_request;

    if (request->bEntityID == UAC2_ENTITY_CLOCK) {
        if (request->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ) {
            if (request->bRequest == AUDIO_CS_REQ_CUR) {
                audio_control_cur_4_t cur = {.bCur = (int32_t)s_sample_rate_hz};
                return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &cur, sizeof(cur));
            } else if (request->bRequest == AUDIO_CS_REQ_RANGE) {
                audio_control_range_4_n_t(2) const range_resp = {
                    .wNumSubRanges = 2,
                    .subrange = {
                        {.bMin = (int32_t)s_supported_rates[0], .bMax = (int32_t)s_supported_rates[0], .bRes = 0},
                        {.bMin = (int32_t)s_supported_rates[1], .bMax = (int32_t)s_supported_rates[1], .bRes = 0},
                    }
                };
                return tud_audio_buffer_and_schedule_control_xfer(
                    rhport, p_request, (void *)&range_resp, sizeof(range_resp));
            }
        } else if (request->bControlSelector == AUDIO_CS_CTRL_CLK_VALID &&
                   request->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_1_t cur_valid = {.bCur = 1};
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &cur_valid, sizeof(cur_valid));
        }
    } else if (request->bEntityID == UAC2_ENTITY_FEATURE_UNIT) {
        if (request->bControlSelector == AUDIO_FU_CTRL_MUTE &&
            request->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_1_t mute = {.bCur = s_muted ? 1 : 0};
            return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &mute, sizeof(mute));
        } else if (request->bControlSelector == AUDIO_FU_CTRL_VOLUME) {
            if (request->bRequest == AUDIO_CS_REQ_CUR) {
                audio_control_cur_2_t vol = {.bCur = s_volume_db_256};
                return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol, sizeof(vol));
            } else if (request->bRequest == AUDIO_CS_REQ_RANGE) {
                audio_control_range_2_n_t(1) vol_range = {
                    .wNumSubRanges = 1,
                    .subrange = {{.bMin = -90 * 256, .bMax = 0, .bRes = 256}}
                };
                return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &vol_range, sizeof(vol_range));
            }
        }
    }

    return false;
}

/* Clock & Feature Unit SET Requests */
bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const *p_request, uint8_t *pBuff)
{
    (void)rhport;
    audio_control_request_t const *request = (audio_control_request_t const *)p_request;

    if (request->bEntityID == UAC2_ENTITY_CLOCK &&
        request->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ &&
        request->bRequest == AUDIO_CS_REQ_CUR) {
        uint32_t requested_hz = (uint32_t)((audio_control_cur_4_t const *)pBuff)->bCur;
        if (requested_hz == 44100U || requested_hz == 48000U) {
            s_sample_rate_hz = requested_hz;
            update_usb_async_feedback();
            ESP_LOGI(TAG, "USB Audio Sample Rate set to %lu Hz", (unsigned long)requested_hz);
            return true;
        }
        return false;
    }

    if (request->bEntityID == UAC2_ENTITY_FEATURE_UNIT) {
        if (request->bControlSelector == AUDIO_FU_CTRL_MUTE &&
            request->bRequest == AUDIO_CS_REQ_CUR) {
            s_muted = (((audio_control_cur_1_t const *)pBuff)->bCur != 0);
            ESP_LOGI(TAG, "USB Audio Mute: %s", s_muted ? "ON" : "OFF");
            return true;
        }
        if (request->bControlSelector == AUDIO_FU_CTRL_VOLUME &&
            request->bRequest == AUDIO_CS_REQ_CUR) {
            s_volume_db_256 = ((audio_control_cur_2_t const *)pBuff)->bCur;
            return true;
        }
    }

    return false;
}

/*--------------------------------------------------------------------+
 * Core 0 USB Device Task (PRO_CPU)
 *--------------------------------------------------------------------*/
static void usb_uac_core0_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Core %d running TinyUSB UAC2 Producer", xPortGetCoreID());

    while (1) {
        tud_task();
    }
}

esp_err_t usb_uac_producer_start(lockfree_ringbuf_t *ringbuf)
{
    if (!ringbuf) {
        return ESP_ERR_INVALID_ARG;
    }
    s_ringbuf = ringbuf;

    /* Initialize internal USB OTG PHY routed to GPIO 19 (D-) / GPIO 20 (D+) */
    const usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .target     = USB_PHY_TARGET_INT,
        .otg_mode   = USB_OTG_MODE_DEVICE,
        .otg_speed  = USB_PHY_SPEED_FULL,
    };
    esp_err_t err = usb_new_phy(&phy_conf, &s_phy_hdl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize USB OTG PHY: %s", esp_err_to_name(err));
        return err;
    }

    if (!tusb_init()) {
        ESP_LOGE(TAG, "TinyUSB tusb_init() failed");
        return ESP_FAIL;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        usb_uac_core0_task,
        "usb_uac_core0",
        4096,
        NULL,
        configMAX_PRIORITIES - 2,
        NULL,
        0 /* Pin explicitly to Core 0 (PRO_CPU) */
    );

    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create Core 0 USB task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "USB OTG UAC2 producer initialized on GPIO 19/20 (Core 0)");
    return ESP_OK;
}

void usb_uac_producer_get_stats(uac_producer_stats_t *out_stats)
{
    if (!out_stats) {
        return;
    }
    out_stats->sample_rate_hz   = s_sample_rate_hz;
    out_stats->bit_depth        = s_bit_depth;
    out_stats->channels         = s_channels;
    out_stats->streaming_active = s_streaming;
    out_stats->muted            = s_muted;
    out_stats->volume_db_256    = s_volume_db_256;
    out_stats->rx_packets       = s_rx_packets;
    out_stats->rx_bytes         = s_rx_bytes;
    out_stats->fb_updates       = s_fb_updates;
    out_stats->last_fb_16_16    = s_last_fb_16_16;
}
