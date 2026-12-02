#include "lockfree_ringbuf.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "lf_ringbuf";

static inline bool is_power_of_two(size_t n)
{
    return n != 0 && ((n & (n - 1)) == 0);
}

bool lockfree_ringbuf_init(lockfree_ringbuf_t *rb, size_t capacity)
{
    if (!rb || !is_power_of_two(capacity)) {
        ESP_LOGE(TAG, "Invalid capacity %u (must be power of 2)", (unsigned)capacity);
        return false;
    }

    memset(rb, 0, sizeof(*rb));

    /* Allocate in internal SRAM for deterministic Core 0 USB ISR / callback latency */
    rb->buffer = (uint8_t *)heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!rb->buffer) {
        ESP_LOGE(TAG, "Failed to allocate %u bytes in internal SRAM", (unsigned)capacity);
        return false;
    }

    memset(rb->buffer, 0, capacity);
    rb->capacity = capacity;
    rb->mask     = capacity - 1U;
    __atomic_store_n(&rb->head, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&rb->tail, 0U, __ATOMIC_RELAXED);
    return true;
}

void lockfree_ringbuf_deinit(lockfree_ringbuf_t *rb)
{
    if (!rb) {
        return;
    }
    if (rb->buffer) {
        heap_caps_free(rb->buffer);
        rb->buffer = NULL;
    }
    rb->capacity = 0;
    rb->mask = 0;
}

void lockfree_ringbuf_reset(lockfree_ringbuf_t *rb)
{
    if (!rb) {
        return;
    }
    __atomic_store_n(&rb->head, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&rb->tail, 0U, __ATOMIC_RELEASE);
    rb->overrun_count = 0;
    rb->underrun_count = 0;
}

size_t lockfree_ringbuf_available(const lockfree_ringbuf_t *rb)
{
    if (!rb || !rb->buffer) {
        return 0;
    }
    size_t head = __atomic_load_n(&rb->head, __ATOMIC_ACQUIRE);
    size_t tail = __atomic_load_n(&rb->tail, __ATOMIC_ACQUIRE);
    return head - tail;
}

size_t lockfree_ringbuf_free(const lockfree_ringbuf_t *rb)
{
    if (!rb || !rb->buffer) {
        return 0;
    }
    return rb->capacity - lockfree_ringbuf_available(rb);
}

uint32_t lockfree_ringbuf_fill_permille(const lockfree_ringbuf_t *rb)
{
    if (!rb || rb->capacity == 0) {
        return 0;
    }
    size_t avail = lockfree_ringbuf_available(rb);
    return (uint32_t)((avail * 1000ULL) / rb->capacity);
}

size_t lockfree_ringbuf_write(lockfree_ringbuf_t *rb, const uint8_t *data, size_t len)
{
    if (!rb || !rb->buffer || !data || len == 0) {
        return 0;
    }

    size_t head = __atomic_load_n(&rb->head, __ATOMIC_RELAXED);
    size_t tail = __atomic_load_n(&rb->tail, __ATOMIC_ACQUIRE);

    size_t free_space = rb->capacity - (head - tail);
    size_t to_write = len;
    if (to_write > free_space) {
        to_write = free_space;
        __atomic_add_fetch(&rb->overrun_count, 1U, __ATOMIC_RELAXED);
    }

    if (to_write == 0) {
        return 0;
    }

    size_t write_idx = head & rb->mask;
    size_t first_chunk = rb->capacity - write_idx;
    if (first_chunk > to_write) {
        first_chunk = to_write;
    }

    memcpy(&rb->buffer[write_idx], data, first_chunk);
    if (to_write > first_chunk) {
        memcpy(&rb->buffer[0], data + first_chunk, to_write - first_chunk);
    }

    __atomic_store_n(&rb->head, head + to_write, __ATOMIC_RELEASE);
    return to_write;
}

size_t lockfree_ringbuf_read(lockfree_ringbuf_t *rb, uint8_t *out, size_t len)
{
    if (!rb || !rb->buffer || !out || len == 0) {
        return 0;
    }

    size_t tail = __atomic_load_n(&rb->tail, __ATOMIC_RELAXED);
    size_t head = __atomic_load_n(&rb->head, __ATOMIC_ACQUIRE);

    size_t avail = head - tail;
    size_t to_read = (len <= avail) ? len : avail;

    if (to_read == 0) {
        return 0;
    }

    size_t read_idx = tail & rb->mask;
    size_t first_chunk = rb->capacity - read_idx;
    if (first_chunk > to_read) {
        first_chunk = to_read;
    }

    memcpy(out, &rb->buffer[read_idx], first_chunk);
    if (to_read > first_chunk) {
        memcpy(out + first_chunk, &rb->buffer[0], to_read - first_chunk);
    }

    __atomic_store_n(&rb->tail, tail + to_read, __ATOMIC_RELEASE);
    return to_read;
}
