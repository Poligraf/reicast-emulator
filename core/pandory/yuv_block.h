/* yuv_block.h: one 16x16 block of the console's YUV converter: 64 U, 64 V, 4 x 64 Y -> 16 lines of U Y V Y. Tested by tests/yuv_test.cpp */
#ifdef __ARM_NEON__
#include <arm_neon.h>
static inline void yuv_block384(const u8* in, u8* out, u32 stride)
{
	for (int y = 0; y < 8; y++)
	{
		const uint8x8x2_t uv = vzip_u8(vld1_u8(in + y * 8), vld1_u8(in + 64 + y * 8));
		const uint8x16_t c = vcombine_u8(uv.val[0], uv.val[1]);
		const u8* l = in + 128 + (y >= 4 ? 128 : 0) + (y & 3) * 16;      /* the left Y block; the right one is 64 bytes on */
		for (int k = 0; k < 2; k++, l += 8, out += stride)
		{
			const uint8x16x2_t p = vzipq_u8(c, vcombine_u8(vld1_u8(l), vld1_u8(l + 64)));
			vst1q_u8(out, p.val[0]); vst1q_u8(out + 16, p.val[1]);
		}
	}
}
#endif
