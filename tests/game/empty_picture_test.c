/* 1.2.8 unit test (from 2.0): a radar icon without a picture (kit/source/game/src/ma2_empty_picture.h, report MA2-PD4GMM).
 * Shows:
 *   - the guard passes every texture object the game can hand it and stops a zero, a freed or a foreign block;
 *   - after a radar's shutdown no icon of its list points at a deleted picture, and nothing else in memory changed.
 * Build: py -3.13 tests/game/run_tests.py --only empty_picture_test */
#include <stdio.h>
#include <string.h>
#include "../../kit/source/game/src/ma2_empty_picture.h"

static int checks, failures;
static void check(int ok, const char *what) { checks++; if (!ok) { failures++; printf("FAIL %s\n", what); } }

static uint8_t ram[0x40000], before[0x40000];
#define W(a) (*(uint32_t *)(ram + (a)))

static void fresh(uint32_t radar, uint32_t begin, uint32_t end)
{
    uint32_t i;
    for (i = 0; i < sizeof ram; i++) ram[i] = (uint8_t)(i * 7u + 1u);
    W(radar + 0x19C) = begin;
    W(radar + 0x1A0) = end;
    memcpy(before, ram, sizeof ram);
}

int main(void)
{
    const uint32_t radar = 0x20000, list = 0x30000;
    uint32_t i, k, changed;

    check(ma2_pic_is_object(0x01FA2FB0u, 0x00463FD8u), "an object on the heap with a table in the program is drawn");
    check(ma2_pic_is_object(0x00520000u, 0x0045C498u), "and one inside the program");
    check(!ma2_pic_is_object(0, 0), "the report's empty entry is not drawn");
    check(!ma2_pic_is_object(0x01FA2FB0u, 0), "a cleared block is not drawn");
    check(!ma2_pic_is_object(0x01FA2FB0u, 0xCAFEBABEu), "a freed block is not drawn");
    check(!ma2_pic_is_object(0x01FA2FB0u, 0x01FA3000u), "a block whose first word points into the heap is not drawn");
    check(!ma2_pic_is_object(0x3F800000u, 0x00463FD8u), "a number is no object");
    check(!ma2_pic_is_object(0x01FA2FB2u, 0x00463FD8u), "an odd address is no object");

    for (k = 0; k <= 40; k += 8) {
        fresh(radar, list, list + k * MA2_ICON_BYTES);
        check(ma2_icons_forget(ram, radar) == k, "every icon of the list forgets its picture");
        for (i = 0, changed = 0; i < sizeof ram; i++) changed += ram[i] != before[i];
        for (i = 0; i < k; i++) {
            uint32_t at = list + i * MA2_ICON_BYTES + MA2_ICON_PICTURE, b;
            check(W(at) == 0, "no old pointer is left");
            for (b = 0; b < 4; b++) changed -= before[at + b] != 0;
        }
        check(changed == 0, "nothing else changed");
    }
    {
        static const uint32_t bad[][2] = { { 0, 0 }, { 0, 0x30000 }, { 0x30000, 0x30000 }, { 0x30058, 0x30000 }, { 0x30000, 0x30001 },
                                           { 0x30000, 0x30030 }, { 0x30000, 0x3F000000 }, { 0xCAFEBABE, 0xABCDEF01 }, { 0x30000, 0x30000 + 0x2C * 4097 } };
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            fresh(radar, bad[i][0], bad[i][1]);
            check(ma2_icons_forget(ram, radar) == 0 && !memcmp(ram, before, sizeof ram), "two words that are no list change nothing");
        }
        check(ma2_icons_forget(ram, 0) == 0 && ma2_icons_forget(ram, 0x03FFFF00u) == 0, "no radar, no change");
    }
    printf("empty_picture_test: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
