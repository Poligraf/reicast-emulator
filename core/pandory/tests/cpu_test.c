/* gcc -I../ cpu_test.c && ./a.out : "cpu ok". A made-up cabinet: a game needs `work` of the main core at 100 percent, `wait` of it is only waiting.
 * Built with -DCPU_ROOM=0 it must fail: it would go up and down all the time. */
#include <stdio.h>
#include "pandory_cpu.h"
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
/* runs n steps; returns the last speed, *changes counts the steps that changed something in the second half */
static double play(CpuGov* g, double need, int n, int* changes)
{
	double speed = 100; int i, was;
	for (i = 0; i < n; i++)
	{
		const double load = need * (0.35 + 0.65 * g->now / 100);   /* measured: 85 percent take a tenth of the load away */
		speed = load > 100 ? 10000 / load : 100; was = g->now;
		cpu_step(g, speed, load < 100 ? 100 - load : 0, 0);
		if (changes && i >= n / 2) *changes += g->now != was;
	}
	return speed;
}
int main(void)
{
	{ CpuGov g = CPU_GOV_START; int c = 0; play(&g, 65, 500, &c); CHECK(g.now == 100 && !c, "a game with room to spare was slowed down to %d", g.now); }
	{ CpuGov g = CPU_GOV_START; cpu_step(&g, 50, 0, 0); CHECK(g.now == 100, "one slow moment is enough"); cpu_step(&g, 100, 40, 0); cpu_step(&g, 50, 0, 0); CHECK(g.now == 100, "two moments apart are enough"); }
	{ CpuGov g = CPU_GOV_START; int i; for (i = 0; i < 9; i++) cpu_step(&g, 60, 0, 30); CHECK(g.now == 100, "slowed down while the disc is read"); }
	{ CpuGov g = CPU_GOV_START; double s; s = play(&g, 111, 10, 0); CHECK(s >= 98 && g.now >= 78, "Space Channel 5: %.0f percent with %d after 20 seconds", s, g.now);
	  int c = 0; s = play(&g, 111, 600, &c); CHECK(s >= 98 && c <= 12, "Space Channel 5: %d changes in ten minutes", c); play(&g, 60, 200, 0); CHECK(g.now == 100, "not back at 100 in an easy part: %d", g.now); }
	{ CpuGov g = CPU_GOV_START; play(&g, 200, 60, 0); CHECK(g.now == CPU_LOWEST, "a much too heavy game: %d", g.now); int i; for (i = 0; i < 999; i++) { cpu_step(&g, i % 7 * 20, i % 11 * 10, i % 5 * 5); CHECK(g.now >= CPU_LOWEST && g.now <= 100, "out of range: %d", g.now); } }
	puts(bad ? "cpu BROKEN" : "cpu ok");
	return bad != 0;
}
