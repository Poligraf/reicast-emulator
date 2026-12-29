/* pandory_startkey.h: the cabinet's Start keys (1 and 2), pure (the clock is the steps), tested by tests/startkey_test.c.
 *  - 1 and 2 pressed together open and close the menu (a cabinet may have no Select). So that the first of the two does nothing
 *    in the game, a press is held back SK_HOLD steps (100 ms); if the chord comes meanwhile, sk_cancel drops it.
 *  - A tap shorter than that still reaches the game: Start is given for at least SK_PULSE steps. */
#ifndef PANDORY_STARTKEY_H
#define PANDORY_STARTKEY_H
#ifndef SK_HOLD
#define SK_HOLD 6
#endif
#define SK_PULSE 5
typedef struct { int run, age, was, blocked; } StartKey;

static inline int sk_step(StartKey *k, int down) {
    const int pressed = down && !k->was;
    int age, on;
    k->was = down;
    if (k->blocked) { k->blocked = down; return 0; } /* after a chord or a menu: nothing until it is let go */
    if (!k->run) {
        if (!pressed) return 0;
        k->run = 1; k->age = 0;
    }
    age = k->age++;
    if (age < SK_HOLD) return 0;
    on = down || age < SK_HOLD + SK_PULSE;
    if (!on) k->run = 0;
    return on;
}
static inline void sk_cancel(StartKey *k) { k->run = 0; k->blocked = 1; }
#endif
