/* mali.h: the renderer for the Pandory DX (Mali-400, GLES2), in two halves that run on two threads (Renderer_if.cpp):
 *   mali_process  ta thread: TA lists -> vertices, textures decoded into plain memory, a short list of draws
 *   mali_draw     gl thread: uploads and draws what mali_process left in the Frame
 * No GL call is made outside the gl thread. */
#pragma once
#include "hw/pvr/Renderer_if.h"
#include <vector>

/* memory for decoded textures: kept from frame to frame, given back when a scene change made it big */
struct Arena
{
	struct Chunk { u8* p; u32 size; };
	std::vector<Chunk> chunks;
	u32 at, used, total;                /* chunk in use, bytes used of it, bytes handed out */
	Arena() : at(0), used(0), total(0) {}
	u8* get(u32 bytes);
	void reset();
};

/* texture work for the gl thread, in order */
struct TexOp
{
	enum { DELETE, UPLOAD };
	u8 op, levels;                      /* UPLOAD: 1 or all mip levels, one after the other in data */
	u16 w, h;
	u32 handle;
	u32 type;                           /* GL_UNSIGNED_SHORT_... */
	const u16* data;
};

struct Draw
{
	u32 first, count;                   /* indices */
	u32 tex;                            /* handle or ~0 */
	u32 clip;                           /* TA tile clip word: 0 none, else the scissor (clip_out: the box to leave out) */
	u16 prog;
	u8 sampler;                         /* bits: 0 clamp u, 1 flip u, 2 clamp v, 3 flip v, 4 filter, 5 mipmaps */
	u8 blend;                           /* src | dst << 3 */
	u8 cull, depth, zwrite, clip_out, shadow;   /* shadow: the polygon takes the modifier volumes' shadow */
	u8 near_part;                       /* drawn in the near part of the depth range, see split_depth() */
	bool same(const Draw& o) const
	{
		return tex == o.tex && clip == o.clip && prog == o.prog && sampler == o.sampler && blend == o.blend && cull == o.cull
			&& depth == o.depth && zwrite == o.zwrite && clip_out == o.clip_out && shadow == o.shadow && near_part == o.near_part;
	}
};

struct Volume { u32 first, count; u8 mode, cull; };     /* triangles of Frame::mod; mode 1, 2: the last ones of a volume */

struct Frame
{
	TA_context* ctx;                    /* vertices, strips, modifier volumes; back to the pool once uploaded */
	std::vector<TexOp> tex;
	std::vector<Draw> op, pt, tr;
	std::vector<u16> tris;              /* translucent triangles, sorted */
	bool sorted;                        /* tr indexes tris (triangles) instead of the strips */
	bool clear_bg;                      /* the background plane is one colour: cleared, not drawn */
	float z_scene, z_max;               /* the nearest depth (1/w) of the scene, and of all: equal when there is no near part */
	std::vector<ModTriangle> mod;       /* shadow volumes, cut at z_scene */
	std::vector<Volume> vol;
	Arena mem;
	Frame() : ctx(0), sorted(false), clear_bg(false), z_scene(1), z_max(1) {}
};

bool mali_init();
bool mali_process(TA_context* ctx, Frame& f);
void mali_draw(Frame& f);               /* draws; the caller swaps */

/* maltex.cpp, ta thread */
u32  maltex_get(TSP tsp, TCW tcw);      /* handle; queues the upload in the current frame */
void maltex_begin(Frame* f);
void maltex_end();

/* texture conversions (texconv.cpp): VRAM -> 16 bit GL texels, w and h powers of two from 8 */
enum { TC_1555, TC_565, TC_4444, TC_YUV };
void tc_twiddled(int fmt, u16* out, const u8* in, u32 w, u32 h);
void tc_planar(int fmt, u16* out, const u8* in, u32 stride, u32 w, u32 h);
void tc_vq(int fmt, u16* out, const u8* in, const u8* codebook, u32 w, u32 h);
void tc_pal4(u16* out, const u8* in, const u32* pal, u32 w, u32 h);
void tc_pal8(u16* out, const u8* in, const u32* pal, u32 w, u32 h);
u32  tc_hash(const u8* p, u32 bytes, u32 seed);

struct MaliRenderer : Renderer
{
	bool Init() { return mali_init(); }
	void Resize(int, int) {}
	void Term() {}
	bool Process(TA_context*) { return false; }
	bool Render() { return false; }
	void Present() {}
	u32 GetTexture(TSP tsp, TCW tcw) { return maltex_get(tsp, tcw); }
};
