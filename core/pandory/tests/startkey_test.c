/* gcc -I../ startkey_test.c && ./a.out : "start keys ok". Built with -DSK_HOLD=2 it must fail. */
#include <stdio.h>
#include "pandory_startkey.h"
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
int main(void) {
    int len, t;
    for (len = 1; len <= 30; len++) {           /* every press length: once, late by the hold, at least the pulse */
        StartKey k = { 0 };
        int on = 0, first = -1, edges = 0, was = 0;
        for (t = 0; t < 60; t++) { const int s = sk_step(&k, t < len); if (s) { on++; if (first < 0) first = t; } if (s && !was) edges++; was = s; }
        CHECK(first == 6, "len %d: first at %d", len, first);
        CHECK(edges == 1, "len %d: %d presses", len, edges);
        CHECK(on >= SK_PULSE && (len < 12 || on == len - 6), "len %d: on for %d", len, on);
    }
    {   /* a chord 3 steps apart: nothing for either, dead until let go, then works again */
        StartKey a = { 0 }, b = { 0 };
        for (t = 0; t < 40; t++) {
            int x, y;
            if (t == 3) { sk_cancel(&a); sk_cancel(&b); }
            x = sk_step(&a, t < 20); y = sk_step(&b, t >= 3 && t < 25);
            CHECK(!x && !y, "chord leaks at %d", t);
        }
        for (t = 0; t < 10; t++) if (sk_step(&a, t < 2)) break;
        CHECK(t == 6, "a press after a chord comes at %d", t);
    }
    {   /* the second key pressed in the very step of the cancel */
        StartKey k = { 0 };
        sk_cancel(&k);
        for (t = 0; t < 30; t++) CHECK(!sk_step(&k, t < 25), "held through a cancel, on at %d", t);
    }
    puts(bad ? "start keys BROKEN" : "start keys ok");
    return bad != 0;
}
