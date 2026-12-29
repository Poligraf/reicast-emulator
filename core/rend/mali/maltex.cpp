/* maltex.cpp: the texture cache, ta thread. Converted texels go to the frame's memory; the gl thread uploads them. */
#include "mali.h"
#include "rend/TexCache.h"
#include "hw/pvr/pvr_mem.h"
#include "pandory/pandory.h"
#include <GLES2/gl2.h>
#include <map>

/* offset of the 8<<n sized level in a mipmapped texture: bytes at 4 bits a texel, or VQ indices */
static const u32 MipPoint[8] = { 0x00006, 0x00016, 0x00056, 0x00156, 0x00556, 0x01556, 0x05556, 0x15556 };
static const u8 kBpp[8] = { 16, 16, 16, 16, 16, 4, 8, 16 };
static const u8 kConv[8] = { TC_1555, TC_565, TC_4444, TC_YUV, TC_4444, 0, 0, TC_1555 };
static const u16 kType[8] = { GL_UNSIGNED_SHORT_5_5_5_1, GL_UNSIGNED_SHORT_5_6_5, GL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_SHORT_5_6_5,
	GL_UNSIGNED_SHORT_4_4_4_4, 0, 0, GL_UNSIGNED_SHORT_5_5_5_1 };
static const u16 kPalType[4] = { GL_UNSIGNED_SHORT_5_5_5_1, GL_UNSIGNED_SHORT_5_6_5, GL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_SHORT_4_4_4_4 };

struct Tex
{
	volatile u32 dirty;             /* the frame VRAM was written in; 0: as converted. Set by rend_text_invl under the vram lock */
	vram_block* volatile lock;
	TCW tcw;
	u32 handle;
	u32 w, h;
	u32 base, size;                 /* bytes in VRAM: codebook, all levels */
	u32 stride;                     /* planar textures with a stride of their own: the one used, else 0 */
	const u32* pal_rev;
	u32 pal_seen, pal_type;
	const u32* pal;
	u32 hash;
	bool converted;
	u32 used;                       /* frame */
};
static std::map<u64, Tex> cache;
static std::vector<u32> free_handles;
static u32 next_handle;
static Frame* frame;
static u64 last_key;                /* the texture asked for last, valid within a frame */
static Tex* last_tex;

void maltex_mark_dirty(void* tex)   /* vram lock held, any thread */
{
	Tex* t = (Tex*)tex;
	t->lock = 0;
	t->dirty = FrameCount;
}

static void make(Tex& t, TSP tsp, TCW tcw)
{
	t.dirty = FrameCount;
	t.lock = 0;
	t.tcw = tcw;
	if (free_handles.empty()) t.handle = next_handle++;
	else { t.handle = free_handles.back(); free_handles.pop_back(); }
	t.w = 8 << tsp.TexU;
	t.h = 8 << tsp.TexV;
	t.stride = 0;
	t.pal_rev = t.pal = 0;
	t.pal_type = 0;
	t.converted = false;
	if (tcw.PixelFmt == 5) { t.pal_rev = &pal_rev_16[tcw.PalSelect]; t.pal = &palette_ram[tcw.PalSelect << 4]; }
	if (tcw.PixelFmt == 6) { t.pal_rev = &pal_rev_256[tcw.PalSelect >> 4]; t.pal = &palette_ram[(tcw.PalSelect >> 4) << 8]; }
}

static bool is_planar(TCW tcw) { return tcw.ScanOrder && tcw.PixelFmt != 5 && tcw.PixelFmt != 6; }
static u32 stride_of(const Tex& t) { return is_planar(t.tcw) && t.tcw.StrideSel ? (TEXT_CONTROL & 31) * 32 : 0; }

/* a level into out; at: its first byte (planar and twiddled) or first index (VQ) */
static void convert(const Tex& t, u16* out, u32 at, u32 w, u32 h)
{
	const u8* in = &vram.data[at];
	const u32 f = t.tcw.PixelFmt;
	if (f == 4)
	{
		/* bump maps are not supported; the old converters' texels */
		PixelBuffer pb;
		pb.init(out, w * 2);
		if (is_planar(t.tcw)) texBMP_PL(&pb, (u8*)in, w, h);
		else if (t.tcw.VQ_Comp) { vq_codebook = &vram.data[t.base]; texBMP_VQ(&pb, (u8*)in - 2048, w, h); }
		else texBMP_TW(&pb, (u8*)in, w, h);
	}
	else if (f == 5) tc_pal4(out, in, t.pal, w, h);
	else if (f == 6) tc_pal8(out, in, t.pal, w, h);
	else if (is_planar(t.tcw)) tc_planar(kConv[f], out, in, t.stride ? t.stride : w, w, h);
	else if (t.tcw.VQ_Comp) tc_vq(kConv[f], out, in, &vram.data[t.base], w, h);
	else tc_twiddled(kConv[f], out, in, w, h);
}

/* the levels below 8x8: averages of the one above */
static void halve(u16* out, const u16* in, u32 w, u32 type)
{
	static const u16 m565[3] = { 0xF800, 0x07E0, 0x001F }, m4444[4] = { 0xF000, 0x0F00, 0x00F0, 0x000F }, m5551[4] = { 0xF800, 0x07C0, 0x003E, 1 };
	const u16* m = type == GL_UNSIGNED_SHORT_5_6_5 ? m565 : type == GL_UNSIGNED_SHORT_4_4_4_4 ? m4444 : m5551;
	const int n = type == GL_UNSIGNED_SHORT_5_6_5 ? 3 : 4;
	for (u32 y = 0; y < w; y += 2) for (u32 x = 0; x < w; x += 2)
	{
		const u16* p = in + y * w + x;
		u32 v = 0;
		for (int i = 0; i < n; i++) v |= (((u32)(p[0] & m[i]) + (p[1] & m[i]) + (p[w] & m[i]) + (p[w + 1] & m[i])) >> 2) & m[i];
		*out++ = v;
	}
}

