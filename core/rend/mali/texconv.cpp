/* texconv.cpp: Dreamcast textures to 16 bit GL texels, NEON. The result is the one of rend/TexCache.h's converters, bit for bit
 * (tests/texconv_test.cpp). On other processors these functions call those converters. */
#include "mali.h"
#include "rend/TexCache.h"

/* tells whether VRAM changed since the last conversion. Each step keeps every bit of the state, so one changed word always shows. */
u32 tc_hash(const u8* p, u32 bytes, u32 seed)
{
	const u32* w = (const u32*)p;
	u32 a = seed, b = seed ^ 0x55555555, c = seed + 0x12345678, d = ~seed;
	for (u32 n = bytes / 16; n; n--, w += 4)
	{
		a = (a ^ w[0]) * 0x9E3779B1u; a ^= a >> 15;
		b = (b ^ w[1]) * 0x9E3779B1u; b ^= b >> 15;
		c = (c ^ w[2]) * 0x9E3779B1u; c ^= c >> 15;
		d = (d ^ w[3]) * 0x9E3779B1u; d ^= d >> 15;
	}
	a = (a ^ b) * 0x85EBCA77u; a ^= a >> 13;
	a = (a ^ c) * 0x85EBCA77u; a ^= a >> 13;
	a = (a ^ d) * 0x85EBCA77u; a ^= a >> 13;
	return a;
}

#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>

/* C's signed division by 2^K, which rounds towards 0 */
template <int K> static inline int16x8_t div2(int16x8_t v)
{
	return vshrq_n_s16(vaddq_s16(v, vreinterpretq_s16_u16(vshrq_n_u16(vreinterpretq_u16_s16(vshrq_n_s16(v, 15)), 16 - K))), K);
}

/* eight texels of a row (YUV: U Y V Y pairs) */
template <int F> static inline uint16x8_t conv(uint16x8_t v)
{
	if (F == TC_565) return v;
	if (F == TC_1555) return vsriq_n_u16(vshlq_n_u16(v, 1), v, 15);
	if (F == TC_4444) return vsriq_n_u16(vshlq_n_u16(v, 4), v, 12);
	const int16x8_t y = vreinterpretq_s16_u16(vshrq_n_u16(v, 8));
	const int16x8_t c = vsubq_s16(vreinterpretq_s16_u16(vandq_u16(v, vdupq_n_u16(255))), vdupq_n_s16(128));
	const int16x8x2_t uv = vtrnq_s16(c, c);
	const int16x8_t v11 = vmulq_n_s16(uv.val[1], 11);
	const uint8x8_t r = vqmovun_s16(vaddq_s16(y, div2<3>(v11)));
	const uint8x8_t g = vqmovun_s16(vsubq_s16(y, div2<5>(vaddq_s16(vmulq_n_s16(uv.val[0], 11), vaddq_s16(v11, v11)))));
	const uint8x8_t b = vqmovun_s16(vaddq_s16(y, div2<6>(vmulq_n_s16(uv.val[0], 110))));
	uint16x8_t o = vshll_n_u8(r, 8);
	o = vsriq_n_u16(o, vshll_n_u8(g, 8), 5);
	return vsriq_n_u16(o, vshll_n_u8(b, 8), 11);
}

/* 16 texels in twiddled order (y0 x0 y1 x1) to rows: a = rows 0 1, b = rows 2 3 */
static inline void untwiddle(uint16x8_t& a, uint16x8_t& b)
{
	const uint16x8x2_t t = vuzpq_u16(a, b);                        /* y0 = 0: 0 2 4 6 8 10 12 14, y0 = 1 */
	const uint32x4x2_t e = vuzpq_u32(vreinterpretq_u32_u16(t.val[0]), vreinterpretq_u32_u16(t.val[1]));
	a = vreinterpretq_u16_u32(e.val[0]);                           /* 0 2 8 10, 1 3 9 11 */
	b = vreinterpretq_u16_u32(e.val[1]);                           /* 4 6 12 14, 5 7 13 15 */
}

