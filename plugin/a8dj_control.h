// a8dj_control.h — the Audio 8 DJ's six control bytes (EP1 READ_IO / WRITE_IO).
//
// Layout as used by Linux snd-usb-caiaq (control.c, device.c) and OpenA8DJ:
//   byte 0        input mode for channels A/B: 0 TC vinyl, 1 TC CD/line, 2 phono
//   bytes 1, 2, 4 unnamed; Linux forces 2, 3, 2 at probe and so do we
//   byte 3        ground lift per mode: bit 0 TC vinyl, bit 1 TC CD/line, bit 2 phono
//   byte 5 bit 0  software lock (disables the front-panel input mode switch)
//
// Pure functions only, so the encoding is testable without USB.

#ifndef A8DJ_CONTROL_H
#define A8DJ_CONTROL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define A8DJ_CONTROL_BYTES 6

enum { A8DJ_MODE_TC_VINYL = 0, A8DJ_MODE_TC_CDLINE = 1, A8DJ_MODE_PHONO = 2 };

typedef struct {
    uint8_t mode;
    bool    liftVinyl, liftCdLine, liftPhono, lock;
} A8DJ_Control;

static inline A8DJ_Control A8DJ_ControlDecode(const uint8_t raw[A8DJ_CONTROL_BYTES])
{
    return (A8DJ_Control){
        .mode       = raw[0],
        .liftVinyl  = (raw[3] & 0x01) != 0,
        .liftCdLine = (raw[3] & 0x02) != 0,
        .liftPhono  = (raw[3] & 0x04) != 0,
        .lock       = (raw[5] & 0x01) != 0,
    };
}

/**
 * Builds the WRITE_IO payload. Bits this driver does not own are taken from
 * base (the last READ_IO reply); the unnamed bytes get Linux's defaults.
 */
static inline void A8DJ_ControlEncode(A8DJ_Control c, const uint8_t base[A8DJ_CONTROL_BYTES],
                                      uint8_t raw[A8DJ_CONTROL_BYTES])
{
    memcpy(raw, base, A8DJ_CONTROL_BYTES);
    raw[0] = c.mode;
    raw[1] = 2;
    raw[2] = 3;
    raw[3] = (uint8_t)((base[3] & ~0x07) | (c.liftVinyl ? 0x01 : 0) |
                       (c.liftCdLine ? 0x02 : 0) | (c.liftPhono ? 0x04 : 0));
    raw[4] = 2;
    raw[5] = (uint8_t)((base[5] & ~0x01) | (c.lock ? 0x01 : 0));
}

static inline bool A8DJ_ControlValid(A8DJ_Control c)
{
    return c.mode <= A8DJ_MODE_PHONO;
}

/**
 * Switches the input mode and applies OpenA8DJ's ground-lift preset: only the
 * new mode's lift is on. The lock is left alone.
 */
static inline A8DJ_Control A8DJ_ControlForMode(A8DJ_Control c, uint8_t mode)
{
    c.mode       = mode;
    c.liftVinyl  = mode == A8DJ_MODE_TC_VINYL;
    c.liftCdLine = mode == A8DJ_MODE_TC_CDLINE;
    c.liftPhono  = mode == A8DJ_MODE_PHONO;
    return c;
}

/** One-line state file format. Returns the length, or 0 if buf is too small. */
static inline int A8DJ_ControlFormat(A8DJ_Control c, char *buf, size_t cap)
{
    int n = snprintf(buf, cap, "mode=%u liftVinyl=%d liftCdLine=%d liftPhono=%d lock=%d\n",
                     c.mode, c.liftVinyl, c.liftCdLine, c.liftPhono, c.lock);
    return n > 0 && (size_t)n < cap ? n : 0;
}

static inline bool A8DJ_ControlParse(const char *s, A8DJ_Control *out)
{
    unsigned mode;
    int lv, lc, lp, lk;
    if (!s || !out ||
        sscanf(s, "mode=%u liftVinyl=%d liftCdLine=%d liftPhono=%d lock=%d",
               &mode, &lv, &lc, &lp, &lk) != 5)
        return false;
    A8DJ_Control c = { .mode = (uint8_t)mode, .liftVinyl = lv != 0, .liftCdLine = lc != 0,
                       .liftPhono = lp != 0, .lock = lk != 0 };
    if (mode > A8DJ_MODE_PHONO) return false;
    *out = c;
    return true;
}

#endif
