/**
 * @file midi_queue.h
 * @brief Byte queue between CoreMIDI producers and the agent's ordinary IO thread.
 *
 * Only memory copies occur under the mutex; FIFO IO never holds it.
 * head and tail are free-running counters; their difference is the fill level.
 * The caller initialises the mutex.
 */
#ifndef A8DJ_MIDI_QUEUE_H
#define A8DJ_MIDI_QUEUE_H
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define A8DJ_MIDI_QUEUE_CAPACITY 131072u   ///< Queue size in bytes (128 KiB).

/** Mutex-protected byte ring. */
typedef struct {
    pthread_mutex_t mutex;                  ///< guards head, tail and bytes
    uint32_t head, tail;                    ///< total bytes pushed / consumed, wrapping
    uint8_t bytes[A8DJ_MIDI_QUEUE_CAPACITY]; ///< storage
} A8DJ_MidiQueue;

/**
 * @param q Queue.
 * @return Number of bytes currently queued.
 */
static inline size_t A8DJ_MidiQueueSize(A8DJ_MidiQueue *q)
{
    pthread_mutex_lock(&q->mutex);
    size_t size = (uint32_t)(q->head - q->tail);
    pthread_mutex_unlock(&q->mutex);
    return size;
}
/**
 * Appends @p count bytes, all or nothing.
 *
 * @param q     Queue.
 * @param bytes Bytes to append.
 * @param count Number of bytes.
 * @return 1 if queued; 0 if @p bytes is NULL, @p count is 0 or there is not
 *         enough free space.
 */
static inline int A8DJ_MidiQueuePush(A8DJ_MidiQueue *q, const uint8_t *bytes, size_t count)
{
    if (!bytes || !count || count > A8DJ_MIDI_QUEUE_CAPACITY) return 0;
    pthread_mutex_lock(&q->mutex);
    size_t free = A8DJ_MIDI_QUEUE_CAPACITY - (uint32_t)(q->head - q->tail);
    if (count > free) { pthread_mutex_unlock(&q->mutex); return 0; }
    size_t offset = q->head % A8DJ_MIDI_QUEUE_CAPACITY;
    size_t first = A8DJ_MIDI_QUEUE_CAPACITY - offset;
    if (first > count) first = count;
    memcpy(q->bytes + offset, bytes, first);
    memcpy(q->bytes, bytes + first, count - first);
    q->head += (uint32_t)count;
    pthread_mutex_unlock(&q->mutex);
    return 1;
}
/**
 * Copies queued bytes without removing them.
 *
 * Only the one consumer calls Peek/Consume. A short write consumes only the
 * bytes actually accepted, leaving the suffix in the queue for a later retry.
 *
 * @param q     Queue.
 * @param bytes Destination.
 * @param cap   Capacity of @p bytes.
 * @return Number of bytes copied (0 if @p bytes is NULL).
 */
static inline size_t A8DJ_MidiQueuePeek(A8DJ_MidiQueue *q, uint8_t *bytes, size_t cap)
{
    if (!bytes) return 0;
    pthread_mutex_lock(&q->mutex);
    size_t count = (uint32_t)(q->head - q->tail);
    if (count > cap) count = cap;
    size_t offset = q->tail % A8DJ_MIDI_QUEUE_CAPACITY;
    size_t first = A8DJ_MIDI_QUEUE_CAPACITY - offset;
    if (first > count) first = count;
    memcpy(bytes, q->bytes + offset, first);
    memcpy(bytes + first, q->bytes, count - first);
    pthread_mutex_unlock(&q->mutex);
    return count;
}
/**
 * Removes bytes from the front after a Peek, clamped to what is queued.
 *
 * @param q     Queue.
 * @param count Number of bytes to drop.
 */
static inline void A8DJ_MidiQueueConsume(A8DJ_MidiQueue *q, size_t count)
{
    pthread_mutex_lock(&q->mutex);
    size_t available = (uint32_t)(q->head - q->tail);
    if (count > available) count = available;
    q->tail += (uint32_t)count;
    pthread_mutex_unlock(&q->mutex);
}
#endif
