// g++ -std=c++11 -I.. disc_set_test.cpp && ./a.out : "disc set ok"
#include "disc_set.h"
#include <cstdio>
static int bad;
static void is(bool got, bool want, const char* what) { if (got != want) { printf("FAIL %s\n", what); bad++; } }
int main()
{
	std::string r;
	is(disc_sibling("Shenmue (USA) (Disc 1)", "Shenmue (USA) (Disc 2)"), true, "Redump names");
	is(disc_sibling("shenmue disc1", "Shenmue Disc2"), true, "case, no space");
	is(disc_sibling("D2_CD_1", "D2_CD_4"), true, "underscores");
	is(disc_sibling("Shenmue (USA) (Disc 1)", "Shenmue (USA) (Disc 1)"), false, "itself");
	is(disc_sibling("Shenmue (USA) (Disc 1)", "Shenmue II (USA) (Disc 2)"), false, "another game");
	is(disc_sibling("Shenmue (USA) (Disc 1)", "Shenmue (Europe) (Disc 2)"), false, "another region");
	is(disc_sibling("Crazy Taxi", "Crazy Taxi 2"), false, "a sequel");
	is(disc_sibling("Discworld 1", "Discworld 2"), false, "a word that begins with disc");
	is(disc_sibling("Game (Disc 1)", "Game"), false, "no number");
	is(disc_number("Game (Disc 12)", r) != 0, false, "two digits");
	is(disc_number("", r) != 0 || disc_number("disc", r) != 0 || disc_number("cd ", r) != 0, false, "short names");
	if (!bad) puts("disc set ok");
	return bad != 0;
}
