/**
 * @file audio_ring.h
 * @brief Per-frame publication for the two realtime audio rings.
 *
 * No spinning or blocking: a reader/writer loses a contended frame rather than
 * stall an audio thread. Normally the configured lead separates both cursors.
 * Each ring position has a slot that tags its samples with the absolute frame
 * number and the session generation, so stale data from an earlier lap or
 * session is never read back as current.
 */
#ifndef A8DJ_AUDIO_RING_H
#define A8DJ_AUDIO_RING_H
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

/** Tag and try-lock for one ring position. */
typedef struct {
    atomic_flag busy;       ///< held while a reader or writer touches the samples
    uint64_t frame;         ///< absolute frame the samples belong to
    uint64_t generation;    ///< session generation the samples belong to
} A8DJ_RingSlot;

/**
 * Stores one frame if it is not older than what the slot already holds.
 *
 * Realtime-safe: never waits.
 *
 * @param samples    Ring storage for this slot, @p channels floats.
 * @param slot       Slot tag and lock.
 * @param frame      Absolute frame number of @p source.
 * @param generation Session generation of @p source.
 * @param source     Samples to store.
 * @param channels   Floats per frame.
 * @return 1 if stored; 0 if the slot was busy or holds a newer frame.
 */
static inline int A8DJ_RingWrite(float *samples, A8DJ_RingSlot *slot,
                                 uint64_t frame, uint64_t generation,
                                 const float *source, size_t channels)
{
    if (atomic_flag_test_and_set_explicit(&slot->busy, memory_order_acquire)) return 0;
    int newer = generation > slot->generation ||
        (generation == slot->generation && frame >= slot->frame);
    if (newer) {
        memcpy(samples, source, channels * sizeof(float));
        slot->frame = frame;
        slot->generation = generation;
    }
    atomic_flag_clear_explicit(&slot->busy, memory_order_release);
    return newer;
}

/**
 * Loads one frame if the slot holds exactly @p frame of @p generation;
 * otherwise writes silence.
 *
 * Realtime-safe: never waits.
 *
 * @param samples     Ring storage for this slot, @p channels floats.
 * @param slot        Slot tag and lock.
 * @param frame       Absolute frame number wanted.
 * @param generation  Session generation wanted; 0 never matches.
 * @param destination Receives the samples or zeros.
 * @param channels    Floats per frame.
 * @return 1 if real samples were copied; 0 if silence was written (busy,
 *         stale or not yet written).
 */
static inline int A8DJ_RingRead(const float *samples, A8DJ_RingSlot *slot,
                                uint64_t frame, uint64_t generation,
                                float *destination, size_t channels)
{
    if (atomic_flag_test_and_set_explicit(&slot->busy, memory_order_acquire)) {
        memset(destination, 0, channels * sizeof(float));
        return 0;
    }
    int valid = generation != 0 && slot->generation == generation && slot->frame == frame;
    if (valid) memcpy(destination, samples, channels * sizeof(float));
    else memset(destination, 0, channels * sizeof(float));
    atomic_flag_clear_explicit(&slot->busy, memory_order_release);
    return valid;
}
#endif
