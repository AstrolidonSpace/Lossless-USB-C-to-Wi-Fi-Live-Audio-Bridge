#ifndef USB_UAC_PRODUCER_H
#define USB_UAC_PRODUCER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lockfree_ringbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t sample_rate_hz;
    uint8_t  bit_depth;
    uint8_t  channels;
    bool     streaming_active;
    bool     muted;
    int16_t  volume_db_256;
    uint32_t rx_packets;
    uint32_t rx_bytes;
    uint32_t fb_updates;
    uint32_t last_fb_16_16;
} uac_producer_stats_t;

/**
 * Initialize ESP32-S3 internal USB OTG PHY (GPIO 19 D-, GPIO 20 D+),
 * install TinyUSB device stack, and spawn the Core 0 USB producer task.
 */
esp_err_t usb_uac_producer_start(lockfree_ringbuf_t *ringbuf);

/**
 * Read current negotiated UAC stream format and counters (thread-safe snapshot).
 */
void usb_uac_producer_get_stats(uac_producer_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* USB_UAC_PRODUCER_H */
