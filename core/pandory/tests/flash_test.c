/* gcc -I../ flash_test.c && ./a.out [a real dc_flash.bin ...] : "flash ok". Built with -DBREAK it must fail. */
#include <stdio.h>
#include <stdlib.h>
#include "pandory_flash.h"
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
static unsigned char f[0x20000], was[0x20000];
static unsigned date(void) { unsigned char *b = fl_find(f + FL_USER, FL_SYSCFG); return b ? b[2] | b[3] << 8 | b[4] << 16 | (unsigned)b[5] << 24 : 0; }
static int used(void) { int i, n = 0; for (i = 0; i < FL_BLOCKS; i++) n += fl_used(f + FL_USER, i); return n; }
int main(int argc, char **argv) {
    int i, k, n;
    for (k = 0; k < 2; k++) {                       /* no file: memory full of zeros or of ones */
        memset(f, k ? 0xFF : 0, sizeof f);
        CHECK(!pandory_flash_fix(f, 0x90D42345), "an empty flash taken for a real one");
        CHECK(!memcmp(f + FL_FACTORY, "00110Dreamcast", 14) && !memcmp(f + FL_FACTORY + 0xA0, "00110Dreamcast", 14), "factory digits");
        CHECK(date() == 0x90D42345 && used() == 1, "date %x, %d blocks", date(), used());
        for (i = 0; i < 1000; i++) CHECK(pandory_flash_fix(f, 0x90D42345 + i) && date() == 0x90D42345u + i, "start %d", i);
        CHECK(used() == 1, "a start uses a block: %d", used());
    }
    for (i = 0; i < FL_BLOCKS; i++) {               /* full of other blocks: it still finds a place */
        unsigned char *b = f + FL_USER + 64 * (i + 1); unsigned c;
        f[FL_USER + FL_USER_SIZE - 64 + i / 8] &= ~(0x80 >> i % 8);
        memset(b, 0, 64); b[0] = 0xE0; c = fl_crc(b); b[62] = c; b[63] = c >> 8;
    }
    pandory_flash_fix(f, 77); CHECK(date() == 77 && used() == FL_BLOCKS, "full flash: %u", date());
    for (k = 1; k < argc; k++) {                    /* real ones: nothing else changes */
        FILE *in = fopen(argv[k], "rb");
        if (!in || fread(f, 1, sizeof f, in) != sizeof f) { printf("FAIL: %s\n", argv[k]); return 1; }
        fclose(in);
        memcpy(was, f, sizeof f);
        CHECK(pandory_flash_fix(f, 0x90D42345) && date() == 0x90D42345, "%s: date", argv[k]);
        for (i = n = 0; i < (int)sizeof f; i++) n += f[i] != was[i];
        CHECK(n <= 8, "%s: %d bytes changed", argv[k], n);
        CHECK(!memcmp(f + FL_FACTORY, was + FL_FACTORY, 4), "%s: region or language changed", argv[k]);
    }
    puts(bad ? "flash BROKEN" : "flash ok");
    return bad != 0;
}
