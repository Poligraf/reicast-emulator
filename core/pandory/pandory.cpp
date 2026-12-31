/* pandory.cpp: window, cabinet controls, menu, game list, crash note and profile of the Pandory DX port (pandory.h) */
#include "pandory.h"
#include "disc_set.h"
#include "pandory_startkey.h"
#include "pandory_flash.h"
#include "cfg/cfg.h"
#include "linux-dist/main.h"
#include "oslib/audiobackend_pandory.h"
#include <SDL2/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <algorithm>

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

PandoryOpt popt;
PandoryProf pprof;
bool pandory_profiling;
int pandory_exit_code;
bool pandory_no_bios;
static volatile bool exit_wanted;
static SDL_Window* window;
static SDL_GLContext context;
static string disc_wrong;       /* why the last image could not be opened */
static bool picked;             /* the game came from the list */
static string game_path;        /* the picture file that is in the drive */
static string game_name;        /* the picture file's name without folder and ending; names the settings file */

u64 pandory_ns()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
}

/* ---- crash note: the signal, registers, the maps, to the log; write(2) only, on its own stack ---- */
static void put(const char* s) { if (write(2, s, strlen(s)) < 0) {} }
static void put_hex(const char* name, unat v)
{
	char b[2 * sizeof(unat) + 1];
	for (int i = 2 * sizeof(unat) - 1; i >= 0; i--, v >>= 4) b[i] = "0123456789abcdef"[v & 15];
	b[2 * sizeof(unat)] = 0;
	put(name); put(b);
}
static void put_file(const char* name)
{
	char b[512];
	int f = open(name, O_RDONLY), n;
	if (f < 0) return;
	put("--- "); put(name); put("\n");
	while ((n = read(f, b, sizeof(b))) > 0) if (write(2, b, n) < 0) break;
	close(f);
}
extern u8* CodeCache;
void pandory_crash_note(int sig, siginfo_t* si, void* uc)
{
	put_hex("\ncrash: signal ", sig); put_hex(" at address ", (unat)si->si_addr); put_hex(", code cache ", (unat)CodeCache);
	put("\n");
#if defined(__arm__)
	const ucontext_t* c = (ucontext_t*)uc;
	const unsigned long* r = &c->uc_mcontext.arm_r0;
	static const char* const n[16] = { "r0 ", " r1 ", " r2 ", " r3 ", "\nr4 ", " r5 ", " r6 ", " r7 ", "\nr8 ", " r9 ", " r10 ", " fp ", "\nip ", " sp ", " lr ", " pc " };
	for (int i = 0; i < 16; i++) put_hex(n[i], r[i]);
	put("\nstack:");
	const unat sp = c->uc_mcontext.arm_sp & ~3, end = (sp | 4095) + 1;
	for (unat a = sp; a < end && a < sp + 256; a += 4) put_hex((a - sp) % 32 ? " " : "\n", *(u32*)a);
	put("\n");
#endif
	put_file("/proc/self/maps");
	put_file("/proc/self/status");
	signal(sig, SIG_DFL);
	raise(sig);
}
static void crash_init()
{
	static u8 stack[64 * 1024];
	stack_t ss;
	memset(&ss, 0, sizeof(ss));
	ss.ss_sp = stack; ss.ss_size = sizeof(stack);
	sigaltstack(&ss, NULL);
	struct sigaction a;
	memset(&a, 0, sizeof(a));
	a.sa_sigaction = pandory_crash_note;
	a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
	/* SIGSEGV belongs to the emulator (common.cpp); it calls pandory_crash_note for what is not its own */
	const int s[] = { SIGBUS, SIGILL, SIGFPE, SIGABRT };
	if (!getenv("PANDORY_NO_CRASH_NOTE")) for (u32 i = 0; i < 4; i++) sigaction(s[i], &a, NULL);
}

/* ---- threads and profile ---- */
struct ThreadRec { char name[8]; clockid_t clock; bool alive; u64 last; };
static ThreadRec threads[8];
static int thread_count;
static pthread_mutex_t thread_lock = PTHREAD_MUTEX_INITIALIZER;

void pandory_thread(const char* name, int core)
{
	prctl(PR_SET_NAME, name, 0, 0, 0);
	if (core != -1 && popt.pin && sysconf(_SC_NPROCESSORS_ONLN) >= 4)
	{
		cpu_set_t m;
		CPU_ZERO(&m);
		if (core >= 0) CPU_SET(core, &m);
		else for (int i = 1; i < 4; i++) CPU_SET(i, &m);
		if (sched_setaffinity(0, sizeof(m), &m)) printf("%s: could not take core %d\n", name, core);
	}
	pthread_mutex_lock(&thread_lock);
	if (thread_count < 8)
	{
		ThreadRec& t = threads[thread_count];
		snprintf(t.name, sizeof(t.name), "%s", name);
		pthread_getcpuclockid(pthread_self(), &t.clock);
		t.alive = true; t.last = 0;
		thread_count++;
	}
	pthread_mutex_unlock(&thread_lock);
}

static char speed_line[96];

/* what a slice of the console's time holds for its processor, read by the translated code (ngen_arm.S) */
#include "pandory/pandory_cpu.h"
extern "C" { int sh4_slice = CPU_SLICE; }
static CpuGov cpu_gov = CPU_GOV_START;
static void cpu_set(int percent)
{
	static int was = 100;
	sh4_slice = CPU_SLICE * percent / 100;
	if (percent != was) printf("cpu: %d%%\n", percent);
	was = percent;
}

