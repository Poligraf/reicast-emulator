/* pandory_cpu.h: how fast the emulated processor runs with KEEP FULL SPEED on, pure, tested by tests/cpu_test.c.
 * Many games wait for the next picture in a loop. On a cabinet that is too slow for a game it is this waiting that is emulated at great cost: with a
 * slower processor there is less of it (Space Channel 5 makes all its pictures with 55 percent). A game without room to spare makes fewer pictures
 * then, at the right speed, in place of slow motion. Games that run at full speed keep 100 percent. Called every two seconds. */
#ifndef PANDORY_CPU_H
#define PANDORY_CPU_H
/* 70: each instruction counts as one cycle here, a real console loses more to its memory, so this is about its real speed. At 55 percent Soulcalibur
 * crashed in 2 of 11 runs when it loaded a scene: the disc was faster than the code that unpacks. */
enum { CPU_LOWEST = 70, CPU_SLICE = 448 };
#ifndef CPU_ROOM
#define CPU_ROOM 15     /* percent of the time to spare before it gets faster again: a step up takes less than that */
#endif
typedef struct { int now, low, calm; } CpuGov;
#define CPU_GOV_START { 100, 0, 0 }
/* speed: percent of the console's; idle, disc: percent of the time the main core waited for the sound's clock, for the disc */
static inline int cpu_step(CpuGov* g, double speed, double idle, double disc)
{
	if (speed < 98 && disc < 10)
	{
		g->calm = 0;
		if (++g->low < 2) return g->now;                      /* one alone: something was loaded */
		int to = (int)(g->now * speed / 100);
		if (to > g->now - 3) to = g->now - 3;
		if (to < g->now - 15) to = g->now - 15;
		g->now = to < CPU_LOWEST ? CPU_LOWEST : to;
		g->low = 0;
		return g->now;
	}
	g->low = 0;
	if (g->now < 100 && idle >= CPU_ROOM)
	{
		if (++g->calm >= 5) { g->calm = 0; g->now = g->now > 96 ? 100 : g->now + 4; }
	}
	else g->calm = 0;
	return g->now;
}
#endif
