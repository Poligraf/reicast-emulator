/* sound_thread.h: see sound_thread.cpp. All but the last two are for the SH4 thread */
#pragma once
#include "types.h"
void snd_slice();                                   /* 32 samples are due */
u32  snd_read_reg(u32 addr, u32 size);              /* AICA registers */
void snd_write_reg(u32 addr, u32 data, u32 size);
void snd_sync();                                    /* waits until the sound thread has done everything */
void snd_stop();                                    /* ends it */
void snd_cdda_sector(s16* sector);
bool snd_ints_later();                              /* true: UpdateSh4Ints has to be left to the SH4 thread */