void pandory_profile(double vbl, double sec, double speed)
{
	PandoryProf p = pprof;
	memset(&pprof, 0, sizeof(pprof));
	if (popt.cpu) { const CpuGov start = CPU_GOV_START; cpu_gov = start; cpu_set(popt.cpu); }
	else if (vbl) cpu_set(cpu_step(&cpu_gov, speed, p.sh4_wait_snd / sec / 1e7, p.sh4_wait_disc / sec / 1e7));
	snprintf(speed_line, sizeof(speed_line), "%3.0f%%  %2.0f SHOWN %2.0f DROPPED", speed, p.frames_gl / sec, p.frames_drop / sec);
	if (!popt.profile || !vbl) return;
	char cpu[160] = "";
	for (int i = 0; i < thread_count; i++)
	{
		timespec t;
		if (clock_gettime(threads[i].clock, &t)) continue;
		const u64 now = (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
		snprintf(cpu + strlen(cpu), sizeof(cpu) - strlen(cpu), " %s %.0f%%", threads[i].name, (now - threads[i].last) / sec / 1e7);
		threads[i].last = now;
	}
	int rss = 0;
	if (FILE* f = fopen("/proc/self/statm", "r")) { if (fscanf(f, "%*d %d", &rss) != 1) rss = 0; fclose(f); }
	const double ms = 1e-6 / vbl, fr = p.frames_ta ? 1e-6 / p.frames_ta : 0, fg = p.frames_gl ? 1e-6 / p.frames_gl : 0;
	printf("profile: speed %.0f%% %.1f vblanks, pictures %.1f made %.1f shown %.1f dropped | cores:%s | sh4 waits ms/vblank: ta %.1f snd %.1f disc %.1f"
		" | ta ms/picture: parse %.1f textures %.1f | gl: upload %.1f draw %.1f swap %.1f, %u draws of %u, %u vertices"
		" | textures %u (%u unchanged), %u KB | faults: vram %u code %u, blocks dropped %u | snd %.1f ms/vblank, %d waiting | %d MB\n",
		speed, vbl / sec, p.frames_ta / sec, p.frames_gl / sec, p.frames_drop / sec, cpu,
		p.sh4_wait_ta * ms, p.sh4_wait_snd * ms, p.sh4_wait_disc * ms, p.ta_parse * fr, p.ta_tex * fr,
		p.gl_upload * fg, p.gl_draw * fg, p.gl_swap * fg,
		p.frames_gl ? p.draws / p.frames_gl : 0, p.frames_gl ? p.draws_in / p.frames_gl : 0, p.frames_gl ? p.verts / p.frames_gl : 0,
		p.tex_dec, p.tex_same, p.tex_bytes / 1024, p.vram_faults, p.code_faults, p.code_discards, p.snd_busy * ms, pandory_audio_waiting(),
		(int)(rss * (sysconf(_SC_PAGESIZE) / 1024) / 1024));
}

/* ---- settings: <data>/settings/default.cfg, then <data>/settings/<game>.cfg ---- */
static const struct { const char* name; int PandoryOpt::*v; int lo, hi; } kOpt[] = {
	{ "volume", &PandoryOpt::volume, 0, 100 }, { "buttons", &PandoryOpt::buttons, 0, PB_N - 1 }, { "stick", &PandoryOpt::stick, 0, PS_N - 1 },
	{ "shadows", &PandoryOpt::shadows, 0, 1 }, { "sort", &PandoryOpt::sort, 0, 1 }, { "frameskip", &PandoryOpt::frameskip, 0, PF_N - 1 },
	{ "show_speed", &PandoryOpt::show_speed, 0, 1 }, { "cpu", &PandoryOpt::cpu, 0, 100 },
};
static string opt_file(const string& name) { return get_writable_data_path("/settings/" + name + ".cfg"); }
static void opt_load(const string& name)
{
	char k[32];
	int v;
	FILE* f = fopen(opt_file(name).c_str(), "r");
	if (!f) return;
	while (fscanf(f, "%31s %d", k, &v) == 2)
		for (u32 i = 0; i < ARRAY_SIZE(kOpt); i++)
			if (!strcmp(k, kOpt[i].name)) popt.*kOpt[i].v = std::max(kOpt[i].lo, std::min(kOpt[i].hi, v));
	fclose(f);
}
static void opt_save(const string& name)
{
	mkdir(get_writable_data_path("/settings").c_str(), 0755);
	FILE* f = fopen(opt_file(name).c_str(), "w");
	if (!f) { printf("settings: cannot write %s: %s\n", opt_file(name).c_str(), strerror(errno)); return; }
	for (u32 i = 0; i < ARRAY_SIZE(kOpt); i++) fprintf(f, "%s %d\n", kOpt[i].name, popt.*kOpt[i].v);
	fclose(f);
}
/* asked to end from outside: as Quit in the menu. The second time at once */
static void on_end(int) { if (exit_wanted) _exit(1); exit_wanted = true; }

static int env_int(const char* n, int d) { const char* e = getenv(n); return e && *e ? atoi(e) : d; }

void pandory_start(int, char**)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	crash_init();
	signal(SIGINT, on_end);
	signal(SIGTERM, on_end);
	popt.volume = std::max(0, std::min(100, env_int("PANDORY_VOLUME", 100)));
	popt.shadows = popt.sort = 1;
	popt.frameskip = PF_AUTO;
	popt.cpu = 0;
	popt.ta_thread = env_int("PANDORY_TA_THREAD", 1);
	popt.sound_thread = env_int("PANDORY_SOUND_THREAD", 1);
	popt.disc_thread = env_int("PANDORY_DISC_THREAD", 1);
	popt.page_smc = env_int("PANDORY_PAGE_SMC", 1);
	popt.rec = env_int("PANDORY_REC", REC_ALL);
	popt.sq_fast = env_int("PANDORY_SQ_FAST", 1);
	popt.merge = env_int("PANDORY_MERGE", 1);
	popt.old_rend = env_int("PANDORY_OLD_REND", 0);
	popt.pin = env_int("PANDORY_PIN", 1);
	popt.profile = pandory_profiling = env_int("PANDORY_PROFILE", 0);
	printf("switches: ta thread %d, sound thread %d, disc thread %d, page smc %d, rec %d, fast sq %d, merge %d, pin %d, profile %d\n", popt.ta_thread,
		popt.sound_thread, popt.disc_thread, popt.page_smc, popt.rec, popt.sq_fast, popt.merge, popt.pin, popt.profile);
	opt_load("default");
	if (getenv("PANDORY_CPU")) popt.cpu = std::max(0, std::min(100, env_int("PANDORY_CPU", 0)));
	if (getenv("PANDORY_FRAMESKIP")) popt.frameskip = std::max(0, std::min(PF_N - 1, env_int("PANDORY_FRAMESKIP", PF_AUTO)));
}

