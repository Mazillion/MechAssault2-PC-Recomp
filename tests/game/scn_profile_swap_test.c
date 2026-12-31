/* 1.2.8: a custom mission never changes the campaign part of the pilot's record. Coming in (prof_custom), +0x60 to the end of
 * the record and the checkpoint mark (bit 2 of +0x5C) go out whole and an empty part comes in; leaving (prof_swap, as
 * ma2_scn_custom_leave does) puts them back. Writes below are what a won custom mission leaves: its 'Mech, armour, upgrades,
 * paint (+0xA0..+0xF3) and a checkpoint. 1.2.7 kept only +0x60..+0x9F. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_ram[0x1000];
#define MEM32(va) (*(uint32_t *)(g_ram + (va)))
#define MEM8(va)  (*(uint8_t *)(g_ram + (va)))
static unsigned total, failed;
#define check(c, d) do { ++total; if (!(c)) { ++failed; printf("FAIL line %d: %s\n", __LINE__, d); } } while (0)

#define PROFILE_SIZE 0x11Cu   /* checked against the game below */
static uint8_t g_prof_snap[4][PROFILE_SIZE - 0x60u];   /* as in ma2_scenario.c */
static uint32_t g_prof_ckpt[4];
#undef PROFILE_SIZE
#include "scn_profile_swap_test_slice.inc"

int main(void)
{
    static uint8_t before[0x11C * 2];
    check(PROFILE_SIZE == 0x11Cu && sizeof g_prof_snap[0] == PROFILE_SNAP_LEN, "the record size the swap keeps");
    for (int way = 0; way < 2; way++) {
        for (uint32_t i = 0; i < sizeof before; i++) g_ram[i] = (uint8_t)(i * 7u + 11u);
        MEM32(0x5C) = way ? 7u : 3u;            /* Invert + Vibration, with and without a campaign checkpoint */
        memcpy(before, g_ram, sizeof before);
        for (uint32_t p = 0; p < 2; p++) prof_custom(p * PROFILE_SIZE, p, 4u, 1);
        check(!(MEM32(0x5C) & 4u), "the campaign's checkpoint is not offered in a custom mission");
        check((MEM32(0x5C) & 3u) == 3u, "Invert and Vibration stay the pilot's");
        check(MEM32(0xA0) == 0 && MEM32(0x9C) == 0, "the campaign's 'Mech is not carried into a custom mission");
        check(MEM32(0x64) == 4u && MEM32(0x60) == 0, "every custom mission unlocked");
        for (uint32_t i = 0xA0; i < 0xF4; i++) MEM8(i) = 0xEE;   /* a win: its 'Mech, armour, upgrades, paint */
        MEM32(0x9C) = 1; MEM32(0x5C) |= 4u; MEM32(0x94) = 0;      /* and a checkpoint */
        prof_custom(0, 0, 4u, 0);                                 /* the picker opened again */
        for (uint32_t p = 0; p < 2; p++) prof_swap(p * PROFILE_SIZE, p);   /* left */
        check(!memcmp(before, g_ram, sizeof before), "left: both whole records are the campaign's again");
    }
    printf("scn_profile_swap_test: %u checks, %u failures\n", total, failed);
    return failed != 0 || total == 0;
}
