#ifndef WIFI_UDP_CONSUMER_H
#define WIFI_UDP_CONSUMER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lockfree_ringbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     wifi_connected;
    uint32_t tx_packets;
    uint32_t tx_bytes;
    uint32_t tx_errors;
    uint32_t seq_num;
    int8_t   rssi_dbm;
} wifi_consumer_stats_t;

/**
 * Initialize Wi-Fi Station (with WIFI_PS_NONE), LwIP UDP socket, and
 * spawn the Core 1 high-priority UDP audio streaming task.
 */
esp_err_t wifi_udp_consumer_start(lockfree_ringbuf_t *ringbuf);

/**
 * Read current Wi-Fi/UDP streaming statistics.
 */
void wifi_udp_consumer_get_stats(wifi_consumer_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_UDP_CONSUMER_H */
