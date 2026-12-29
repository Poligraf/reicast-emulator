/* texconv_test.cpp: the NEON texture conversions against the converters of rend/TexCache.h, byte for byte: random texels, every
 * format, every size from 8 to 1024, strides. Linked with the ARM build's objects instead of its main.cpp. */
#include "rend/mali/mali.h"
#include "rend/TexCache.h"
typedef void Conv(PixelBuffer* pb, u8* in, u32 w, u32 h);
static Conv* const kTw[4] = { &tex1555_TW, &tex565_TW, &tex4444_TW, &texYUV422_TW };
static Conv* const kPl[4] = { &tex1555_PL, &tex565_PL, &tex4444_PL, &texYUV422_PL };
static Conv* const kVq[4] = { &tex1555_VQ, &tex565_VQ, &tex4444_VQ, &texYUV422_VQ };
static u8 in[4 << 20] __attribute__((aligned(16)));
static u16 a[1024 * 1024 + 64], b[1024 * 1024 + 64];
static u32 seed = 1, tests, bad;
static u32 rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static PixelBuffer pb;
static void old(Conv* c, const u8* p, u32 w, u32 h, u32 row) { memset(b, 0xCC, sizeof(b)); pb.init(b, row * 2); c(&pb, (u8*)p, w, h); }
static void check(const char* what, int f, u32 w, u32 h)
{
	tests++;
	if (!memcmp(a, b, sizeof(a))) return;
	u32 i = 0; while (a[i] == b[i]) i++;
	if (bad++ < 10) printf("%s %d %ux%u: texel %u,%u is %04x, should be %04x\n", what, f, w, h, i % w, i / w, a[i], b[i]);
}
#define NEW(call) memset(a, 0xCC, sizeof(a)); call
int main(int argc, char** argv)
{
	const int from = argc > 1 ? atoi(argv[1]) : 0, step = argc > 2 ? atoi(argv[2]) : 1;
	seed += from * 77;
	int n = 0;
	for (int ws = 3; ws <= 10; ws++) for (int hs = 3; hs <= 10; hs++, n++)
	{
		if (n % step != from) continue;
		const u32 w = 1 << ws, h = 1 << hs, at = (rnd() & 0xFFFF) & ~31;
		for (u32 i = 0; i < sizeof(in); i += 4) *(u32*)(in + i) = rnd();
		for (int i = 0; i < 1024; i++) palette_ram[i] = rnd() & 0xFFFF;
		for (int f = 0; f < 4; f++)
		{
			NEW(tc_twiddled(f, a, in + at, w, h)); old(kTw[f], in + at, w, h, w); check("twiddled", f, w, h);
			NEW(tc_planar(f, a, in + at, w, w, h)); old(kPl[f], in + at, w, h, w); check("planar", f, w, h);
			NEW(tc_vq(f, a, in + at + 2048, in + at, w, h)); vq_codebook = in + at; old(kVq[f], in + at, w, h, w); check("vq", f, w, h);
			/* a stride: row by row with the old one */
			const u32 stride = ((rnd() % 31) + 1) * 32;
			if (stride >= w)
			{
				NEW(tc_planar(f, a, in + at, stride, w, h));
				memset(b, 0xCC, sizeof(b));
				for (u32 y = 0; y < h; y++) { pb.init(b + y * w, w * 2); kPl[f](&pb, in + at + y * stride * 2, w, 1); }
				check("stride", f, w, h);
			}
		}
		const u32 p4 = (rnd() & 63) << 4, p8 = (rnd() & 3) << 8;
		NEW(tc_pal4(a, in + at, palette_ram + p4, w, h)); palette_index = p4; old(&texPAL4_TW, in + at, w, h, w); check("pal4", 0, w, h);
		NEW(tc_pal8(a, in + at, palette_ram + p8, w, h)); palette_index = p8; old(&texPAL8_TW, in + at, w, h, w); check("pal8", 0, w, h);
	}
	printf("texconv_test: %u conversions, %u differ\n", tests, bad);
	return bad != 0;
}
