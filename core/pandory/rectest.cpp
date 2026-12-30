// rectest.cpp: aids for testing the recompiler; only in builds with -DREC_TEST
#ifdef REC_TEST
#include "types.h"
#include "hw/sh4/sh4_core.h"
#include "hw/sh4/sh4_opcode_list.h"
#include "hw/sh4/dyna/blockmanager.h"
#include "hw/sh4/dyna/shil.h"
#include <stdlib.h>

// PANDORY_TRACE=<from>,<to> (hex): prints the registers at the start of every block in that range
static u32 lo=1,hi=0;

static void DYNACALL trace(u32)
{
	printf("B %08X t%d",next_pc,sr.T);
	for (int i=0;i<16;i++) printf(" %X",r[i]);
	printf(" m%X %X p%X\n",mac.h,mac.l,pr);
}

// PANDORY_COUNTS=1: after every line the program prints: guest and host instructions since the last one;
// at a line with DONE also by shil opcode (only translated code; the routines it calls are not counted)
extern bm_List all_blocks;
extern const char* shil_opcode_name(int op);
static bool counts;
static u64 guest,runs,nops[256];
static double host,ops[256];

//instructions per run; the last ones depend on the way out. round: when it goes on with loop_code
double RuntimeBlockInfo::Cost(double& round)
{
	const u32 end=(relink_offset-(host_code_size-host_opcodes*4))/4;
	round=0;
	if (loop_head)
	{
		round=end-loop_head+3;
		return end+1+loop_stores+(t_live_next?2:0)+1;
	}
	if (fused==2) return end+((t_live_branch?4:1)+1+(t_live_next?2:0)+1)/2.0;
	return host_opcodes;
}

void rectest_fold(RuntimeBlockInfo* b)
{
	if (!b->runs) return;
	const u64 n=b->runs,l=b->loops;
	b->runs=b->loops=0;
	b->total+=n+l;
	double round;
	const double cost=b->Cost(round);
	b->spent+=n*cost+l*round;
	runs+=n+l; guest+=(n+l)*b->guest_opcodes; host+=n*cost+l*round;
	const u32 end=b->relink_offset-(b->host_code_size-b->host_opcodes*4);
	u32 last=b->loop_head*4; int k=254;
	ops[254]+=n*b->loop_head;
	for (size_t i=0;i<b->oplist.size();i++)
	{
		const u32 at=max(last,(u32)b->oplist[i].host_offs);
		ops[k]+=(n+l)*(at-last)/4; nops[k]+=n+l;
		last=at; k=b->oplist[i].op;
	}
	ops[k]+=(n+l)*(end-last)/4; nops[k]+=n+l;
	ops[255]+=n*(cost-end/4)+l*3; nops[255]+=n+l;
}

void rectest_serial(u32 c)
{
	static string line;
	static bool init;
	if (!init) { init=true; counts=getenv("PANDORY_COUNTS")!=0; }
	if (!counts) return;
	if (c!='\n') { line+=(char)c; return; }
	for (size_t i=0;i<all_blocks.size();i++) rectest_fold(all_blocks[i]);
	static u64 lg,lr;
	static double lh;
	if (line.find("DONE")!=string::npos || line.compare(0,2,"T0")==0)
	printf("COUNT %-28.28s guest %9llu host %10.0f per guest %.2f, per block %.1f guest %.1f host\n",line.c_str(),(unsigned long long)(guest-lg),
		host-lh,(host-lh)/(double)(guest-lg+1),(guest-lg)/(double)(runs-lr+1),(host-lh)/(double)(runs-lr+1));
	lg=guest; lh=host; lr=runs;
	if (line.find("DONE")!=string::npos)
		for (int k=0;k<24;k++)
		{
			int best=0;
			for (int i=0;i<256;i++) if (ops[i]>ops[best]) best=i;
			if (!ops[best]) break;
			printf("OP %-14s %5.1f%% of host, %5.2f each\n",best==254?"(block start)":best==255?"(block end)":shil_opcode_name(best),ops[best]*100.0/host,ops[best]/(double)nops[best]);
			ops[best]=0;
		}
	if (line.find("DONE")!=string::npos && getenv("PANDORY_HOT"))
	{
		//the most expensive blocks: guest address, code as words for objdump
		for (int k=0;k<atoi(getenv("PANDORY_HOT"));k++)
		{
			RuntimeBlockInfo* best=0;
			for (size_t i=0;i<all_blocks.size();i++)
			{
				RuntimeBlockInfo* b=all_blocks[i];
				if (b->total>0 && (!best || b->spent>best->spent)) best=b;
			}
			if (!best) break;
			printf("HOT %08X %.1f%% runs %llu guest %d host %d\nCODE",best->addr,best->spent*100.0/host,(unsigned long long)best->total,best->guest_opcodes,best->host_opcodes);
			for (u32 i=0;i<best->host_code_size/4;i++) printf(" %08X",((u32*)best->code)[i]);
			printf("\n");
			best->total=0; best->spent=0;
		}
	}
	line.clear();
}

