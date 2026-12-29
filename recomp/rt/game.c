/*
 * What the runtime knows about the game itself: which build it is and where things are.
 * Addresses are written as v1.0 addresses (as in the notes) and mapped with A(), which
 * adds SHIFT.
 */
#include "rtint.h"
#include "game.h"

int game_build;
uint32_t A(uint32_t v10) {
    if (game_build != 11) return v10 + SHIFT;
    static const uint32_t map[][2] = {
        /* code */
        { 0x61914, 0x61ca4 }, { 0xa7a1c, 0xa7e24 }, { 0x8ec10, 0x8eff0 }, { 0x5ed89, 0x5f111 }, { 0x5ed3e, 0x5f0c6 },
        { 0x5ed3f, 0x5f0c7 }, { 0xcb65e, 0xcba9e }, { 0xc3334, 0xc3774 }, { 0xc32b0, 0xc36f0 }, { 0x5866a, 0x58872 }, { 0x139903, 0x1398e7 }, { 0x139a04, 0x1399e8 }, { 0x1765ec, 0x1765e4 },
        /* data (moves differ: mostly -16 bytes, some -8, -32) */
        { 0x134c9d, 0x134c7d }, { 0x1765e8, 0x1765e0 }, { 0x176cf3, 0x176ceb }, { 0x1771a8, 0x177198 }, { 0x176f20, 0x176f10 },
        { 0x1771ba, 0x1771aa }, { 0x15b630, 0x15b620 }, { 0x15b5b0, 0x15b5a0 }, { 0x2196d4, 0x2196c4 }, { 0x2196d6, 0x2196c6 },
        { 0x2196f2, 0x2196e2 }, { 0x2196f4, 0x2196e4 }, { 0x181116, 0x181106 }, { 0x181086, 0x181076 }, { 0x171d08, 0x171cf8 },
        { 0x1810cd, 0x1810bd }, { 0x18110c, 0x1810fc }, { 0x1812ec, 0x1812dc }, { 0x181073, 0x181063 },
        { 0x176548, 0x176540 },   /* music stream sample structs */
        { 0x139734, 0x139718 }, { 0x139736, 0x13971a }, { 0x139738, 0x13971c },   /* in-flight map: x, y, zoom (widescreen) */
        { 0x1397f4, 0x1397d8 }, { 0x1397f8, 0x1397dc }, { 0x1397fc, 0x1397e0 }, { 0x139800, 0x1397e4 },   /* information bar pictures: x, y, width, height */
        { 0xcbc7c, 0xcc0bc },     /* SOS stop sample */
        { 0x5b964, 0x5bb61 },     /* stop and forget the radio voice */
        { 0x132c18, 0x132c10 }, { 0x132c20, 0x132c18 },   /* outside-view zoom factors (constants, -8) */
        { 0x17663c, 0x176634 },   /* music on (the music slider) */
        { 0x15b6c0, 0x15b6b4 },   /* the player's plane (fuel, throttle: v1.0 0x37f5c = v1.1 0x3814c) */
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (map[i][0] == v10) return map[i][1] + SHIFT;
    if (v10 >= 0x135000 && v10 < 0x286000) return v10 - 0x10 + SHIFT;   /* game data from 0x135000 on moved down 16 bytes */
    return v10 + SHIFT;
}
