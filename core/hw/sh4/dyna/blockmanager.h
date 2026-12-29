/*
	In case you wonder, the extern "C" stuff are for the assembly code on beagleboard/pandora
*/
#include "types.h"
#include "decoder.h"
#pragma once

typedef void (*DynarecCodeEntryPtr)();

struct RuntimeBlockInfo_Core
{
	u32 addr;
	DynarecCodeEntryPtr code;
	u32 lookups;
};

struct RuntimeBlockInfo: RuntimeBlockInfo_Core
{
	void Setup(u32 pc,fpscr_t fpu_cfg);
	const char* hash(bool full=true, bool reloc=false);

	u32 host_code_size;	//in bytes
	u32 sh4_code_size; //in bytes

	u32 runs;
	s32 staging_runs;

	/*
		
	*/
	fpscr_t fpu_cfg;
	u32 guest_cycles;
	u32 guest_opcodes;
	u32 host_opcodes;


	u32 BranchBlock; //if not 0xFFFFFFFF then jump target
	u32 NextBlock;   //if not 0xFFFFFFFF then next block (by position)

	//0 if not available
	RuntimeBlockInfo* pBranchBlock;
	RuntimeBlockInfo* pNextBlock; 

	u32 relink_offset;
	u32 relink_data;
	u32 csc_RetCache; //only for stats for now

	BlockEndType BlockType;
	bool has_jcond;
#ifdef REC_TEST
	u64 total;
	u32 loops,loop_head,loop_stores;
	double spent;
	double Cost(double& round);
#endif
	u8 fused;              //1: the last op is the compare for the branch at the end; 2: and it only sets the flags,
	bool t_live_next;      //T has to be stored on the ways out where these are set
	bool t_live_branch;

	vector<shil_opcode> oplist;

	bool contains_code(u8* ptr)
	{
		return ((unat)(ptr-(u8*)code))<host_code_size;
	}

	virtual ~RuntimeBlockInfo();

	virtual u32 Relink()=0;
	virtual void Relocate(void* dst)=0;
	
	//predecessors references
	vector<RuntimeBlockInfo*> pre_refs;

	void AddRef(RuntimeBlockInfo* other);
	void RemRef(RuntimeBlockInfo* other);

	void Discard();
	void UpdateRefs();

	u32 memops;
	u32 linkedmemops;

	//what the block was made from: code and the literals taken over from it
	bool guarded;          //its RAM pages are write protected: no check needed when it runs
	u32 list_index;        //in all_blocks
	u32 generation;        //bm_generation when it was translated
	vector<u16> pages;     //RAM pages, when guarded
	vector<u32> source;    //a copy of the code, when it checks itself
	bool UsePages(u32 start,u32 len);   //guards them; false: at least one can't be
};

struct CachedBlockInfo: RuntimeBlockInfo_Core
{
	RuntimeBlockInfo* block;
};

typedef vector<RuntimeBlockInfo*> bm_List;

void bm_WriteBlockMap(const string& file);


DynarecCodeEntryPtr DYNACALL bm_GetCode(u32 addr);


#if HOST_OS==OS_LINUX
extern "C" {
#endif
DynarecCodeEntryPtr DYNACALL bm_GetCode2(u32 addr);
#if HOST_OS==OS_LINUX
}
#endif

RuntimeBlockInfo* bm_GetBlock(void* dynarec_code);
RuntimeBlockInfo* bm_GetStaleBlock(void* dynarec_code);
extern u32 bm_generation;            //counts how often the code cache was emptied
RuntimeBlockInfo* DYNACALL bm_GetBlock(u32 addr);

void bm_AddBlock(RuntimeBlockInfo* blk);
void bm_Discard(RuntimeBlockInfo* blk);             //one block: unlinks it from the others
bool bm_RamWriteAccess(u8* address);                //fault handler: true if it was a guarded page
void bm_RamWriteRange(u32 dst,u32 len);             //before a big write: opens its pages at once
bool bm_GuardOn();
void bm_Reset();
void bm_Periodical_1s();
void bm_Periodical_14k();
void bm_Sort();

void bm_Init();
void bm_Term();

void bm_vmem_pagefill(void** ptr,u32 PAGE_SZ);
