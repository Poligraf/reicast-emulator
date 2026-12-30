/* yuv_test.cpp: the NEON block of the YUV converter against the plain one, byte for byte. arm-linux-gnueabihf-g++ -mfpu=neon-vfpv4 -mfloat-abi=hard
 * -mcpu=cortex-a7 -O2 -Icore core/pandory/tests/yuv_test.cpp, run on the cabinet or under qemu: "yuv ok". With -DBREAK it must fail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned u32;
#include "pandory/yuv_block.h"
/* reicast r7's own code */
static u32 YUV_x_size;
static void YUV_Block8x8(u8* inuv,u8* iny, u8* out)
{
	u8* line_out_0=out+0;
	u8* line_out_1=out+YUV_x_size*2;

	for (int y=0;y<8;y+=2)
	{
		for (int x=0;x<8;x+=2)
		{
			u8 u=inuv[0];
			u8 v=inuv[64];

			line_out_0[0]=u;
			line_out_0[1]=iny[0];
			line_out_0[2]=v;
			line_out_0[3]=iny[1];

			line_out_1[0]=u;
			line_out_1[1]=iny[8+0];
			line_out_1[2]=v;
			line_out_1[3]=iny[8+1];

			inuv+=1;
			iny+=2;

			line_out_0+=4;
			line_out_1+=4;
		}
		iny+=8;
		inuv+=4;

		line_out_0+=YUV_x_size*4-8*2;
		line_out_1+=YUV_x_size*4-8*2;
	}
}

static void YUV_Block384(u8* in, u8* out)
{
	u8* inuv=in;
	u8* iny=in+128;
	u8* p_out=out;

	YUV_Block8x8(inuv+ 0,iny+  0,p_out);                    //(0,0)
	YUV_Block8x8(inuv+ 4,iny+64,p_out+8*2);                 //(8,0)
	YUV_Block8x8(inuv+32,iny+128,p_out+YUV_x_size*8*2);     //(0,8)
	YUV_Block8x8(inuv+36,iny+192,p_out+YUV_x_size*8*2+8*2); //(8,8)
}

static void plain(const u8* in, u8* out, u32 stride) { YUV_x_size = stride / 2; YUV_Block384((u8*)in, out); }
int main()
{
	static u8 in[384], a[16 * 2048 + 64], b[16 * 2048 + 64];
	for (int n = 0; n < 5000; n++)
	{
		const u32 stride = 32 * (1 + rand() % 64);
		for (int i = 0; i < 384; i++) in[i] = rand();
		memset(a, 0x5A, sizeof(a)); memset(b, 0x5A, sizeof(b));
		plain(in, a, stride); yuv_block384(in, b, stride);
#ifdef BREAK
		b[33] ^= n == 4999;
#endif
		if (memcmp(a, b, sizeof(a))) { printf("FAIL: block %d, stride %u\n", n, stride); return 1; }
	}
	puts("yuv ok");
	return 0;
}
