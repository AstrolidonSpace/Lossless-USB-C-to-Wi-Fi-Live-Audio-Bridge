#ifndef LOCKFREE_RINGBUF_H
#define LOCKFREE_RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Lock-Free Single-Producer Single-Consumer (SPSC) Ring Buffer
 *
 * Designed for deterministic handoff between:
 *   - Core 0 (PRO_CPU): TinyUSB Isochronous OUT RX callback (Producer)
 *   - Core 1 (APP_CPU): LwIP UDP sender task (Consumer)
 *
 * Buffer memory is allocated in internal SRAM (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
 * so Core 0 callbacks never block on PSRAM cache misses or FreeRTOS mutexes.
 */
typedef struct {
    uint8_t *buffer;
    size_t   capacity;      /* Power of 2 */
    size_t   mask;          /* capacity - 1 */
    volatile size_t head;   /* Write index (updated only by Producer on Core 0) */
    volatile size_t tail;   /* Read index  (updated only by Consumer on Core 1) */
    volatile uint32_t overrun_count;
    volatile uint32_t underrun_count;
} lockfree_ringbuf_t;

/**
 * Initialize SPSC ring buffer in internal SRAM.
 * @param rb       Ring buffer struct pointer
 * @param capacity Must be a power of 2 (e.g., 16384)
 */
bool lockfree_ringbuf_init(lockfree_ringbuf_t *rb, size_t capacity);

/**
 * Release internal SRAM storage.
 */
void lockfree_ringbuf_deinit(lockfree_ringbuf_t *rb);

/**
 * Reset indices (call only when both producer & consumer are idle/paused).
 */
void lockfree_ringbuf_reset(lockfree_ringbuf_t *rb);

/**
 * Push `len` bytes into ring buffer (Producer / Core 0 only).
 * If insufficient space exists, drops oldest? No—for live isochronous audio,
 * drops excess bytes and increments overrun_count to avoid tearing read pointer.
 * Returns number of bytes actually written.
 */
size_t lockfree_ringbuf_write(lockfree_ringbuf_t *rb, const uint8_t *data, size_t len);

/**
 * Pop up to `len` bytes from ring buffer (Consumer / Core 1 only).
 * Returns number of bytes actually read.
 */
size_t lockfree_ringbuf_read(lockfree_ringbuf_t *rb, uint8_t *out, size_t len);

/**
 * Current number of readable bytes in the ring buffer.
 */
size_t lockfree_ringbuf_available(const lockfree_ringbuf_t *rb);

/**
 * Current free writable space in bytes.
 */
size_t lockfree_ringbuf_free(const lockfree_ringbuf_t *rb);

/**
 * Current fill ratio in permille (0..1000).
 */
uint32_t lockfree_ringbuf_fill_permille(const lockfree_ringbuf_t *rb);

#ifdef __cplusplus
}
#endif

#endif /* LOCKFREE_RINGBUF_H */
