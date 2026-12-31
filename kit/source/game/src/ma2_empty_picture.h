/* 1.2.8 (from 2.0): empty radar pictures (report MA2-PD4GMM: a crash in Mission_10 while the radar was drawn).
 *
 * Every picture of the radar is a MovieSpriteInstance (+4 holder, holder +8 movie, movie +0x3C frame table, 12 bytes a
 * frame, its texture object first). Its draw (sub_000B25F0) takes the texture out of the table and calls it at once: with
 * a zero there, sub_0007E5D0 crashed a few instructions later.
 *
 * 1. The guard: a frame whose texture is no object is not drawn, as the game itself does with a hidden sprite. An object
 *    lies in the console's memory and starts with a table of functions, and that lies in the game's program.
 * 2. Where such a picture can come from: MAComponentRadar's shutdown (sub_00203BD1) deletes its seven pictures but keeps its
 *    list of icons (+0x19C to +0x1A0, 0x2C bytes each, +0x20 the bare picture pointer, no use count). After the start of the
 *    next radar the old icons are drawn until the first collection (period +0x190), and their pointers lead into freed
 *    blocks that anything may own by then. So the shutdown now takes the pointers out of the icons. An icon without a
 *    picture is drawn as a plain dot by the game itself (0x00203FEE).
 *
 * Pure logic (tests/game/empty_picture_test.c). */
#ifndef MA2_EMPTY_PICTURE_H
#define MA2_EMPTY_PICTURE_H
#include <stdint.h>

#define MA2_PIC_RAM_LO   0x00010000u
#define MA2_PIC_RAM_HI   0x03FFFFF0u
#define MA2_PIC_HEAP_LO  0x00F80000u    /* the game's program ends below its heap */
#define MA2_ICON_BYTES   0x2Cu
#define MA2_ICON_PICTURE 0x20u
#define MA2_ICONS_MAX    4096u          /* far more than a radar holds: a longer list is not a list */

static inline int ma2_pic_in_ram(uint32_t va) { return va >= MA2_PIC_RAM_LO && va < MA2_PIC_RAM_HI && !(va & 3u); }

/* `functions`: the first word of the object, read only when the address is in memory */
static inline int ma2_pic_is_object(uint32_t texture, uint32_t functions)
{
    return ma2_pic_in_ram(texture) && functions >= MA2_PIC_RAM_LO && functions < MA2_PIC_HEAP_LO && !(functions & 3u);
}

/* how many icons lie between the two ends of the list; 0 when they can't be the ends of one */
static inline uint32_t ma2_icon_count(uint32_t begin, uint32_t end)
{
    if (!ma2_pic_in_ram(begin) || !ma2_pic_in_ram(end) || end <= begin || (end - begin) % MA2_ICON_BYTES) return 0;
    return (end - begin) / MA2_ICON_BYTES <= MA2_ICONS_MAX ? (end - begin) / MA2_ICON_BYTES : 0;
}

/* The shutdown's part, on the memory at `ram`: the icons of the radar at `radar` forget their pictures. Returns how many did. */
static inline uint32_t ma2_icons_forget(uint8_t *ram, uint32_t radar)
{
    uint32_t begin, n, i, had = 0;
    if (!ma2_pic_in_ram(radar) || !ma2_pic_in_ram(radar + 0x1A0u)) return 0;
    begin = *(uint32_t *)(ram + radar + 0x19Cu);
    n = ma2_icon_count(begin, *(uint32_t *)(ram + radar + 0x1A0u));
    for (i = 0; i < n; i++) {
        uint32_t *picture = (uint32_t *)(ram + begin + i * MA2_ICON_BYTES + MA2_ICON_PICTURE);
        had += *picture != 0;
        *picture = 0;
    }
    return had;
}
#endif