void pandory_game_opened(const char* path)
{
	const char* b = strrchr(path, '/');
	game_path = path;
	game_name = b ? b + 1 : path;
	const size_t dot = game_name.rfind('.');
	if (dot != string::npos && dot) game_name.resize(dot);
	/* disc.gdi and track01.gdi say nothing: take the folder's name */
	if (b && (!strcasecmp(game_name.c_str(), "disc") || !strncasecmp(game_name.c_str(), "track", 5)))
	{
		const string dir(path, b - path);
		const size_t s = dir.rfind('/');
		game_name = s == string::npos ? dir : dir.substr(s + 1);
	}
	opt_load(game_name);
	printf("game: %s (volume %d, buttons %d, stick %d, shadows %d, sort %d, frame skip %d, cpu %d)\n", game_name.c_str(), popt.volume, popt.buttons,
		popt.stick, popt.shadows, popt.sort, popt.frameskip, popt.cpu);
	if (popt.cpu) cpu_set(popt.cpu);
}

/* ---- window: made on the main thread. Its GL context is made on the gl thread and never leaves it: on this device a
 * context that was released once shows nothing any more ---- */
extern int screen_width, screen_height;

void pandory_window_create()
{
	if (SDL_InitSubSystem(SDL_INIT_VIDEO)) { printf("SDL video: %s\n", SDL_GetError()); die("no video"); }
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	/* PANDORY_WINDOW=1 or =1280x720: a window, for the tests on the PC */
	const char* win = getenv("PANDORY_WINDOW");
	int w = 640, h = 480;
	if (win && sscanf(win, "%dx%d", &w, &h) != 2) { w = 640; h = 480; }
	window = SDL_CreateWindow("reicast", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, w, h, SDL_WINDOW_OPENGL | (win ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP));
	if (!window)
	{
		printf("window: %s\n", SDL_GetError());
		if (!getenv("PANDORY_NO_GL")) die("no GLES2 window");    /* tests under qemu run without a picture */
	}
	SDL_ShowCursor(SDL_DISABLE);
}

#include <GLES2/gl2.h>
extern bool pandory_no_gl;
bool pandory_no_gl;
bool gl_init(void*, void*)
{
	screen_width = 640; screen_height = 480;
	if (window) context = SDL_GL_CreateContext(window);
	if (!context)
	{
		if (window) printf("gl thread: %s\n", SDL_GetError());
		return pandory_no_gl = getenv("PANDORY_NO_GL") != NULL;
	}
	SDL_GL_SetSwapInterval(1);
	SDL_GL_GetDrawableSize(window, &screen_width, &screen_height);
	printf("GL: %s, %s, %s, %dx%d, swap interval %d\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION),
		screen_width, screen_height, SDL_GL_GetSwapInterval());
	printf("display: %dx%d, game 640x480, drawn at %dx%d (%.2fx)\n", screen_width, screen_height, screen_height * 4 / 3, screen_height, screen_height / 480.0);
	return true;
}
/* PANDORY_SHOT=<folder>, PANDORY_SHOT_AT=<n,n,...>: pictures for the tests on the PC (glReadPixels fails on the device) */
static void test_shot()
{
	static const char* dir = getenv("PANDORY_SHOT");
	static const char* at = getenv("PANDORY_SHOT_AT");
	static int n = popt.old_rend ? -10 : 0;        /* rend/gles starts with ten empty pictures */
	if (!dir || !at) return;
	n++;
	for (const char* s = at; s && *s; s = strchr(s, ','), s = s ? s + 1 : s)
	{
		if (atoi(s) != n) continue;
		vector<u8> px(screen_width * screen_height * 4);
		glReadPixels(0, 0, screen_width, screen_height, GL_RGBA, GL_UNSIGNED_BYTE, &px[0]);
		char name[512];
		snprintf(name, sizeof(name), "%s/%05d.ppm", dir, n);
		if (FILE* f = fopen(name, "wb"))
		{
			fprintf(f, "P6 %d %d 255\n", screen_width, screen_height);
			for (int y = screen_height - 1; y >= 0; y--) for (int x = 0; x < screen_width; x++) fwrite(&px[(y * screen_width + x) * 4], 1, 3, f);
			fclose(f);
			printf("picture %d\n", n);
		}
	}
}
void gl_swap()
{
	if (!context) return;
	test_shot();
	SDL_GL_SwapWindow(window);
}
void gl_term() { pandory_gl_release(); }
void pandory_gl_release()
{
	if (!context) return;
	SDL_GL_MakeCurrent(window, NULL);
	SDL_GL_DeleteContext(context);
	context = NULL;
}
void pandory_shutdown()
{
	if (window) SDL_DestroyWindow(window);
	window = NULL;
	SDL_Quit();
}

