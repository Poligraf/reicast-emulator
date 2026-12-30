/* pandory_flash.h: the console's settings in the flash memory, pure, tested by tests/flash_test.c.
 * The BIOS asks for the date, and a cabinet player is stuck there, when the clock and the date kept in the flash do not fit.
 * So at every start: the date in the flash = the clock; the video standard NTSC (60 Hz: the cabinet's screen); no autostart block.
 * A flash without a console's data (no dc_flash.bin) becomes an American one.
 *   0x1A000, 0x1A0A0  five digits: .. region language broadcast, "Dreamcast"
 *   0x1C000, 16 KB    blocks of 64 bytes: the header, then blocks with an id and a CRC, the latest one counts; the last 64 bytes are a
 *                     bit for each block, 0 = used */
#ifndef PANDORY_FLASH_H
#define PANDORY_FLASH_H
#include <string.h>
enum { FL_FACTORY = 0x1A000, FL_USER = 0x1C000, FL_USER_SIZE = 0x4000, FL_BLOCKS = FL_USER_SIZE / 64 - 2, FL_SYSCFG = 5 };

static inline unsigned fl_crc(const unsigned char *b) {
    unsigned n = 0xFFFF;
    int i, c;
    for (i = 0; i < 62; i++) for (n ^= (unsigned)b[i] << 8, c = 0; c < 8; c++) n = (n & 0x8000 ? n << 1 ^ 0x1021 : n << 1) & 0xFFFF;
    return ~n & 0xFFFF;
}
static inline int fl_used(const unsigned char *u, int i) { return !(u[FL_USER_SIZE - 64 + i / 8] & 0x80 >> i % 8); }
/* the latest good block with this id, or 0 */
static inline unsigned char *fl_find(unsigned char *u, unsigned id) {
    int i;
    for (i = FL_BLOCKS - 1; i >= 0; i--) {
        unsigned char *b = u + 64 * (i + 1);
        if (fl_used(u, i) && (b[0] | b[1] << 8) == (int)id && fl_crc(b) == (unsigned)(b[62] | b[63] << 8)) return b;
    }
    return 0;
}
/* 1: the flash had a console's data, 0: it was made */
static inline int pandory_flash_fix(unsigned char *flash, unsigned rtc) {
    unsigned char *u = flash + FL_USER, *b;
    const int had = !memcmp(flash + FL_FACTORY + 5, "Dreamcast", 9);
    unsigned crc;
    int i;
    if (!had) for (i = 0; i < 2; i++) memcpy(flash + FL_FACTORY + 0xA0 * i, "00110Dreamcast  ", 16);
    flash[FL_FACTORY + 4] = flash[FL_FACTORY + 0xA4] = '0';
    if (memcmp(u, "KATANA_FLASH____\2", 17)) {
        memset(u, 0xFF, FL_USER_SIZE);
        memcpy(u, "KATANA_FLASH____\2", 18); /* with the 0 after it */
    }
    b = fl_find(u, FL_SYSCFG);
    if (!b) {
        for (i = 0; i < FL_BLOCKS && fl_used(u, i); i++) {}
        if (i == FL_BLOCKS) i = 0;           /* full and without one: the oldest makes room */
        u[FL_USER_SIZE - 64 + i / 8] &= ~(0x80 >> i % 8);
        b = u + 64 * (i + 1);
        memset(b, 0xFF, 64);
        b[0] = FL_SYSCFG; b[1] = 0;
        b[7] = 1;                            /* English */
        b[8] = 0;                            /* stereo */
        b[9] = 0;                            /* a disc starts by itself */
    }
    b[2] = rtc; b[3] = rtc >> 8; b[4] = rtc >> 16; b[5] = rtc >> 24;
    crc = fl_crc(b);
#ifdef BREAK                                 /* the test's mutant: a block with a wrong CRC */
    crc ^= 1;
#endif
    b[62] = crc; b[63] = crc >> 8;
    return had;
}
#endif
