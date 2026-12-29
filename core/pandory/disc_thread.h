/* disc_thread.h: see disc_thread.cpp */
#pragma once
#include "types.h"
struct Disc;
void disc_read(Disc* d, u32 fad, u32 count, u8* dst, u32 fmt);   /* as Disc::ReadSectors */
void disc_forget();                                               /* before the image is closed */