/* ---- the cabinet's keys ---- */
enum { K_UP, K_DOWN, K_LEFT, K_RIGHT, K_1, K_2, K_3, K_4, K_5, K_6, K_START, K_SELECT, K_N };
static const struct { u16 sc; u8 player, b; } kKeys[] = {
	{ SDL_SCANCODE_UP, 0, K_UP }, { SDL_SCANCODE_DOWN, 0, K_DOWN }, { SDL_SCANCODE_LEFT, 0, K_LEFT }, { SDL_SCANCODE_RIGHT, 0, K_RIGHT },
	{ SDL_SCANCODE_A, 0, K_1 }, { SDL_SCANCODE_B, 0, K_2 }, { SDL_SCANCODE_C, 0, K_3 },
	{ SDL_SCANCODE_D, 0, K_4 }, { SDL_SCANCODE_E, 0, K_5 }, { SDL_SCANCODE_F, 0, K_6 },
	{ SDL_SCANCODE_1, 0, K_START }, { SDL_SCANCODE_I, 0, K_SELECT }, { SDL_SCANCODE_5, 0, K_SELECT },
	{ SDL_SCANCODE_PAGEUP, 1, K_UP }, { SDL_SCANCODE_PAGEDOWN, 1, K_DOWN }, { SDL_SCANCODE_HOME, 1, K_LEFT }, { SDL_SCANCODE_END, 1, K_RIGHT },
	{ SDL_SCANCODE_K, 1, K_1 }, { SDL_SCANCODE_L, 1, K_2 }, { SDL_SCANCODE_M, 1, K_3 },
	{ SDL_SCANCODE_N, 1, K_4 }, { SDL_SCANCODE_O, 1, K_5 }, { SDL_SCANCODE_P, 1, K_6 },
	{ SDL_SCANCODE_2, 1, K_START }, { SDL_SCANCODE_9, 1, K_SELECT }, { SDL_SCANCODE_6, 1, K_SELECT },
};
static const u32 LT = 0x10000, RT = 0x20000;
/* what the six buttons are on the Dreamcast pad */
static const u32 kPad[PB_N][6] = {
	{ DC_BTN_A, DC_BTN_B, DC_BTN_X, DC_BTN_Y, LT, RT },     /* normal */
	{ DC_BTN_X, DC_BTN_Y, LT, DC_BTN_A, DC_BTN_B, RT },     /* fighting: three punches, three kicks */
	{ RT, LT, DC_BTN_A, DC_BTN_B, DC_BTN_X, DC_BTN_Y },     /* driving: gas, brake */
};
static u8 held[2][K_N], tapped[2][K_N], dead[2][K_N];       /* down now; went down since the last vblank; ignored until let go */
static StartKey start_key[2];
static u8 start_on[2], pad_down[2][K_N];
static bool chord;

/* PANDORY_TESTKEYS="<vblank>:<scancode>+,<vblank>:<scancode>-,...": key events for the tests */
static void test_keys()
{
	static const char* s = getenv("PANDORY_TESTKEYS");
	static int n;
	int at, sc;
	char d;
	n++;
	while (s && *s && sscanf(s, "%d:%d%c", &at, &sc, &d) == 3 && at <= n)
	{
		SDL_Event e;
		memset(&e, 0, sizeof(e));
		e.type = d == '+' ? SDL_KEYDOWN : SDL_KEYUP;
		e.key.keysym.scancode = (SDL_Scancode)sc;
		SDL_PushEvent(&e);
		s = strchr(s, ',');
		if (s) s++;
	}
}

/* reads the events. In a menu it returns the next pressed menu key (K_), else K_SELECT when the menu is asked for; -1: none */
static int read_keys(bool menu)
{
	SDL_Event e;
	static int logged;
	while (SDL_PollEvent(&e))
	{
		if (e.type == SDL_QUIT) { exit_wanted = true; continue; }
		if ((e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) || e.key.repeat) continue;
		const bool down = e.type == SDL_KEYDOWN;
		u32 i;
		for (i = 0; i < ARRAY_SIZE(kKeys); i++) if (kKeys[i].sc == e.key.keysym.scancode) break;
		if (down && logged < 24)
		{
			logged++;
			printf("key: scancode %d (%s)%s\n", e.key.keysym.scancode, SDL_GetScancodeName(e.key.keysym.scancode),
				i < ARRAY_SIZE(kKeys) ? ", the game's" : "");
		}
		if (i == ARRAY_SIZE(kKeys))
		{
			if (down && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE) return K_SELECT;
			continue;
		}
		const int p = kKeys[i].player, b = kKeys[i].b;
		held[p][b] = down;
		if (down) tapped[p][b] = 1; else dead[p][b] = 0;
		if (b == K_START)
		{
			const bool now = down && held[!p][K_START] && !chord, was = chord;
			if (now) { chord = true; sk_cancel(&start_key[0]); sk_cancel(&start_key[1]); tapped[0][K_START] = tapped[1][K_START] = 0; }
			if (chord && !held[0][K_START] && !held[1][K_START]) chord = false;
			if (now) return K_SELECT;
			/* in a menu Start chooses as it is let go, so that the first of 1+2 chooses nothing */
			if (menu && !down && !was && !dead[p][b]) return K_1;
			continue;
		}
		/* Start held, then button 4: quit, as everywhere on the cabinet */
		if (down && b == K_4 && held[p][K_START]) { printf("quit: Start + button 4\n"); pandory_exit_code = 0; exit_wanted = true; return -1; }
		if (down && (b == K_SELECT || menu)) return b;
	}
	return -1;
}
static void keys_reset()
{
	memcpy(dead, held, sizeof(dead));
	memset(tapped, 0, sizeof(tapped));
	sk_cancel(&start_key[0]); sk_cancel(&start_key[1]);
}

