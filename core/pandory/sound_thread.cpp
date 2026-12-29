/* sound_thread.cpp: the ARM7, the AICA's timers and the mixer on a core of their own.
 *
 * The SH4 thread asks for a slice of 32 samples each time AicaUpdate is due and goes on; it waits only when the sound thread
 * is LAG slices behind (2 ms). The two sides share what they share in the console:
 *   sound RAM            directly. A store is preceded by a barrier, so data arrives before the flag that announces it
 *   registers, writes    in the order they were made, between two slices, by the sound thread
 *   registers, reads     after the sound thread has caught up
 *   MCIEB, MCIPD, MCIRE  (the interrupt to the SH4) directly, with atomic operations; an SH4 interrupt handler that clears
 *                        its cause must not see it again
 *   ARM7 reset           after the sound thread has caught up: the game loads a new program next
 *   CD audio             read by the SH4 thread, which owns the disc
 */
#include "types.h"
#ifdef TARGET_PANDORY
#include "pandory/pandory.h"
#include "pandory/sound_thread.h"
#include "hw/aica/aica_if.h"
#include "hw/aica/sgc_if.h"
#include <pthread.h>

void UpdateSh4Ints();
void libCore_CDDA_Sector(s16* sector);

enum { QUEUE = 1024, LAG = 3, SECTOR = 2352 / 2, SECTORS = 4 };
struct Entry { u16 kind, addr; u32 data; };         /* kind: 0 a slice, 1/2 the size of a register write */
static Entry queue[QUEUE];
static u32 wr, rd;                                  /* running counts */
static u32 posted, finished;                        /* slices */
static bool sleeping, waiting, quit, running;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER, progress = PTHREAD_COND_INITIALIZER;
static pthread_t thread;
static __thread bool on_worker;
static u32 ints_changed;

static s16 sectors[SECTORS][SECTOR];
static u32 sectors_read, sectors_used;

template<class T> static T get(T& v) { return __atomic_load_n(&v, __ATOMIC_SEQ_CST); }
template<class T> static void set(T& v, T n) { __atomic_store_n(&v, n, __ATOMIC_SEQ_CST); }

static bool threaded() { return popt.sound_thread && !settings.aica.NoBatch; }

static void slice()
{
	const u64 t = pandory_profiling ? pandory_ns() : 0, w = pprof.snd_wait;
	UpdateArm(512 * 32);
	UpdateAica(32);
	if (!t) return;
	const u64 now = pprof.snd_wait;                 /* (the profile may have cleared it) */
	pprof.snd_busy += pandory_ns() - t - (now >= w ? now - w : now);
}

static void* worker(void*)
{
	on_worker = true;
	pandory_thread("snd", 3);
	for (;;)
	{
		if (get(wr) == rd)
		{
			pthread_mutex_lock(&lock);
			set(sleeping, true);
			while (get(wr) == rd && !quit) pthread_cond_wait(&work, &lock);
			set(sleeping, false);
			const bool end = get(wr) == rd;
			pthread_mutex_unlock(&lock);
			if (end) return 0;
		}
		const Entry e = queue[rd % QUEUE];
		if (e.kind) libAICA_WriteReg(e.addr, e.data, e.kind);
		else
		{
			slice();
			set(finished, finished + 1);
		}
		set(rd, rd + 1);
		if (get(waiting))
		{
			pthread_mutex_lock(&lock);
			pthread_cond_signal(&progress);
			pthread_mutex_unlock(&lock);
		}
	}
}

/* SH4 thread: until the worker is this far */
static void wait_for(const u32& count, u32 value)
{
	if ((s32)(get((u32&)count) - value) >= 0) return;
	const u64 t = pandory_profiling ? pandory_ns() : 0;
	pthread_mutex_lock(&lock);
	set(waiting, true);
	while ((s32)(get((u32&)count) - value) < 0) pthread_cond_wait(&progress, &lock);
	set(waiting, false);
	pthread_mutex_unlock(&lock);
	if (t) pprof.sh4_wait_snd += pandory_ns() - t;
}

static void post(u16 kind, u16 addr, u32 data)
{
	if (!running)
	{
		quit = false;
		if (pthread_create(&thread, NULL, worker, NULL)) die("no sound thread");
		running = true;
	}
	wait_for(rd, wr + 1 - QUEUE);
	const Entry e = { kind, addr, data };
	queue[wr % QUEUE] = e;
	set(wr, wr + 1);
	if (get(sleeping))
	{
		pthread_mutex_lock(&lock);
		pthread_cond_signal(&work);
		pthread_mutex_unlock(&lock);
	}
}

void snd_sync() { if (running && !on_worker) wait_for(rd, wr); }

void snd_stop()
{
	if (!running) return;
	pthread_mutex_lock(&lock);
	quit = true;
	pthread_cond_signal(&work);
	pthread_mutex_unlock(&lock);
	pthread_join(thread, NULL);
	running = false;
}

void snd_slice()
{
	if (!threaded())
	{
		const u64 t = pandory_profiling ? pandory_ns() : 0;
		slice();
		if (t) pprof.sh4_wait_snd += pandory_ns() - t;
		return;
	}
	if (__atomic_exchange_n(&ints_changed, 0, __ATOMIC_SEQ_CST)) UpdateSh4Ints();
	/* this slice uses 32 samples of CD audio */
	const u32 need = ((u64)posted * 64 + 63) / SECTOR + 1;
	while (sectors_read != need) libCore_CDDA_Sector(sectors[sectors_read++ % SECTORS]);
	wait_for(finished, posted - LAG);
	posted++;
	post(0, 0, 0);
}

void snd_cdda_sector(s16* out)
{
	if (!threaded()) { libCore_CDDA_Sector(out); return; }
	memcpy(out, sectors[sectors_used++ % SECTORS], SECTOR * 2);
}

static bool sh4_int_reg(u32 a) { return a >= 0x28B4 && a < 0x28C0; }
u32 snd_read_reg(u32 a, u32 sz)
{
	if (!sh4_int_reg(a)) snd_sync();
	return libAICA_ReadReg(a, sz);
}
void snd_write_reg(u32 a, u32 data, u32 sz)
{
	if (!threaded() || sh4_int_reg(a)) libAICA_WriteReg(a, data, sz);
	else post(sz == 1 ? 1 : 2, a, data);
}

/* on the sound thread: the SH4 thread will look at it with its next slice */
bool snd_ints_later()
{
	if (!on_worker) return false;
	if (!get(ints_changed)) set(ints_changed, 1u);
	return true;
}
#endif