void rectest_block(RuntimeBlockInfo* blk)
{
	if (getenv("PANDORY_COUNTS")) settings.profile.run_counts=true;
	if (lo>hi)
	{
		const char* e=getenv("PANDORY_TRACE");
		if (!e) return;
		if (sscanf(e,"%x,%x",&lo,&hi)!=2) { lo=1; hi=0; return; }
	}
	if (blk->addr<lo || blk->addr>=hi) return;
	if (getenv("PANDORY_SHIL")) for (size_t i=0;i<blk->oplist.size();i++) printf("SHIL %08X %s\n",blk->addr,blk->oplist[i].dissasm().c_str());
	OpPtr[0xFFFF]=&trace;
	static sh4_opcodelistentry d;
	d=*OpDesc[0xFFFF];
	d.oph=&trace;
	OpDesc[0xFFFF]=&d;
	shil_opcode op;
	op.op=shop_ifb;
	op.flags=op.flags2=op.host_offs=op.guest_offs=0;
	op.rs1=shil_param(FMT_IMM,1);
	op.rs2=shil_param(FMT_IMM,blk->addr);
	op.rs3=shil_param(FMT_IMM,0xFFFF);
	blk->oplist.insert(blk->oplist.begin(),op);
}

/* PANDORY_SH4TEST=<program>:<results>: runs a made-up program (tests/translator_test.py) in place of a game: loaded to 8C010000, it sets the
 * word at 8C00FF00 when it is through; then the 4 MB from 8C200000 go into the file. The same program with Dynarec.Enabled=0 is the reference. */
#include "hw/sh4/sh4_mem.h"
#include <unistd.h>
static std::string test_out;
void sh4test_start()
{
	const char* e=getenv("PANDORY_SH4TEST");
	if (!e || !strchr(e,':')) return;
	test_out=strchr(e,':')+1;
	FILE* f=fopen(std::string(e,strchr(e,':')-e).c_str(),"rb");
	if (!f) die("no test program");
	const u32 n=fread(GetMemPtr(0x8C010000,4),1,15*1024*1024,f);
	fclose(f);
	WriteMem32(0x8C00FF00,0);
	next_pc=0x8C010000;
	sr.SetFull(0x400000F0); UpdateSR();
	fpscr.full=0x00040001; UpdateFPSCR();
	printf("sh4test: %u bytes\n",n);
}
void sh4test_poll()
{
	if (test_out.empty() || ReadMem32(0x8C00FF00)!=0x600DF00D) return;
	FILE* f=fopen(test_out.c_str(),"wb");
	fwrite(GetMemPtr(0x8C200000,4),1,4*1024*1024,f);
	fclose(f);
	printf("sh4test: done\n"); fflush(0);
	_exit(0);
}
#endif