/* once a vblank: a press shorter than a frame still counts for one */
static void pads_latch()
{
	for (int p = 0; p < 2; p++)
	{
		start_on[p] = sk_step(&start_key[p], held[p][K_START] || tapped[p][K_START]);
		for (int b = 0; b < K_N; b++) pad_down[p][b] = b != K_START && (held[p][b] || tapped[p][b]) && !dead[p][b];
		memset(tapped[p], 0, sizeof(tapped[p]));
	}
}
void pandory_pad(u32 port)
{
	if (port > 1) { kcode[port] = 0xFFFF; return; }
	const u8* k = pad_down[port];
	u32 on = start_on[port] ? (u32)DC_BTN_START : 0;
	for (int i = 0; i < 6; i++) if (k[K_1 + i]) on |= kPad[popt.buttons][i];
	int x = 0, y = 0;
	if (popt.stick != PS_ANALOG)
	{
		if (k[K_UP]) on |= DC_DPAD_UP; else if (k[K_DOWN]) on |= DC_DPAD_DOWN;
		if (k[K_LEFT]) on |= DC_DPAD_LEFT; else if (k[K_RIGHT]) on |= DC_DPAD_RIGHT;
	}
	if (popt.stick != PS_DPAD) { x = k[K_RIGHT] - k[K_LEFT]; y = k[K_DOWN] - k[K_UP]; }
	kcode[port] = ~(u16)on;
	lt[port] = on & LT ? 255 : 0;
	rt[port] = on & RT ? 255 : 0;
	joyx[port] = x < 0 ? -128 : x * 127;
	joyy[port] = y < 0 ? -128 : y * 127;
	/* PANDORY_TESTPAD=1: what the console's pad shows, at each change */
	static const bool say = getenv("PANDORY_TESTPAD") != NULL;
	static int was[2][3];
	if (say && (was[port][0] != (int)on || was[port][1] != x || was[port][2] != y))
	{
		printf("pad %d: %05X %d %d\n", (int)port, on, x, y);
		was[port][0] = on; was[port][1] = x; was[port][2] = y;
	}
}

/* ---- menu pages: the main thread writes a page of text, the gl thread draws it ---- */
enum { UI_COLS = 40, UI_ROWS = 28 };
struct Page { char text[UI_ROWS][UI_COLS + 1]; u8 colour[UI_ROWS]; };
static Page page;
static volatile bool page_new;
static pthread_mutex_t page_lock = PTHREAD_MUTEX_INITIALIZER;
void rend_wake();

bool pandory_ui_pending() { return page_new; }
static void page_show(const Page& p)
{
	pthread_mutex_lock(&page_lock);
	page = p;
	page_new = true;
	pthread_mutex_unlock(&page_lock);
	rend_wake();
}
static void line(Page& p, int row, int colour, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vsnprintf(p.text[row], sizeof(p.text[row]), fmt, a);
	va_end(a);
	p.colour[row] = colour;
}

/* the text itself: one 128x64 alpha texture of the 96 characters, two triangles a character */
#include "font8x8.h"
static GLuint ui_prog, ui_font, ui_loc;
static void ui_init()
{
	const char* vs = "attribute vec4 p;attribute lowp vec4 c;varying mediump vec2 t;varying lowp vec4 v;"
		"void main(){gl_Position=vec4(p.xy,0.0,1.0);t=p.zw;v=c;}";
	const char* fs = "precision mediump float;uniform sampler2D s;varying mediump vec2 t;varying lowp vec4 v;"
		"void main(){gl_FragColor=vec4(v.rgb,v.a*texture2D(s,t).a);}";
	GLuint a = glCreateShader(GL_VERTEX_SHADER), b = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(a, 1, &vs, 0); glCompileShader(a);
	glShaderSource(b, 1, &fs, 0); glCompileShader(b);
	ui_prog = glCreateProgram();
	glAttachShader(ui_prog, a); glAttachShader(ui_prog, b);
	glBindAttribLocation(ui_prog, 0, "p"); glBindAttribLocation(ui_prog, 1, "c");
	glLinkProgram(ui_prog);
	ui_loc = glGetUniformLocation(ui_prog, "s");
	static u8 px[64][128];
	for (int c = 0; c < 96; c++) for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++)
		px[c / 16 * 8 + y][c % 16 * 8 + x] = font8x8[c][y] >> x & 1 ? 255 : 0;
	glGenTextures(1, &ui_font);
	glBindTexture(GL_TEXTURE_2D, ui_font);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 128, 64, 0, GL_ALPHA, GL_UNSIGNED_BYTE, px);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}
