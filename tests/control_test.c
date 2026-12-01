// control_test: Audio 8 DJ control-state encoding (layout from Linux snd-usb-caiaq).
#include <assert.h>
#include <stdio.h>
#include "a8dj_control.h"

/** Raw device bytes decode to mode, lifts and lock. */
static void TestDecode(void)
{
    const uint8_t raw[A8DJ_CONTROL_BYTES] = { 2, 2, 3, 0x05, 2, 0x01 };
    A8DJ_Control c = A8DJ_ControlDecode(raw);
    assert(c.mode == A8DJ_MODE_PHONO);
    assert(c.liftVinyl && !c.liftCdLine && c.liftPhono && c.lock);
}

/** Encoding writes the known fields and keeps the base's unknown bits. */
static void TestEncodeKeepsUnknownBits(void)
{
    A8DJ_Control c = { .mode = A8DJ_MODE_TC_CDLINE, .liftCdLine = true };
    const uint8_t base[A8DJ_CONTROL_BYTES] = { 0, 9, 9, 0xF0, 9, 0xFE };
    uint8_t raw[A8DJ_CONTROL_BYTES];
    A8DJ_ControlEncode(c, base, raw);
    const uint8_t want[A8DJ_CONTROL_BYTES] = { 1, 2, 3, 0xF2, 2, 0xFE };
    assert(memcmp(raw, want, sizeof(want)) == 0);
}

/** Switching mode applies that mode's ground-lift preset and keeps the lock. */
static void TestForMode(void)
{
    A8DJ_Control c = { .mode = A8DJ_MODE_TC_VINYL, .liftVinyl = true, .lock = true };
    A8DJ_Control p = A8DJ_ControlForMode(c, A8DJ_MODE_PHONO);
    assert(p.mode == A8DJ_MODE_PHONO && p.liftPhono && !p.liftVinyl && !p.liftCdLine && p.lock);
    A8DJ_Control v = A8DJ_ControlForMode(p, A8DJ_MODE_TC_CDLINE);
    assert(v.liftCdLine && !v.liftPhono && !v.liftVinyl);
}

/** Only modes 0 to 2 are valid. */
static void TestValid(void)
{
    assert(A8DJ_ControlValid((A8DJ_Control){ .mode = 2 }));
    assert(!A8DJ_ControlValid((A8DJ_Control){ .mode = 3 }));
}

/** The state file text round-trips; bad modes, empty or garbage text and a too small buffer fail. */
static void TestFormatParse(void)
{
    A8DJ_Control c = { .mode = 1, .liftCdLine = true, .lock = true };
    char buf[128];
    assert(A8DJ_ControlFormat(c, buf, sizeof(buf)) > 0);
    A8DJ_Control back = { 0 };
    assert(A8DJ_ControlParse(buf, &back));
    assert(back.mode == 1 && back.liftCdLine && back.lock && !back.liftVinyl && !back.liftPhono);
    assert(!A8DJ_ControlParse("mode=9 liftVinyl=0 liftCdLine=0 liftPhono=0 lock=0\n", &back));
    assert(!A8DJ_ControlParse("", &back));
    assert(!A8DJ_ControlParse("garbage", &back));
    assert(!A8DJ_ControlFormat(c, buf, 4));
}

/** Runs all control tests; asserts abort on failure. */
int main(void)
{
    TestDecode();
    TestEncodeKeepsUnknownBits();
    TestForMode();
    TestValid();
    TestFormatParse();
    puts("PASS: control decode/encode, unknown bits kept, mode presets, validation, state file format");
    return 0;
}