static void update(Tex& t, TSP tsp)
{
	const TCW tcw = t.tcw;
	const u32 bpp = kBpp[tcw.PixelFmt], w = t.w, h = t.h;
	const bool planar = is_planar(tcw), vq = tcw.VQ_Comp && !planar && bpp == 16;
	const bool mips = tcw.MipMapped && !planar && w == h;
	t.base = (tcw.TexAddr << 3) & VRAM_MASK;
	t.stride = stride_of(t);
	u32 at = t.base, bytes;
	if (planar) bytes = (t.stride ? t.stride : w) * h * 2;
	else if (vq) { at += 2048 + (mips ? MipPoint[tsp.TexU] : 0); bytes = w * h / 4; }
	else { at += mips ? MipPoint[tsp.TexU] * bpp / 2 : 0; bytes = w * h * bpp / 8; }
	t.size = at + bytes - t.base;
	const u32 type = t.pal ? kPalType[PAL_RAM_CTRL & 3] : kType[tcw.PixelFmt];
	const bool pal_same = !t.pal || (*t.pal_rev == t.pal_seen && type == t.pal_type);
	/* lock first: a write while this converts makes the texture dirty again */
	const bool was_dirty = t.dirty != 0;
	t.dirty = 0;
	if (!t.lock) libCore_vramlock_Lock(t.base, min(t.base + t.size, (u32)VRAM_SIZE) - 1, &t, &t.lock);
	if (t.base + t.size > VRAM_SIZE) { t.converted = true; return; }     /* runs off the end of VRAM: not a texture */
	/* a write to the same 4 KB page need not have been a write to this texture */
	if (was_dirty)
	{
		const u32 hash = tc_hash(&vram.data[t.base & ~15], ((t.base & 15) + t.size + 15) & ~15, t.stride);
		if (t.converted && pal_same && hash == t.hash) { pprof.tex_same++; return; }
		t.hash = hash;
	}
	t.converted = true;
	t.pal_type = type;
	if (t.pal) t.pal_seen = *t.pal_rev;
	const bool chain = mips && settings.rend.UseMipmaps;
	u32 texels = w * h;
	if (chain) texels += texels / 3 + 8;
	u16* out = (u16*)frame->mem.get(texels * 2);
	const TexOp op = { TexOp::UPLOAD, (u8)(chain ? tsp.TexU + 4 : 1), (u16)w, (u16)h, t.handle, type, out };
	convert(t, out, at, w, h);
	if (chain)
	{
		u16* prev = out;
		out += w * h;
		for (int l = (int)tsp.TexU - 1; l >= 0; l--)
		{
			const u32 s = 8 << l;
			convert(t, out, t.base + (vq ? 2048 + MipPoint[l] : MipPoint[l] * bpp / 2), s, s);
			prev = out;
			out += s * s;
		}
		for (u32 s = 8; s > 1; s /= 2)
		{
			halve(out, prev, s, type);
			prev = out;
			out += s * s / 4;
		}
	}
	frame->tex.push_back(op);
	pprof.tex_dec++;
	pprof.tex_bytes += texels * 2;
}

u32 maltex_get(TSP tsp, TCW tcw)
{
	const u64 key = (u64)tcw.full << 32 | (tsp.full & 63);      /* the size; the sampler's state is set at the draw */
	Tex* t = last_tex;
	if (!t || key != last_key)
	{
		std::map<u64, Tex>::iterator i = cache.find(key);
		if (i == cache.end())
		{
			t = &cache[key];
			make(*t, tsp, tcw);
		}
		else t = &i->second;
		last_key = key; last_tex = t;
	}
	t->used = FrameCount;
	if (t->dirty || (t->pal_rev && (*t->pal_rev != t->pal_seen || kPalType[PAL_RAM_CTRL & 3] != t->pal_type)) || (t->tcw.StrideSel && stride_of(*t) != t->stride))
	{
		const u64 s = pandory_profiling ? pandory_ns() : 0;
		update(*t, tsp);
		if (s) pprof.ta_tex += pandory_ns() - s;
	}
	return t->handle;
}

static void drop(std::map<u64, Tex>::iterator i)
{
	Tex& t = i->second;
	/* rend_text_invl may run at this moment on another thread: it clears t.lock with the lock held */
	extern cMutex vramlist_lock;
	vramlist_lock.Lock();
	if (t.lock) libCore_vramlock_Unlock_block_wb(t.lock);
	t.lock = 0;
	vramlist_lock.Unlock();
	const TexOp op = { TexOp::DELETE, 0, 0, 0, t.handle, 0, 0 };
	frame->tex.push_back(op);
	free_handles.push_back(t.handle);
	cache.erase(i);
}

void maltex_begin(Frame* f)
{
	frame = f;
	last_tex = 0;
	std::map<u64, Tex>::iterator i = cache.begin(), n;
	if (KillTex)
	{
		for (; i != cache.end(); i = n) { n = i; ++n; drop(i); }
		KillTex = false;
		return;
	}
	/* what was overwritten and not used again for two seconds, a few at a time; every 16th frame looks */
	if (FrameCount & 15) return;
	for (int k = 0; i != cache.end() && k < 32; i = n)
	{
		n = i; ++n;
		if (i->second.dirty && FrameCount - i->second.used > 120) { drop(i); k++; }
	}
}
void maltex_end() { frame = 0; }
