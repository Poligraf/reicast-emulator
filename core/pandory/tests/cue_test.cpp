/* cue_test.cpp: cue_parse on made-up sheets: where each track starts, what its first and last sector hold, and that damaged sheets are
 * refused with a reason. Built like disc_test.cpp, with core/deps/coreio/coreio.cpp; -DBREAK_PAUSE must fail. Argument: an empty folder. */
#include "pandory/cue.cpp"
#include <unistd.h>
u8 q_subchannel[96]; Disc* disc;
static string why; static int bad, tests;
void disc_error(const char* w) { why = w; }
int msgboxf(const wchar*, unsigned int, ...) { return 0; }
void os_DebugBreak() { abort(); }
string OS_dirname(string f) { return f.substr(0, f.rfind('/') + 1); }
bool ConvertSector(u8* in, u8* out, int from, int to, int) { memcpy(out, in + (from == 2352 && to == 2048 ? 16 : 0), to); return true; }
static string dir;
#define CHECK(c, ...) do { tests++; if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); puts(""); } } while (0)
/* every sector begins with its file's number and its own */
static void bin(const char* name, u32 id, u32 sectors, u32 size)
{
	FILE* f = fopen((dir + name).c_str(), "wb");
	vector<u8> s(size, 0xEE);
	for (u32 i = 0; i < sectors; i++) { ((u32*)&s[0])[0] = id; ((u32*)&s[0])[1] = i; fwrite(&s[0], size, 1, f); }
	fclose(f);
}
static Disc* sheet(const char* text)
{
	FILE* f = fopen((dir + "t.cue").c_str(), "wb"); fputs(text, f); fclose(f);
	why.clear();
	return cue_parse((dir + "t.cue").c_str());
}
static void at(Disc* d, u32 track, u32 fad, u32 id, u32 sector)
{
	u8 b[2448]; SectorFormat sf; SubcodeFormat sub;
	memset(b, 0, sizeof(b));
	CHECK(d->tracks.size() > track && d->tracks[track].StartFAD == fad, "track %u starts at %u, not %u", track + 1, d->tracks.size() > track ? d->tracks[track].StartFAD : 0, fad);
	CHECK(d->ReadSector(fad, b, &sf, 0, &sub) && ((u32*)b)[0] == id && ((u32*)b)[1] == sector, "FAD %u: file %u sector %u, not %u %u", fad, ((u32*)b)[0], ((u32*)b)[1], id, sector);
}
#define T(n, kind) "  TRACK " n " " kind "\r\n"
#define I0 "    INDEX 00 00:00:00\r\n"
#define I1(t) "    INDEX 01 " t "\r\n"
int main(int argc, char** argv)
{
	dir = string(argv[1]) + "/";
	bin("a (1).bin", 1, 300, 2352); bin("a (2).bin", 2, 450, 2352); bin("a (3).bin", 3, 1000, 2352); bin("a (4).bin", 4, 500, 2352); bin("a (5).bin", 5, 700, 2352);
	bin("iso.bin", 6, 100, 2048); bin("one.bin", 7, 900, 2352); bin("none.bin", 8, 0, 2352);
	const string low = "REM SINGLE-DENSITY AREA\r\nFILE \"a (1).bin\" BINARY\r\n" T("01", "MODE1/2352") I1("00:00:00") "FILE \"a (2).bin\" BINARY\r\n" T("02", "AUDIO") I0 I1("00:02:00") "REM HIGH-DENSITY AREA\r\n";
	/* three tracks; and five, the last one after a pause of three seconds */
	Disc* d = sheet((low + "FILE \"a (3).bin\" BINARY\r\n" T("03", "MODE1/2352") I1("00:00:00")).c_str());
	CHECK(d && d->tracks.size() == 3 && d->type == GdRom && d->sessions.size() == 2, "three tracks: %s", why.c_str());
	if (d) { at(d, 0, 150, 1, 0); at(d, 1, 150 + 300 + 150, 2, 150); at(d, 2, 45150, 3, 0); CHECK(d->tracks[0].CTRL == 4 && !d->tracks[1].CTRL && d->tracks[2].CTRL == 4, "kinds"); delete d; }
	d = sheet((low + "FILE \"a (3).bin\" BINARY\r\n" T("03", "MODE1/2352") I1("00:00:00") "FILE \"a (4).bin\" BINARY\r\n" T("04", "AUDIO") I0 I1("00:02:00")
		"FILE \"a (5).bin\" BINARY\r\n" T("05", "MODE1/2352") I0 I1("00:03:00")).c_str());
	CHECK(d && d->tracks.size() == 5, "five tracks: %s", why.c_str());
	if (d) { at(d, 2, 45150, 3, 0); at(d, 3, 45150 + 1000 + 150, 4, 150); at(d, 4, 45150 + 1500 + 225, 5, 225); delete d; }
	/* one file with several tracks; no quotes; 2048 byte sectors */
	d = sheet("FILE one.bin BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 00 00:04:00\n    INDEX 01 00:06:10\n");
	CHECK(d && d->tracks.size() == 2 && d->type == CdRom_XA, "one file: %s", why.c_str());
	if (d) { at(d, 0, 150, 7, 0); at(d, 1, 150 + 460, 7, 460); delete d; }
	d = sheet("FILE \"iso.bin\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
	CHECK(d && d->tracks.size() == 1, "2048: %s", why.c_str());
	if (d) { at(d, 0, 150, 6, 0); delete d; }
	/* refused, with a reason */
	const string bads[] = { low, low + "FILE \"a (9).bin\" BINARY\r\n" T("03", "MODE1/2352") I1("00:00:00"), low + "FILE \"a (3).bin\" BINARY\r\n" T("03", "CDG") I1("00:00:00"),
		low + "FILE \"none.bin\" BINARY\r\n" T("03", "MODE1/2352") I1("00:00:00"), low + "FILE \"a (3).bin\" BINARY\r\n" T("03", "MODE1/2352") I1("xx"), "", "\1\2\3 garbage \"", "INDEX 01 00:00:00\n", "TRACK\nFILE\nINDEX\n" };
	for (u32 i = 0; i < sizeof(bads) / sizeof(bads[0]); i++) { d = sheet(bads[i].c_str()); CHECK(!d && !why.empty(), "damaged sheet %u was taken", i); delete d; }
	CHECK(!cue_parse((dir + "nothing.cue").c_str()), "a sheet that is not there"); why.clear();
	CHECK(!cue_parse((dir + "a (1).bin").c_str()) && why.empty(), "not a .cue");
	printf("cue_test: %d checks, %d wrong\n", tests, bad);
	return bad != 0;
}
