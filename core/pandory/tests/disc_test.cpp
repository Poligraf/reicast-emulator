/* disc_test.cpp: disc_read against Disc::ReadSectors on a made-up disc: runs of reads, jumps, two streams, ends of tracks.
 * g++ -std=gnu++11 -pthread -DTARGET_PANDORY <flags of the build> -Icore -Icore/deps core/pandory/tests/disc_test.cpp */
#include "pandory/disc_thread.cpp"
#include <unistd.h>
PandoryOpt popt; PandoryProf pprof; bool pandory_profiling; u8 q_subchannel[96]; Disc* disc;
u64 pandory_ns() { return 0; }
void pandory_thread(const char*, int) {}
int msgboxf(const wchar*, unsigned int, ...) { return 0; }
void os_DebugBreak() { abort(); }
bool ConvertSector(u8* in, u8* out, int from, int to, int) { memcpy(out, in + (from == 2352 && to == 2048 ? 16 : 0), to); return true; }
static u32 file_reads;
struct Fake : TrackFile
{
	u32 fmt, salt;
	Fake(u32 f, u32 s) : fmt(f), salt(s) {}
	virtual void Read(u32 fad, u8* dst, SectorFormat* sf, u8*, SubcodeFormat* sub)
	{
		file_reads++;
		for (u32 i = 0; i < fmt; i++) dst[i] = ((fad + salt) * 2654435761u >> (i % 24)) + i * 7;
		*sf = fmt == 2352 ? SECFMT_2352 : SECFMT_2048_MODE1; *sub = SUBFMT_NONE;
		if (fad % 13 == 0) usleep(20);
	}
};
int main(int argc, char** argv)
{
	popt.disc_thread = true;
	srand(argc > 1 ? atoi(argv[1]) : 1);
	freopen("/dev/null", "w", stdout);
	static u8 a[70 * 2352], b[70 * 2352];
	u32 bad = 0, reads = 0;
	for (int round = 0; round < 6; round++)
	{
		Disc* d = new Disc();
		const u32 start[4] = { 150, 1000 + round * 5, 3003, 6011 }, end[4] = { 700, 3002, 6010, 9000 }, fmt[4] = { 2048, 2352, 2048, 2352 };
		for (int i = 0; i < 4; i++) { Track t; t.StartFAD = start[i]; t.EndFAD = end[i]; t.file = new Fake(fmt[i], round * 1000); d->tracks.push_back(t); }
		u32 data = 3003, music = 6011;
		for (int n = 0; n < 4000; n++)
		{
			u32 fad, count, f;
			if (rand() % 4 == 0) { fad = music++; count = 1; f = 2352; if (rand() % 100 == 0 || music > 8990) music = 6011 + rand() % 2900; }
			else if (n < 40 || n > 3960) { fad = 4000 + n % 40; count = 3; f = 2048; }      /* the same place at the end and the start of a disc */
			else
			{
				if (rand() % 30 == 0) data = rand() % 9100;
				count = 1 + rand() % (rand() % 20 ? 32 : 70); fad = data; data += count; f = rand() % 200 ? 2048 : 2352;
			}
			memset(a, 0xCC, sizeof(a)); memset(b, 0xCC, sizeof(b));
			disc_read(d, fad, count, a, f);
			pthread_mutex_lock(&disc_lock); d->ReadSectors(fad, count, b, f); pthread_mutex_unlock(&disc_lock);
			for (u32 i = 0; i < count; i++)         /* 2048 bytes read as 2352: the rest was never defined */
				if (f == 2352 && ((fad + i >= 150 && fad + i <= 700) || (fad + i >= 3003 && fad + i <= 6010)))
					{ memset(a + i * f + 2048, 0, 304); memset(b + i * f + 2048, 0, 304); }
			reads++;
			if (memcmp(a, b, sizeof(a))) bad++;
		}
		disc_forget();
		delete d;
	}
	fprintf(stderr, "disc_test: %u reads, %u wrong\n", reads, bad);
	return bad != 0;
}