struct UiVtx { float x, y, u, v; u8 c[4]; };
static vector<UiVtx> ui_v;
static void ui_text(const char* s, int x, int y, int size, const u8* col)
{
	for (; *s; s++, x += size)
	{
		const int c = (u8)*s - 32;
		if (c <= 0 || c >= 96) continue;
		const float u = c % 16 / 16.f, v = c / 16 / 8.f;
		for (int i = 0; i < 6; i++)
		{
			const int r = (0x32 >> i) & 1, b = (0x2C >> i) & 1;    /* 0,1,2, 2,1,3 */
			UiVtx t = { (x + r * size) / 320.f - 1, 1 - (y + b * size) / 240.f, u + r / 16.f, v + b / 8.f, { col[0], col[1], col[2], 255 } };
			ui_v.push_back(t);
		}
	}
}
static void ui_flush()
{
	if (ui_v.empty()) return;
	glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glUseProgram(ui_prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, ui_font);
	glUniform1i(ui_loc, 0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
	glDisableVertexAttribArray(2); glDisableVertexAttribArray(3);
	glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(UiVtx), &ui_v[0].x);
	glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(UiVtx), &ui_v[0].c);
	glDrawArrays(GL_TRIANGLES, 0, ui_v.size());
	ui_v.clear();
}
static const u8 kCol[4][3] = { { 160, 170, 190 }, { 255, 255, 255 }, { 255, 210, 60 }, { 90, 130, 220 } };
void pandory_ui_draw(int w, int h)
{
	pthread_mutex_lock(&page_lock);
	const Page p = page;
	page_new = false;
	pthread_mutex_unlock(&page_lock);
	if (!context) return;
	if (!ui_prog) ui_init();
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glViewport(0, 0, w, h);
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glClearColor(0.02f, 0.03f, 0.08f, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	for (int r = 0; r < UI_ROWS; r++) ui_text(p.text[r], 0, 16 + r * 16, 16, kCol[p.colour[r]]);
	ui_flush();
}
void pandory_speed_draw(int w, int h)
{
	if (!popt.show_speed || !context) return;
	if (!ui_prog) ui_init();
	glViewport(0, 0, w, h);
	const u8 dark[3] = { 0, 0, 0 };
	ui_text(speed_line, 9, 9, 8, dark);
	ui_text(speed_line, 8, 8, 8, kCol[2]);
	ui_flush();
}

/* ---- the game list ---- */
struct GameFile { string name, path; bool operator<(const GameFile& o) const { return strcasecmp(name.c_str(), o.name.c_str()) < 0; } };
static bool ends(const string& s, const char* e) { const size_t n = strlen(e); return s.size() > n && !strcasecmp(s.c_str() + s.size() - n, e); }
static void find_games(const string& dir, int depth, vector<GameFile>& out)
{
	DIR* d = opendir(dir.c_str());
	if (!d) return;
	vector<string> sub, gdi, cue, other;
	while (dirent* e = readdir(d))
	{
		const string n = e->d_name;
		if (n[0] == '.') continue;
		struct stat st;
		if (stat((dir + "/" + n).c_str(), &st)) continue;
		if (S_ISDIR(st.st_mode)) sub.push_back(n);
		else if (ends(n, ".gdi")) gdi.push_back(n);
		else if (ends(n, ".cue")) cue.push_back(n);
		else if (ends(n, ".cdi") || ends(n, ".chd")) other.push_back(n);
	}
	closedir(d);
	if (gdi.empty()) other.insert(other.end(), cue.begin(), cue.end());    /* a .cue beside a .gdi is the same game */
	for (size_t i = 0; i < gdi.size(); i++)
	{
		/* one .gdi in a folder of its own: the folder names the game */
		GameFile g = { gdi[i].substr(0, gdi[i].size() - 4), dir + "/" + gdi[i] };
		if (depth && gdi.size() == 1) g.name = dir.substr(dir.rfind('/') + 1);
		out.push_back(g);
	}
	for (size_t i = 0; i < other.size(); i++)
	{
		GameFile g = { other[i].substr(0, other[i].size() - 4), dir + "/" + other[i] };
		out.push_back(g);
	}
	if (depth < 3) for (size_t i = 0; i < sub.size(); i++) find_games(dir + "/" + sub[i], depth + 1, out);
}

static string games_dir()
{
	const char* env = getenv("PANDORY_GAMES");
	return env && *env ? env : get_writable_data_path("/games");
}
static void remember_game(const string& path)
{
	mkdir(get_writable_data_path("/settings").c_str(), 0755);
	if (FILE* f = fopen(get_writable_data_path("/settings/last_game.txt").c_str(), "w")) { fprintf(f, "%s\n", path.c_str()); fclose(f); }
}

bool pandory_pick_game(char* path, int size)
{
	const string dir = games_dir();
	vector<GameFile> g;
	find_games(dir, 0, g);
	std::sort(g.begin(), g.end());
	printf("games: %d in %s\n", (int)g.size(), dir.c_str());
	const int rows = 20;
	int at = 0, top = 0, wait = 0;
	string last;
	const string last_file = get_writable_data_path("/settings/last_game.txt");
	if (FILE* f = fopen(last_file.c_str(), "r")) { char b[512]; if (fgets(b, sizeof(b), f)) { b[strcspn(b, "\r\n")] = 0; last = b; } fclose(f); }
	for (size_t i = 0; i < g.size(); i++) if (g[i].path == last) at = i;
	keys_reset();
	for (;;)
	{
		if (at < top) top = at;
		if (at >= top + rows) top = at - rows + 1;
		Page p;
		memset(&p, 0, sizeof(p));
		line(p, 1, 3, "  REICAST          PANDORY DX");
		for (int i = 0; i < rows && top + i < (int)g.size(); i++)
			line(p, 3 + i, top + i == at ? 2 : 0, "%s%.36s", top + i == at ? " > " : "   ", g[top + i].name.c_str());
		if (g.empty())
		{
			line(p, 6, 1, "   NO GAMES FOUND");
			line(p, 8, 0, "   PUT .CHD .CUE .GDI OR .CDI FILES IN");
			line(p, 9, 0, "   %.36s", dir.size() > 36 ? dir.c_str() + dir.size() - 36 : dir.c_str());
		}
		line(p, 25, 3, "  A START   B QUIT   %d/%d", g.empty() ? 0 : at + 1, (int)g.size());
		if (pandory_no_bios)
		{
			line(p, 26, 2, "  NO DC_BOOT.BIN + DC_FLASH.BIN IN DATA:");
			line(p, 27, 2, "  MANY GAMES WILL NOT START");
		}
		page_show(p);
		int k = read_keys(true);
		test_keys();
		/* a held direction repeats */
		if (k < 0)
		{
			int r = -1;
			for (int pl = 0; pl < 2; pl++) for (int b = K_UP; b <= K_RIGHT; b++) if (held[pl][b] && !dead[pl][b]) r = b;
			wait = r < 0 ? 0 : wait + 1;
			if (wait > 20 && wait % 4 == 0) k = r;
		}
		const int n = g.size();
		if (k == K_UP && at > 0) at--;
		if (k == K_DOWN && at < n - 1) at++;
		if (k == K_LEFT) at = std::max(0, at - rows);
		if (k == K_RIGHT && n) at = std::min(n - 1, at + rows);
		if (k == K_1 && n) break;
		if (k == K_2 || exit_wanted) { exit_wanted = true; return false; }
		SDL_Delay(15);
	}
	remember_game(g[at].path);
	Page p;
	memset(&p, 0, sizeof(p));
	line(p, 12, 1, "  LOADING");
	line(p, 14, 0, "  %.38s", g[at].name.c_str());
	page_show(p);
	snprintf(path, size, "%s", g[at].path.c_str());
	picked = true;
	keys_reset();
	return true;
}

void disc_error(const char* why)
{
	printf("disc: %s\n", why);
	disc_wrong = why;
}
bool pandory_open_failed()
{
	if (disc_wrong.empty()) disc_error("not a disc image that can be read");
	const string why = disc_wrong;
	disc_wrong.clear();
	if (!picked) return false;
	keys_reset();
	Page p;
	memset(&p, 0, sizeof(p));
	line(p, 6, 2, "  THIS GAME CANNOT BE OPENED");
	line(p, 8, 1, "  %.36s", game_name.c_str());
	for (int i = 0; i < 6 && i * 36 < (int)why.size(); i++) line(p, 10 + i, 0, "  %.36s", why.c_str() + i * 36);
	line(p, 25, 3, "  A BACK TO THE LIST");
	page_show(p);
	for (int k = -1; k != K_1 && k != K_2 && !exit_wanted; k = read_keys(true)) { test_keys(); SDL_Delay(15); }
	return !exit_wanted;
}

u8* pandory_flash();
void pandory_clock()
{
	/* seconds since 1950 in local time; a box that lost its clock starts in 2000 */
	time_t now = time(NULL);
	struct tm t;
	if (now < 946684800) now = 946684800;
	localtime_r(&now, &t);
	settings.dreamcast.RTC = (u32)(timegm(&t) + 631152000);
	const int had = pandory_flash_fix(pandory_flash(), settings.dreamcast.RTC);
	printf("console: %04d-%02d-%02d %02d:%02d, 60 Hz, %s\n", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
		had ? "settings from the flash file" : "no flash file: American settings");
}

/* ---- the menu over a stopped game ---- */
static int step_volume(int v, int dir)
{
	static const int s[] = { 0, 2, 5, 10, 15, 20, 30, 40, 50, 60, 80, 100 };
	if (dir > 0) { for (u32 i = 0; i < ARRAY_SIZE(s); i++) if (s[i] > v) return s[i]; return 100; }
	for (int i = ARRAY_SIZE(s) - 1; i >= 0; i--) if (s[i] < v) return s[i];
	return 0;
}
/* ---- another disc of the same game: the lid opens, a moment later it closes over the new disc (as a hand would do it) ---- */
static string disc_next;
static int disc_wait;
static vector<GameFile> disc_set()              /* the game's discs, the one in the drive included; empty: it has only one */
{
	vector<GameFile> all, set;
	find_games(games_dir(), 0, all);
	for (size_t i = 0; i < all.size(); i++) if (all[i].path == game_path || disc_sibling(all[i].name, game_name)) set.push_back(all[i]);
	std::sort(set.begin(), set.end());
	if (set.size() < 2) set.clear();
	return set;
}
void pandory_lid(const char* image);
static void disc_poll()
{
	if (!disc_wait || --disc_wait) return;
	printf("disc: in the drive now: %s\n", disc_next.c_str());
	pandory_lid(disc_next.c_str());
	const PandoryOpt keep = popt;               /* what was chosen for the first disc goes on */
	pandory_game_opened(disc_next.c_str());
	popt = keep;
	opt_save(game_name);
	remember_game(disc_next);
}

void dc_stop();
void spg_pause_over();
static void menu()
{
	enum { M_RESUME, M_VOLUME, M_BUTTONS, M_STICK, M_SKIP, M_SHADOWS, M_SORT, M_CPU, M_SPEED, M_LIST, M_QUIT, M_N };
	static const char* const buttons[] = { "NORMAL", "FIGHTING", "DRIVING" };
	static const char* const pad[][2] = {
		{ "A  B  C  D  E  F", "A  B  X  Y  L  R" }, { "A  B  C  D  E  F", "X  Y  L  A  B  R" }, { "A  B  C  D  E  F", "R  L  A  B  X  Y" } };
	static const char* const stick[] = { "PAD AND STICK", "PAD", "ANALOG STICK" };
	static const char* const skip[] = { "OFF", "AUTO", "EVERY SECOND" };
	const PandoryOpt before = popt;
	const vector<GameFile> discs = disc_set();
	int at = 0, disc = 0;
	for (size_t i = 0; i < discs.size(); i++) if (discs[i].path == (disc_wait ? disc_next : game_path)) disc = i;
	const int disc_was = disc, items = M_N + !discs.empty();      /* the last line is the disc */
	keys_reset();
	printf("menu: open\n");
	for (;;)
	{
		Page p;
		memset(&p, 0, sizeof(p));
		char v[M_N][40];
		snprintf(v[M_RESUME], 40, "RESUME");
		snprintf(v[M_VOLUME], 40, "VOLUME        %d%%", popt.volume);
		snprintf(v[M_BUTTONS], 40, "BUTTONS       %s", buttons[popt.buttons]);
		snprintf(v[M_STICK], 40, "JOYSTICK IS   %s", stick[popt.stick]);
		snprintf(v[M_SKIP], 40, "FRAME SKIP    %s", skip[popt.frameskip]);
		snprintf(v[M_SHADOWS], 40, "SHADOWS       %s", popt.shadows ? "ON" : "OFF");
		snprintf(v[M_SORT], 40, "TRANSPARENCY  %s", popt.sort ? "EXACT" : "FAST");
		snprintf(v[M_CPU], 40, "KEEP FULL SPEED  %s", popt.cpu ? "OFF" : "ON");
		snprintf(v[M_SPEED], 40, "SHOW SPEED    %s", popt.show_speed ? "ON" : "OFF");
		snprintf(v[M_LIST], 40, "BACK TO THE GAME LIST");
		snprintf(v[M_QUIT], 40, "QUIT");
		line(p, 1, 3, "  %.36s", game_name.c_str());
		for (int i = 0; i < M_N; i++) line(p, 4 + i + (i > 0) + (i > M_SPEED), i == at ? 2 : 0, "%s%s", i == at ? " > " : "   ", v[i]);
		if (!discs.empty())
		{
			string r;
			line(p, 17, at == M_N ? 2 : 0, "%sDISC          %d%s", at == M_N ? " > " : "   ", disc_number(discs[disc].name, r), disc == disc_was ? "" : "  A PUTS IT IN");
		}
		line(p, 19, 0, "   CABINET    %s", pad[popt.buttons][0]);
		line(p, 20, 0, "   DREAMCAST  %s", pad[popt.buttons][1]);
		line(p, 25, 3, "  A CHOOSE  B BACK  LEFT RIGHT CHANGE");
		page_show(p);
		SDL_Delay(15);
		test_keys();
		const int k = read_keys(true);
		int d = k == K_RIGHT || k == K_1 ? 1 : k == K_LEFT ? -1 : 0;
		if (k == K_UP) at = (at + items - 1) % items;
		if (k == K_DOWN) at = (at + 1) % items;
		if (exit_wanted) { dc_stop(); break; }
		if (k == K_2 || k == K_SELECT) break;
		if (!d) continue;
		if (at == M_RESUME && k == K_1) break;
		if (at == M_N && k == K_1)
		{
			if (disc == disc_was) continue;
			disc_next = discs[disc].path;
			disc_wait = 90;                     /* vblanks with the lid open */
			printf("disc: lid open\n");
			pandory_lid(NULL);
			break;
		}
		if (at == M_N) disc = (disc + (int)discs.size() + d) % (int)discs.size();
		if (at == M_VOLUME) popt.volume = step_volume(popt.volume, d);
		if (at == M_BUTTONS) popt.buttons = (popt.buttons + PB_N + d) % PB_N;
		if (at == M_STICK) popt.stick = (popt.stick + PS_N + d) % PS_N;
		if (at == M_SKIP) popt.frameskip = (popt.frameskip + PF_N + d) % PF_N;
		if (at == M_SHADOWS) popt.shadows ^= 1;
		if (at == M_SORT) popt.sort ^= 1;
		if (at == M_CPU) { popt.cpu = popt.cpu ? 0 : 100; cpu_set(popt.cpu ? popt.cpu : cpu_gov.now); }
		if (at == M_SPEED) popt.show_speed ^= 1;
		if (k == K_1 && (at == M_LIST || at == M_QUIT))
		{
			pandory_exit_code = at == M_LIST ? 3 : 0;
			exit_wanted = true;
			dc_stop();
			break;
		}
	}
	keys_reset();
	spg_pause_over();
	printf("menu: closed\n");
	if (memcmp(&before, &popt, sizeof(popt)) && !game_name.empty()) opt_save(game_name);
}

bool pandory_exit_wanted() { return exit_wanted; }

/* PANDORY_DUMP=<vblank>:<file>: the video memory, for comparing builds */
#include "hw/pvr/pvr_mem.h"
static void test_dump()
{
	static const char* s = getenv("PANDORY_DUMP");
	static int n;
	if (!s || ++n != atoi(s) || !strchr(s, ':')) return;
	if (FILE* f = fopen(strchr(s, ':') + 1, "wb")) { fwrite(vram.data, 1, VRAM_SIZE, f); fclose(f); printf("dump: vblank %d\n", n); }
}

void pandory_poll()
{
#ifdef REC_TEST
	void sh4test_poll(); sh4test_poll();
#endif
	test_dump();
	test_keys();
	int k;
	while ((k = read_keys(false)) >= 0) if (k == K_SELECT) menu();
	disc_poll();
	if (exit_wanted) dc_stop();
	pads_latch();
}