#define TW_LOOP(body) \
	const u32 bcx = bitscanrev(w) - 3, bcy = bitscanrev(h) - 3; \
	for (u32 y = 0; y < h; y += 4, out += w * 4) \
	{ \
		u16 *r0 = out, *r1 = out + w, *r2 = r1 + w, *r3 = r2 + w; \
		const u32 yo = detwiddle[1][bcx][y]; \
		const u32* xo = detwiddle[0][bcy]; \
		for (u32 x = 0; x < w; x += 4, r0 += 4, r1 += 4, r2 += 4, r3 += 4) { const u32 at = xo[x] + yo; body } \
	}
#define PUT(a, b) \
	vst1_u16(r0, vget_low_u16(a)); vst1_u16(r1, vget_high_u16(a)); vst1_u16(r2, vget_low_u16(b)); vst1_u16(r3, vget_high_u16(b));

template <int F> static void twiddled(u16* out, const u16* in, u32 w, u32 h)
{
	TW_LOOP(
		uint16x8_t a = vld1q_u16(in + at); uint16x8_t b = vld1q_u16(in + at + 8);
		untwiddle(a, b);
		a = conv<F>(a); b = conv<F>(b);
		PUT(a, b)
	)
}
void tc_twiddled(int fmt, u16* out, const u8* in, u32 w, u32 h)
{
	const u16* s = (const u16*)in;
	switch (fmt)
	{
	case TC_1555: twiddled<TC_1555>(out, s, w, h); break;
	case TC_565: twiddled<TC_565>(out, s, w, h); break;
	case TC_4444: twiddled<TC_4444>(out, s, w, h); break;
	default: twiddled<TC_YUV>(out, s, w, h); break;
	}
}

template <int F> static void planar(u16* out, const u16* in, u32 stride, u32 w, u32 h)
{
	for (u32 y = 0; y < h; y++, in += stride - w)
		for (u32 x = 0; x < w; x += 8, in += 8, out += 8) vst1q_u16(out, conv<F>(vld1q_u16(in)));
}
void tc_planar(int fmt, u16* out, const u8* in, u32 stride, u32 w, u32 h)
{
	const u16* s = (const u16*)in;
	switch (fmt)
	{
	case TC_1555: planar<TC_1555>(out, s, stride, w, h); break;
	case TC_565: planar<TC_565>(out, s, stride, w, h); break;
	case TC_4444: planar<TC_4444>(out, s, stride, w, h); break;
	default: planar<TC_YUV>(out, s, stride, w, h); break;
	}
}

/* the 256 blocks of 2x2 texels as rows, converted once */
template <int F> static void codebook(u32 (*cb)[2], const u16* in)
{
	for (int i = 0; i < 256; i += 2, in += 8)
	{
		const uint16x4x2_t b0 = vuzp_u16(vld1_u16(in), vld1_u16(in));          /* 0 2 0 2, 1 3 1 3 */
		const uint16x4x2_t b1 = vuzp_u16(vld1_u16(in + 4), vld1_u16(in + 4));
		const uint32x2x2_t r0 = vtrn_u32(vreinterpret_u32_u16(b0.val[0]), vreinterpret_u32_u16(b0.val[1]));
		const uint32x2x2_t r1 = vtrn_u32(vreinterpret_u32_u16(b1.val[0]), vreinterpret_u32_u16(b1.val[1]));
		vst1q_u16((u16*)cb[i], conv<F>(vreinterpretq_u16_u32(vcombine_u32(r0.val[0], r1.val[0]))));
	}
}
void tc_vq(int fmt, u16* out, const u8* in, const u8* book, u32 w, u32 h)
{
	u32 cb[256][2] __attribute__((aligned(16)));
	const u16* s = (const u16*)book;
	switch (fmt)
	{
	case TC_1555: codebook<TC_1555>(cb, s); break;
	case TC_565: codebook<TC_565>(cb, s); break;
	case TC_4444: codebook<TC_4444>(cb, s); break;
	default: codebook<TC_YUV>(cb, s); break;
	}
	TW_LOOP(
		const u8* q = in + at / 4;
		const u32* c0 = cb[q[0]]; const u32* c1 = cb[q[1]]; const u32* c2 = cb[q[2]]; const u32* c3 = cb[q[3]];
		((u32*)r0)[0] = c0[0]; ((u32*)r0)[1] = c2[0];
		((u32*)r1)[0] = c0[1]; ((u32*)r1)[1] = c2[1];
		((u32*)r2)[0] = c1[0]; ((u32*)r2)[1] = c3[0];
		((u32*)r3)[0] = c1[1]; ((u32*)r3)[1] = c3[1];
	)
}

