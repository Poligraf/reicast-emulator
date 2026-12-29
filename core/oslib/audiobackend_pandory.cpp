/* audiobackend_pandory.cpp: the mixer's 44100 Hz samples through a ring to SDL's callback. A full ring makes the pushing thread
 * wait, which keeps the emulation at the game's speed. The callback resamples to the device's rate and applies the volume. */
#include "oslib/audiobackend_pandory.h"
#ifdef TARGET_PANDORY
#include "pandory/pandory.h"
#include <SDL2/SDL.h>
#include <pthread.h>

enum { RING = 8192 };                       /* frames, a power of two */
static s16 ring[RING][2];
static volatile u32 wr, rd;                 /* running counts: frames written, frames read */
static u32 most = 3072;                     /* frames waiting at which the pusher sleeps (70 ms) */
static SDL_AudioDeviceID dev;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t room = PTHREAD_COND_INITIALIZER;
static u32 step = 65536, frac;              /* 16.16 source frames per output frame */
static s32 last_l, last_r;
static u64 clock_start, clock_frames;       /* without a device: paced by the clock */

static u32 waiting() { return __atomic_load_n(&wr, __ATOMIC_RELAXED) - __atomic_load_n(&rd, __ATOMIC_ACQUIRE); }
int pandory_audio_waiting() { return waiting(); }

static void callback(void*, Uint8* out, int bytes)
{
	s16* o = (s16*)out;
	const int n = bytes / 4, gain = popt.volume * 32768 / 100;
	const u32 w = __atomic_load_n(&wr, __ATOMIC_ACQUIRE);
	u32 r = rd;
	for (int i = 0; i < n; i++)
	{
		if ((s32)(w - r) >= 2)
		{
			const s16 *a = ring[r % RING], *b = ring[(r + 1) % RING];
			last_l = a[0] + ((b[0] - a[0]) * (s32)(frac >> 1) >> 15);
			last_r = a[1] + ((b[1] - a[1]) * (s32)(frac >> 1) >> 15);
			frac += step;
			r += frac >> 16;
			frac &= 0xFFFF;
		}
		else { last_l -= last_l / 64; last_r -= last_r / 64; }    /* ran dry: fade instead of a click */
		o[i * 2] = last_l * gain >> 15;
		o[i * 2 + 1] = last_r * gain >> 15;
	}
	__atomic_store_n(&rd, r, __ATOMIC_RELEASE);
	pthread_mutex_lock(&lock);
	pthread_cond_signal(&room);
	pthread_mutex_unlock(&lock);
}

/* The card can still be in use for a moment by what ran before. After a few tries the other choice, never an empty name */
static SDL_AudioDeviceID open_device(const SDL_AudioSpec* want, SDL_AudioSpec* have)
{
	for (;;)
	{
		const char* name = getenv("AUDIODEV");
		for (int i = 1; i <= 5; i++)
		{
			const SDL_AudioDeviceID id = SDL_OpenAudioDevice(NULL, 0, want, have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
			if (id) return id;
			printf("audio: try %d with %s: %s\n", i, name ? name : "the default device", SDL_GetError());
			SDL_Delay(200);
		}
		if (!name) return 0;
		unsetenv("AUDIODEV");
	}
}

static void init()
{
	SDL_AudioSpec want, have;
	memset(&want, 0, sizeof(want));
	want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024; want.callback = callback;
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) dev = open_device(&want, &have);
	clock_start = pandory_ns();
	if (!dev) { printf("audio: no sound (%s)\n", SDL_GetError()); return; }
	step = (u32)(44100.0 * 65536 / have.freq + 0.5);
	most = std::max(most, (u32)((u64)have.samples * 44100 / have.freq * 2 + 1024));
	printf("audio: opened, device %d Hz, %d channels, %d frames a buffer (%s), up to %d ms waiting\n", have.freq, have.channels, have.samples,
		SDL_GetCurrentAudioDriver(), most * 1000 / 44100);
	SDL_PauseAudioDevice(dev, 0);
}

static u32 push(void* frame, u32 n, bool wait)
{
	const u64 t = pandory_ns();
#ifdef REC_TEST
	static FILE* raw = getenv("PANDORY_RAW") ? fopen(getenv("PANDORY_RAW"), "wb") : NULL;
	if (raw) { fwrite(frame, 4, n, raw); fflush(raw); }
#endif
	if (!dev)
	{
		clock_frames += n;
		const s64 ahead = (s64)(clock_frames * 1000000000ull / 44100) - (s64)(t - clock_start);
		if (ahead < -200000000) { clock_start = t; clock_frames = 0; }
		else if (wait && ahead > 50000000) { SDL_Delay((ahead - 40000000) / 1000000); pprof.snd_wait += pandory_ns() - t; }
		return 1;
	}
	if (wait && waiting() + n > most)
	{
		pthread_mutex_lock(&lock);
		for (int i = 0; i < 20 && waiting() + n > most; i++)
		{
			timespec ts;
			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += 50000000;
			if (ts.tv_nsec >= 1000000000) { ts.tv_nsec -= 1000000000; ts.tv_sec++; }
			pthread_cond_timedwait(&room, &lock, &ts);
		}
		pthread_mutex_unlock(&lock);
		pprof.snd_wait += pandory_ns() - t;
	}
	if (waiting() + n > RING) return 0;     /* acquires what the callback is done with */
	const s16* s = (const s16*)frame;
	u32 w = wr;
	for (u32 i = 0; i < n; i++, w++) { ring[w % RING][0] = s[i * 2]; ring[w % RING][1] = s[i * 2 + 1]; }
	__atomic_store_n(&wr, w, __ATOMIC_RELEASE);
	if (popt.profile)
	{
		static u32 frames, loud, secs;
		for (u32 i = 0; i < 2 * n; i++) loud = std::max(loud, (u32)abs(s[i]));
		if ((frames += n) >= 44100 && secs < 60)
		{
			printf("audio: second %u, loudest %u, %u frames waiting\n", ++secs, loud, waiting());
			frames = loud = 0;
		}
	}
	return 1;
}
static void term()
{
	if (dev) SDL_CloseAudioDevice(dev);
	dev = 0;
}
audiobackend_t audiobackend_pandory = { "pandory", "SDL callback with a ring", &init, &push, &term };
#endif
