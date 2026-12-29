/* disc_thread.cpp: a cache of the disc's sectors with a thread that reads ahead (PANDORY_DISC_THREAD, 0 = off).
 * Reading from the card and unpacking a CHD block stop the emulated CPU; when a game reads on from where it stopped, or music
 * plays from the disc, the next blocks are ready. */
#include "imgread/common.h"
#ifdef TARGET_PANDORY
#include "pandory/pandory.h"
#include "pandory/disc_thread.h"
#include <pthread.h>

enum { SECTORS = 16, BLOCKS = 32, AHEAD = 4, STREAMS = 2 };
struct Block
{
	u32 number, fmt;            /* fmt 0: empty */
	bool loading;
	u32 used;                   /* when, for replacing the oldest */
	u32 there;                  /* a bit for each sector that is on the disc */
	u8 data[SECTORS * 2352];
};
static Block* blocks;
static u32 now;
static struct { u32 next, fmt; } streams[STREAMS];  /* data and music: where the last read ended */
static struct { u32 number, end, fmt; } want[STREAMS];
static Disc* the_disc;
static bool main_waits, started;
static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER,   /* everything above */
	disc_lock = PTHREAD_MUTEX_INITIALIZER;                 /* the image file. Taken without holding `lock` */
static pthread_cond_t work = PTHREAD_COND_INITIALIZER, loaded = PTHREAD_COND_INITIALIZER;

static Block* find(u32 number, u32 fmt)
{
	for (int i = 0; i < BLOCKS; i++) if (blocks[i].fmt == fmt && blocks[i].number == number) return &blocks[i];
	return NULL;
}

/* with `lock` held, which is given back while the file is read */
static Block* load(u32 number, u32 fmt)
{
	Block* b = NULL;
	for (int i = 0; i < BLOCKS; i++) if (!blocks[i].loading && (!b || (b->fmt && (!blocks[i].fmt || (s32)(blocks[i].used - b->used) < 0)))) b = &blocks[i];
	b->number = number; b->fmt = fmt; b->loading = true; b->used = ++now;
	Disc* d = the_disc;
	pthread_mutex_unlock(&lock);
	u32 there = 0;
	pthread_mutex_lock(&disc_lock);
	for (u32 i = 0; i < SECTORS; i++)
	{
		const u32 fad = number * SECTORS + i;
		bool on = false;
		for (size_t t = 0; t < d->tracks.size(); t++)
			on |= d->tracks[t].file && fad >= d->tracks[t].StartFAD && (fad <= d->tracks[t].EndFAD || !d->tracks[t].EndFAD);
		if (!on) continue;
		d->ReadSectors(fad, 1, b->data + i * fmt, fmt);
		there |= 1 << i;
	}
	pthread_mutex_unlock(&disc_lock);
	pthread_mutex_lock(&lock);
	b->there = there;
	b->loading = false;
	pthread_cond_broadcast(&loaded);
	return b;
}

static void* reader(void*)
{
	pandory_thread("disc", -2);
	pthread_mutex_lock(&lock);
	for (;;)
	{
		int s = -1;
		if (!main_waits)
			for (int i = 0; i < STREAMS; i++) if (the_disc && want[i].number < want[i].end) { s = i; break; }
		if (s < 0) { pthread_cond_wait(&work, &lock); continue; }
		const u32 n = want[s].number++, fmt = want[s].fmt;
		if (!find(n, fmt)) load(n, fmt);
	}
	return NULL;
}

void disc_read(Disc* d, u32 fad, u32 count, u8* dst, u32 fmt)
{
	if (!popt.disc_thread || !fmt || fmt > 2352 || count > 4 * SECTORS)
	{
		pthread_mutex_lock(&disc_lock);
		d->ReadSectors(fad, count, dst, fmt);
		pthread_mutex_unlock(&disc_lock);
		return;
	}
	const u64 t = pandory_profiling ? pandory_ns() : 0;
	if (!blocks) blocks = (Block*)calloc(BLOCKS, sizeof(Block));
	if (!started) { started = true; pthread_create(&thread, NULL, reader, NULL); }
	pthread_mutex_lock(&lock);
	the_disc = d;
	const u32 start = fad, stream = fmt == 2352;
	while (count)
	{
		const u32 number = fad / SECTORS, from = fad % SECTORS, n = std::min(count, SECTORS - from), bits = ((1u << n) - 1) << from;
		Block* b = find(number, fmt);
		if (!b) { main_waits = true; b = load(number, fmt); main_waits = false; }
		while (b->loading) pthread_cond_wait(&loaded, &lock);
		b->used = ++now;
		if ((b->there & bits) == bits) memcpy(dst, b->data + from * fmt, n * fmt);
		else
		{
			pthread_mutex_lock(&disc_lock);         /* past the end of a track: what it always did */
			d->ReadSectors(fad, n, dst, fmt);
			pthread_mutex_unlock(&disc_lock);
		}
		fad += n; dst += n * fmt; count -= n;
	}
	if (streams[stream].next == start && streams[stream].fmt == fmt)
	{
		const u32 number = (fad + SECTORS - 1) / SECTORS;
		want[stream].number = number; want[stream].end = number + AHEAD; want[stream].fmt = fmt;
	}
	else want[stream].number = want[stream].end = 0;
	streams[stream].next = fad; streams[stream].fmt = fmt;
	pthread_cond_signal(&work);
	pthread_mutex_unlock(&lock);
	if (t) pprof.sh4_wait_disc += pandory_ns() - t;
}

void disc_forget()
{
	if (!blocks) return;
	pthread_mutex_lock(&lock);
	the_disc = NULL;
	memset(want, 0, sizeof(want));
	memset(streams, 0, sizeof(streams));
	for (int i = 0; i < BLOCKS; i++)
	{
		while (blocks[i].loading) pthread_cond_wait(&loaded, &lock);
		blocks[i].fmt = 0;
	}
	pthread_mutex_unlock(&lock);
}
#endif