void tc_pal4(u16* out, const u8* in, const u32* pal, u32 w, u32 h)
{
	u8 lo[16], hi[16];
	for (int i = 0; i < 16; i++) { lo[i] = pal[i]; hi[i] = pal[i] >> 8; }
	const uint8x8x2_t tl = { { vld1_u8(lo), vld1_u8(lo + 8) } };
	const uint8x8x2_t th = { { vld1_u8(hi), vld1_u8(hi + 8) } };
	const uint8x8_t m = vdup_n_u8(15);
	TW_LOOP(
		const uint8x8_t v = vld1_u8(in + at / 2);
		const uint8x8x2_t n = vzip_u8(vand_u8(v, m), vshr_n_u8(v, 4));             /* the low nibble comes first */
		const uint8x8x2_t p0 = vzip_u8(vtbl2_u8(tl, n.val[0]), vtbl2_u8(th, n.val[0]));
		const uint8x8x2_t p1 = vzip_u8(vtbl2_u8(tl, n.val[1]), vtbl2_u8(th, n.val[1]));
		uint16x8_t a = vreinterpretq_u16_u8(vcombine_u8(p0.val[0], p0.val[1]));
		uint16x8_t b = vreinterpretq_u16_u8(vcombine_u8(p1.val[0], p1.val[1]));
		untwiddle(a, b);
		PUT(a, b)
	)
}
void tc_pal8(u16* out, const u8* in, const u32* pal32, u32 w, u32 h)
{
	u16 pal[256];
	for (int i = 0; i < 256; i++) pal[i] = pal32[i];
	TW_LOOP(
		const u32* p = (const u32*)(in + at);
		const u32 a = p[0]; const u32 b = p[1]; const u32 c = p[2]; const u32 d = p[3];
		r0[0] = pal[a & 255]; r1[0] = pal[a >> 8 & 255]; r0[1] = pal[a >> 16 & 255]; r1[1] = pal[a >> 24];
		r2[0] = pal[b & 255]; r3[0] = pal[b >> 8 & 255]; r2[1] = pal[b >> 16 & 255]; r3[1] = pal[b >> 24];
		r0[2] = pal[c & 255]; r1[2] = pal[c >> 8 & 255]; r0[3] = pal[c >> 16 & 255]; r1[3] = pal[c >> 24];
		r2[2] = pal[d & 255]; r3[2] = pal[d >> 8 & 255]; r2[3] = pal[d >> 16 & 255]; r3[3] = pal[d >> 24];
	)
}

#else

typedef void Conv(PixelBuffer* pb, u8* in, u32 w, u32 h);
static Conv* const kTw[4] = { &tex1555_TW, &tex565_TW, &tex4444_TW, &texYUV422_TW };
static Conv* const kPl[4] = { &tex1555_PL, &tex565_PL, &tex4444_PL, &texYUV422_PL };
static Conv* const kVq[4] = { &tex1555_VQ, &tex565_VQ, &tex4444_VQ, &texYUV422_VQ };
static void run(Conv* c, u16* out, const u8* in, u32 w, u32 h)
{
	PixelBuffer pb;
	pb.init(out, w * 2);
	c(&pb, (u8*)in, w, h);
}
void tc_twiddled(int fmt, u16* out, const u8* in, u32 w, u32 h) { run(kTw[fmt], out, in, w, h); }
void tc_planar(int fmt, u16* out, const u8* in, u32 stride, u32 w, u32 h)
{
	for (u32 y = 0; y < h; y++) run(kPl[fmt], out + y * w, in + y * stride * 2, w, 1);
}
void tc_vq(int fmt, u16* out, const u8* in, const u8* book, u32 w, u32 h)
{
	vq_codebook = (u8*)book;
	run(kVq[fmt], out, in - 256 * 4 * 2, w, h);
}
void tc_pal4(u16* out, const u8* in, const u32* pal, u32 w, u32 h) { palette_index = pal - palette_ram; run(&texPAL4_TW, out, in, w, h); }
void tc_pal8(u16* out, const u8* in, const u32* pal, u32 w, u32 h) { palette_index = pal - palette_ram; run(&texPAL8_TW, out, in, w, h); }
#endif
