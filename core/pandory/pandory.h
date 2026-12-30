/* pandory.h: reicast on the Pandory DX cabinet (RK3128: 4x Cortex-A7, Mali-400, 640x480).
 *
 * Threads (each switch is an environment variable, 0 = off):
 *   main    SH4 (dynarec), events, menu
 *   ta      PANDORY_TA_THREAD     TA lists -> vertices and draw list, texture decoding
 *   gl      (always)              owns the GL context: uploads, draws, swaps
 *   snd     PANDORY_SOUND_THREAD  ARM7 + AICA mixer, output pacing
 *   disc    PANDORY_DISC_THREAD   reads ahead on the disc image, unpacks CHD
 */
#pragma once
#include "types.h"

enum { PB_NORMAL, PB_FIGHT, PB_DRIVE, PB_N };       /* button layouts */
enum { PS_BOTH, PS_DPAD, PS_ANALOG, PS_N };         /* what the joystick drives */
enum { PF_OFF, PF_AUTO, PF_HALF, PF_N };            /* frame skip */

enum { REC_CONST = 1, REC_LITERALS = 2, REC_FUSE = 4, REC_TDEAD = 8, REC_MEM = 16, REC_SCHED = 32, REC_LOOP = 64, REC_IDLE = 128, REC_ALL = 255 };
struct PandoryOpt
{
	/* menu (saved for each game) */
	int volume;         /* percent */
	int buttons;        /* PB_ */
	int stick;          /* PS_ */
	int shadows;        /* modifier volumes */
	int sort;           /* transparency: 0 by strip, 1 by triangle */
	int frameskip;      /* PF_ */
	int show_speed;
	int cpu;            /* the console's processor, percent; 0: automatic, pandory_cpu.h. The menu knows 0 and 100, PANDORY_CPU the rest */
	/* environment, for comparisons on the device */
	bool ta_thread, sound_thread, disc_thread, sq_fast, merge, profile, pin;
	int rec;            /* recompiler, REC_ */
	int page_smc;       /* 1: write protected pages; 2: every block compares all its code; 0: its first 4 bytes, as r7 */
	bool old_rend;      /* rend/gles, for comparing pictures */
};
extern PandoryOpt popt;

/* main thread */
void pandory_start(int argc, char** argv);          /* first thing: crash note, environment, settings */
void pandory_window_create();
bool pandory_pick_game(char* path, int size);       /* the game list; false: quit */
void pandory_poll();                                /* once a vblank */
void pandory_pad(u32 port);                         /* a maple read of the pad: fills kcode, joyx, ... */
void pandory_game_opened(const char* path);
void disc_error(const char* why);                   /* a disc image that cannot be used: to the log, and kept for the screen */
bool pandory_open_failed();                         /* shows it; false: there is no list to go back to */
void pandory_clock();                               /* the console's clock and settings, after the BIOS files are loaded */
bool pandory_exit_wanted();
void pandory_shutdown();                            /* after the threads ended */
extern bool pandory_no_bios;                        /* dc_boot.bin or dc_flash.bin missing: the list says so */
extern int pandory_exit_code;                       /* 0 quit, 3 back to the game list */

/* gl thread */
bool pandory_ui_pending();                          /* a menu screen waits to be drawn */
void pandory_ui_draw(int w, int h);                 /* draws it (its own GL state; no swap) */
void rend_wake();                                   /* wakes the gl thread (Renderer_if.cpp) */
void pandory_speed_draw(int w, int h);              /* the speed line over the game */
void pandory_gl_release();                          /* the thread's end: destroys the context */

/* sound */
int  pandory_audio_waiting();                       /* frames in the ring */

/* profile: the counters each thread adds to; printed and cleared every 2 s by pandory_profile() */
struct PandoryProf
{
	u64 sh4_wait_ta, sh4_wait_snd, sh4_wait_disc;                  /* ns the SH4 thread stood still */
	u64 ta_parse, ta_tex, ta_wait;                  /* ta thread */
	u64 gl_upload, gl_draw, gl_swap;                /* gl thread */
	u64 snd_busy, snd_wait;                         /* sound thread: work, blocked on a full ring */
	u32 frames_ta, frames_gl, frames_drop;          /* pictures parsed, shown, dropped */
	u32 draws, draws_in, verts, tex_dec, tex_same, tex_bytes, vram_faults, code_faults, code_discards;
};
extern PandoryProf pprof;
extern bool pandory_profiling;
u64 pandory_ns();
void pandory_profile(double vblanks, double seconds, double speed);
void pandory_thread(const char* name, int core);    /* names the calling thread, pins it (-2: any core but the SH4's), registers it for the profile */
