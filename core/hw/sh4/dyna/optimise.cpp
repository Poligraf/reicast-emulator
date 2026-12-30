/*
	optimise.cpp: makes a decoded block smaller before it is translated

	- constants and copies are carried forward, operations on constants are done here
	- literals (mov.l @(disp,PC),Rn and other constants next to the code) become constants. This is safe because the
	  pages they come from are write protected, see blockmanager.cpp
	  A store in the block itself drops the block, but the rest of it still runs: what it may have changed is read then
	- jsr/jmp to a constant become direct jumps, which are linked (the usual "mov.l func,Rn / jsr @Rn")
	- results nobody reads are not computed
	- a compare that decides the branch at the end of the block is moved there and stays in the CPU's flags. T is a
	  constant on either way then, and only stored on a way where the code may read it before it sets it again
*/
#include "types.h"

#if FEAT_SHREC != DYNAREC_NONE && defined(TARGET_PANDORY)
#include "hw/sh4/sh4_core.h"
#include "hw/sh4/sh4_mem.h"
#include "shil.h"
#include "blockmanager.h"
#include "decoder.h"
#include "pandory/pandory.h"

namespace
{

typedef vector<shil_opcode> Ops;

enum { VK_NONE, VK_CONST, VK_COPY };

//what the registers are known to hold while walking through the block
struct Known
{
	u8 kind[sh4_reg_count];
	u32 val[sh4_reg_count];   //the constant, or the register it is a copy of

	Known() { Reset(); }
	void Reset() { memset(kind,0,sizeof(kind)); }

	void Kill(u32 reg)
	{
		if (reg>=sh4_reg_count) return;
		kind[reg]=VK_NONE;
		for (u32 i=0;i<sh4_reg_count;i++)
			if (kind[i]==VK_COPY && val[i]==reg)
				kind[i]=VK_NONE;
	}
	void Kill(const shil_param& p)
	{
		if (p.is_reg())
			for (u32 i=0;i<p.count();i++)
				Kill(p._reg+i);
	}
	bool Const(const shil_param& p,u32& v) const
	{
		if (p.is_imm()) { v=p._imm; return true; }
		if (p.is_r32i() && kind[p._reg]==VK_CONST) { v=val[p._reg]; return true; }
		return false;
	}
};

shil_param imm(u32 v) { return shil_param(FMT_IMM,v); }

bool is(const shil_param& p,u32 reg) { return p.is_reg() && p._reg<=reg && reg<p._reg+p.count(); }
bool reads(const shil_opcode& op,u32 reg) { return is(op.rs1,reg) || is(op.rs2,reg) || is(op.rs3,reg); }
bool writes(const shil_opcode& op,u32 reg) { return is(op.rd,reg) || is(op.rd2,reg); }

//opcodes that use more registers than they name
bool is_wall(const shil_opcode& op) { return op.op==shop_ifb || op.op==shop_sync_sr || op.op==shop_sync_fpscr; }

bool is_compare(int op)
{
	return op==shop_test || op==shop_seteq || op==shop_setge || op==shop_setgt || op==shop_setae || op==shop_setab;
}
bool is_fcompare(int op) { return op==shop_fseteq || op==shop_fsetgt; }

//no effect but the result
bool is_pure(const shil_opcode& op)
{
	switch(op.op)
	{
	case shop_mov32: case shop_mov64:
	case shop_and: case shop_or: case shop_xor: case shop_not: case shop_add: case shop_sub: case shop_neg:
	case shop_shl: case shop_shr: case shop_sar: case shop_ror: case shop_adc: case shop_sbc: case shop_rocl: case shop_rocr:
	case shop_swaplb: case shop_shld: case shop_shad: case shop_ext_s8: case shop_ext_s16:
	case shop_mul_u16: case shop_mul_s16: case shop_mul_i32: case shop_mul_u64: case shop_mul_s64:
	case shop_test: case shop_seteq: case shop_setge: case shop_setgt: case shop_setae: case shop_setab: case shop_setpeq:
	case shop_fadd: case shop_fsub: case shop_fmul: case shop_fdiv: case shop_fabs: case shop_fneg: case shop_fsqrt:
	case shop_fmac: case shop_fsrra: case shop_fipr: case shop_ftrv: case shop_fsca: case shop_fseteq: case shop_fsetgt:
	case shop_cvt_f2i_t: case shop_cvt_i2f_n: case shop_cvt_i2f_z:
		return true;
	default:
		return false;
	}
}

//may the register of a copy stand in for these operands? (bits: rs1, rs2, rs3)
int copy_operands(int op)
{
	switch(op)
	{
	case shop_mov32: case shop_not: case shop_neg: case shop_ext_s8: case shop_ext_s16: case shop_jdyn: case shop_pref:
	case shop_fabs: case shop_fneg: case shop_fsqrt: case shop_fsrra: case shop_cvt_f2i_t: case shop_cvt_i2f_n: case shop_cvt_i2f_z:
		return 1;
	case shop_add: case shop_sub: case shop_and: case shop_or: case shop_xor: case shop_shl: case shop_shr: case shop_sar: case shop_ror:
	case shop_mul_u16: case shop_mul_s16: case shop_mul_i32: case shop_mul_u64: case shop_mul_s64: case shop_shld: case shop_shad:
	case shop_test: case shop_seteq: case shop_setge: case shop_setgt: case shop_setae: case shop_setab:
	case shop_fadd: case shop_fsub: case shop_fmul: case shop_fdiv: case shop_fseteq: case shop_fsetgt:
		return 3;
	case shop_readm: return 5;
	case shop_writem: return 7;
	case shop_fmac: return 6;                  //rs1 has to be rd
	default: return 0;
	}
}

void use_copy(const Known& k,shil_param& p)
{
	if (!p.is_r32() || k.kind[p._reg]!=VK_COPY) return;
	shil_param src((Sh4RegType)k.val[p._reg]);
	if (src.type==p.type) p=src;
}

void set_const(shil_opcode& op,u32 v)
{
	op.op=shop_mov32;
	op.rs1=imm(v);
	op.rs2=op.rs3=shil_param();
}

//both operands known
bool calc(int op,u32 a,u32 b,u32& v)
{
	switch(op)
	{
	case shop_add: v=a+b; return true;
	case shop_sub: v=a-b; return true;
	case shop_and: v=a&b; return true;
	case shop_or: v=a|b; return true;
	case shop_xor: v=a^b; return true;
	case shop_shl: if (b>31) return false; v=a<<b; return true;
	case shop_shr: if (b>31) return false; v=a>>b; return true;
	case shop_sar: if (b>31) return false; v=(s32)a>>b; return true;
	case shop_ror: if (b>31) return false; v=b?a>>b|a<<(32-b):a; return true;
	case shop_mul_i32: v=a*b; return true;
	case shop_mul_u16: v=(u32)(u16)a*(u16)b; return true;
	case shop_mul_s16: v=(s32)(s16)a*(s16)b; return true;
	case shop_test: v=(a&b)==0; return true;
	case shop_seteq: v=a==b; return true;
	case shop_setge: v=(s32)a>=(s32)b; return true;
	case shop_setgt: v=(s32)a>(s32)b; return true;
	case shop_setae: v=a>=b; return true;
	case shop_setab: v=a>b; return true;
	default: return false;
	}
}

bool commutes(int op)
{
	return op==shop_add || op==shop_and || op==shop_or || op==shop_xor || op==shop_test || op==shop_seteq;
}

//what the block has stored so far (Soulcalibur stores a variable and reads it back like a literal)
struct Stores
{
	bool any;                                   //one that may have gone anywhere
	vector<u32> at;                             //to known addresses, 8 bytes at most
	Stores() : any(false) {}
	void Add(const shil_opcode& op)
	{
		if (op.op!=shop_writem || !op.rs1.is_reg())
		{
			if (op.op!=shop_writem || !(op.rs3.is_null() || op.rs3.is_imm())) { any=true; return; }
			const u32 addr=op.rs1._imm+(op.rs3.is_imm()?op.rs3._imm:0);
			if (IsOnRam(addr)) at.push_back(addr&RAM_MASK);
		}
		else if (op.rs1._reg!=reg_r15 || !(op.rs3.is_null() || op.rs3.is_imm()))   //the stack is never where code is
			any=true;
	}
	bool MayHit(u32 addr,u32 size) const
	{
		addr&=RAM_MASK;
		for (size_t i=0;i<at.size();i++)
			if (at[i]<addr+size && addr<at[i]+8) return true;
		return any;
	}
};

//a value next to the code
bool fold_read(RuntimeBlockInfo* blk,shil_opcode& op,bool pc_relative,const Stores& stores)
{
	const u32 size=op.flags&0x7f;
	const u32 addr=op.rs1._imm;
	if (!blk->guarded || size>4 || !op.rd.is_r32i() || !IsOnRam(addr) || (addr&(size-1)) || stores.MayHit(addr,size))
		return false;

	if (!pc_relative)
	{
		//only from the pages the code is in: elsewhere it is a variable
		const u32 page=(addr&RAM_MASK)/PAGE_SIZE;
		if (page!=(blk->addr&RAM_MASK)/PAGE_SIZE && page!=((blk->addr+blk->sh4_code_size-1)&RAM_MASK)/PAGE_SIZE)
			return false;
	}
	if (!blk->UsePages(addr,size))
		return false;

	set_const(op,size==4?ReadMem32(addr):size==2?(u32)(s16)ReadMem16(addr):(u32)(s8)ReadMem8(addr));
	op.flags=0;
	return true;
}

void forward(RuntimeBlockInfo* blk)
{
	Ops& ops=blk->oplist;
	Known k;
	Stores stores;

	for (size_t i=0;i<ops.size();i++)
	{
		shil_opcode& op=ops[i];
		if (is_wall(op)) { k.Reset(); if (op.op==shop_ifb) stores.Add(op); continue; }

		const bool literal=op.op==shop_readm && op.rs1.is_imm();

		const int cp=copy_operands(op.op);
		if (cp&1) use_copy(k,op.rs1);
		if (cp&2) use_copy(k,op.rs2);
		if (cp&4) use_copy(k,op.rs3);

		u32 a,b,v;
		switch(op.op)
		{
		case shop_mov32:
			if (op.rs1.is_reg() && k.Const(op.rs1,a) && (op.rd.is_r32i() || a==0 || a==0x3F800000))
				op.rs1=imm(a);
			break;

		case shop_not: if (k.Const(op.rs1,a)) set_const(op,~a); break;
		case shop_neg: if (k.Const(op.rs1,a)) set_const(op,0-a); break;
		case shop_ext_s8: if (k.Const(op.rs1,a)) set_const(op,(s8)a); break;
		case shop_ext_s16: if (k.Const(op.rs1,a)) set_const(op,(s16)a); break;

		case shop_shld: case shop_shad:
			if (k.Const(op.rs2,b))
			{
				const bool arith=op.op==shop_shad;
				if (!(b&0x80000000)) { op.op=shop_shl; op.rs2=imm(b&31); }
				else if (b&31) { op.op=arith?shop_sar:shop_shr; op.rs2=imm(32-(b&31)); }
				else if (arith) { op.op=shop_sar; op.rs2=imm(31); }
				else set_const(op,0);
			}
			if (op.op==shop_shld || op.op==shop_shad || op.op==shop_mov32)
				break;
			//falls through: a plain shift now

		case shop_add: case shop_sub: case shop_and: case shop_or: case shop_xor: case shop_shl: case shop_shr: case shop_sar: case shop_ror:
		case shop_mul_i32: case shop_mul_u16: case shop_mul_s16:
		case shop_test: case shop_seteq: case shop_setge: case shop_setgt: case shop_setae: case shop_setab:
		{
			bool ca=k.Const(op.rs1,a),cb=k.Const(op.rs2,b);
			if (ca && cb && calc(op.op,a,b,v)) { set_const(op,v); break; }
			if (ca && !cb && commutes(op.op))
			{
				op.rs1=op.rs2; op.rs2=imm(a);
				b=a; cb=true; ca=false;
			}
			if (!cb || op.op==shop_mul_i32 || op.op==shop_mul_u16 || op.op==shop_mul_s16)
				break;
			op.rs2=imm(b);
			//nothing left to do?
			const bool shift=op.op==shop_shl || op.op==shop_shr || op.op==shop_sar || op.op==shop_ror;
			if (((op.op==shop_add || op.op==shop_sub || op.op==shop_or || op.op==shop_xor || shift) && b==0) || (op.op==shop_and && b==0xFFFFFFFF))
			{
				op.op=shop_mov32; op.rs2=shil_param();
			}
			else if (op.op==shop_and && b==0)
				set_const(op,0);
			break;
		}

		case shop_readm:
			if ((op.flags&0x7f)==8)
			{
				if (op.rs3.is_reg() && k.Const(op.rs3,b)) op.rs3=imm(b);
				break;
			}
			//falls through
		case shop_writem:
		{
			const bool ca=k.Const(op.rs1,a);
			bool cb=k.Const(op.rs3,b);
			if (op.rs3.is_null()) { b=0; cb=true; }
			if (ca && cb)
			{
				if (op.op==shop_readm) { op.rs1=imm(a+b); op.rs3=shil_param(); }
#if HOST_CPU==CPU_ARM
				else if ((op.flags&0x7f)<8) { op.rs1=imm(a+b); op.rs3=shil_param(); }
#endif
				else if (b) op.rs3=imm(b);
			}
			else if (ca && op.rs3.is_reg()) { op.rs1=op.rs3; op.rs3=imm(a); }
			else if (cb && op.rs3.is_reg()) op.rs3=imm(b);
			if (op.rs3.is_imm() && op.rs3._imm==0) op.rs3=shil_param();
			if (op.op==shop_readm && op.rs1.is_imm() && (popt.rec&REC_LITERALS))
				fold_read(blk,op,literal,stores);
			if (op.op==shop_writem) stores.Add(op);
			break;
		}

		case shop_pref: stores.Add(op); break;      //may send a store queue

		case shop_jdyn:
			if (k.Const(op.rs1,a) && (popt.rec&REC_LITERALS) &&
				(blk->BlockType==BET_DynamicJump || blk->BlockType==BET_DynamicCall || blk->BlockType==BET_DynamicRet))
			{
				blk->BranchBlock=a+(op.rs2.is_imm()?op.rs2._imm:0);
				blk->BlockType=blk->BlockType==BET_DynamicCall?BET_StaticCall:BET_StaticJump;
				ops.erase(ops.begin()+i);
				i--;
				continue;
			}
			break;
		}

		//onto itself
		if (op.op==shop_mov32 && op.rs1.is_reg() && op.rd._reg==op.rs1._reg)
		{
			ops.erase(ops.begin()+i);
			i--;
			continue;
		}

		k.Kill(op.rd);
		k.Kill(op.rd2);

		if (op.op==shop_mov32 && op.rd._reg!=reg_pc_dyn)
		{
			if (op.rs1.is_imm())
			{
				if (op.rd.is_r32i()) { k.kind[op.rd._reg]=VK_CONST; k.val[op.rd._reg]=op.rs1._imm; }
			}
			else if (op.rs1.type==op.rd.type && op.rs1._reg!=reg_sr_T && op.rs1._reg!=reg_sr)
			{
				k.kind[op.rd._reg]=VK_COPY; k.val[op.rd._reg]=op.rs1._reg;
			}
		}
	}
}

//shll8 r1 / shll2 r1, add #a,r1 / add #b,r1
void merge_pairs(Ops& ops)
{
	for (size_t j=1;j<ops.size();j++)
	{
		shil_opcode& op=ops[j];
		const bool sum=op.op==shop_add || op.op==shop_sub;
		if (!(sum || op.op==shop_shl || op.op==shop_shr || op.op==shop_sar) || !op.rs2.is_imm() || !op.rd.is_r32i() ||
			!op.rs1.is_reg() || op.rs1._reg!=op.rd._reg)
			continue;
		const u32 rx=op.rd._reg;

		s32 i=j-1;
		while (i>=0 && !is_wall(ops[i]) && !reads(ops[i],rx) && !writes(ops[i],rx))
			i--;
		if (i<0) continue;
		const shil_opcode& p=ops[i];
		if (!p.rs2.is_imm() || !p.rs1.is_reg() || !p.rd.is_r32i() || p.rd._reg!=rx || !p.rd2.is_null())
			continue;
		if (sum?(p.op!=shop_add && p.op!=shop_sub):p.op!=op.op)
			continue;
		if (p.rs1._reg!=rx)
		{
			bool changed=false;
			for (size_t n=i+1;n<j;n++) changed|=writes(ops[n],p.rs1._reg);
			if (changed) continue;
		}

		u32 n;
		if (sum)
		{
			n=(p.op==shop_add?p.rs2._imm:0-p.rs2._imm)+(op.op==shop_add?op.rs2._imm:0-op.rs2._imm);
			//small negative ones fit the instruction as a subtraction
			op.op=(s32)n<0 && (s32)n>=-255?shop_sub:shop_add;
			if (op.op==shop_sub) n=0-n;
		}
		else
		{
			n=p.rs2._imm+op.rs2._imm;
			if (p.rs2._imm>31 || op.rs2._imm>31) continue;
			if (n>31 && op.op!=shop_sar) continue;
			if (n>31) n=31;
		}
		op.rs1=p.rs1;
		op.rs2=imm(n);
		if (n==0) { op.op=shop_mov32; op.rs2=shil_param(); }
		ops.erase(ops.begin()+i);
		j--;
	}
}

void remove_dead(RuntimeBlockInfo* blk,bool t_dead)
{
	Ops& ops=blk->oplist;
	bool live[sh4_reg_count];
	memset(live,1,sizeof(live));
	//the branch itself may read T
	const bool cond=blk->BlockType==BET_Cond_0 || blk->BlockType==BET_Cond_1;
	if (blk->fused==2 || (t_dead && (!cond || blk->has_jcond))) live[reg_sr_T]=false;

	for (s32 i=(s32)ops.size()-1;i>=0;i--)
	{
		shil_opcode& op=ops[i];
		if (is_wall(op)) { memset(live,1,sizeof(live)); continue; }

		bool used=!is_pure(op) || (blk->fused==2 && i==(s32)ops.size()-1);
		const shil_param* d[2]={ &op.rd,&op.rd2 };
		for (int n=0;n<2 && !used;n++)
			if (d[n]->is_reg())
				for (u32 n2=0;n2<d[n]->count();n2++) used|=live[d[n]->_reg+n2];
		if (!used)
		{
			ops.erase(ops.begin()+i);
			continue;
		}
		for (int n=0;n<2;n++)
			if (d[n]->is_reg())
				for (u32 n2=0;n2<d[n]->count();n2++) live[d[n]->_reg+n2]=false;
		const shil_param* s[3]={ &op.rs1,&op.rs2,&op.rs3 };
		for (int n=0;n<3;n++)
			if (s[n]->is_reg())
				for (u32 n2=0;n2<s[n]->count();n2++) live[s[n]->_reg+n2]=true;
	}
}

//does the code at addr set T before it reads it?
bool t_is_set_at(RuntimeBlockInfo* blk,u32 addr)
{
	if (!blk->guarded || !IsOnRam(addr) || addr==0xFFFFFFFF)
		return false;
	const u32 start=addr;

	for (int n=0;n<16;n++,addr+=2)
	{
		const u32 op=ReadMem16(addr);
		bool sets=false;
		switch(op>>12)
		{
		case 0x0:
			switch(op&0xFF)
			{
			case 0x08: case 0x18: case 0x19: sets=true; break;                   //clrt, sett, div0u
			case 0x09: case 0x28: case 0x0A: case 0x1A: case 0x2A: case 0x5A: case 0x6A:   //nop, clrmac, sts
			case 0x12: case 0x22:                                                //stc GBR, VBR
			case 0x83: case 0x93: case 0xA3: case 0xB3: case 0xC3:               //pref, ocbi, ocbp, ocbwb, movca.l
				break;
			default:
				if ((op&15)>=4 && (op&15)<=7) break;                             //mov.x Rm,@(R0,Rn), mul.l
				if ((op&15)>=12) break;                                          //mov.x @(R0,Rm),Rn, mac.l
				return false;                                                    //movt, stc SR, jumps, rte...
			}
			break;
		case 0x2:
			sets=(op&15)==7 || (op&15)==8 || (op&15)==12;                        //div0s, tst, cmp/str
			if ((op&15)==3) return false;
			break;
		case 0x3:
			switch(op&15)
			{
			case 0: case 2: case 3: case 6: case 7: case 11: case 15: sets=true; break;    //cmp/xx, subv, addv
			case 5: case 8: case 12: case 13: break;                             //dmulu, sub, add, dmuls
			default: return false;                                               //div1, subc, addc
			}
			break;
		case 0x4:
			switch(op&0xFF)
			{
			case 0x00: case 0x01: case 0x04: case 0x05: case 0x10: case 0x11: case 0x15: case 0x20: case 0x21: sets=true; break;
			case 0x08: case 0x09: case 0x18: case 0x19: case 0x28: case 0x29:    //shll2...
			case 0x02: case 0x12: case 0x22: case 0x52:                          //sts.l
			case 0x06: case 0x16: case 0x26: case 0x56:                          //lds.l
			case 0x0A: case 0x1A: case 0x2A: case 0x5A:                          //lds
				break;
			default:
				if ((op&15)==12 || (op&15)==13 || (op&15)==15) break;            //shad, shld, mac.w
				return false;                                                    //rotcl, rotcr, jumps, SR...
			}
			break;
		case 0x6:
			if ((op&15)==10) return false;                                       //negc
			break;
		case 0x1: case 0x5: case 0x7: case 0x9: case 0xD: case 0xE:
			break;
		case 0x8:
			if ((op>>8)==0x88) sets=true;                                        //cmp/eq #imm
			else if ((op>>8)!=0x80 && (op>>8)!=0x81 && (op>>8)!=0x84 && (op>>8)!=0x85) return false;
			break;
		case 0xC:
			if ((op>>8)==0xC8) sets=true;                                        //tst #imm
			else if ((op>>8)==0xC3 || (op>>8)>=0xCC) return false;               //trapa, the byte ones
			break;
		case 0xF:
			if ((op&15)==4 || (op&15)==5) sets=true;                             //fcmp
			else if ((op&15)==15) return false;
			break;
		default:
			return false;                                                        //bra, bsr...
		}
		if (sets)
			return blk->UsePages(start,addr+2-start);
	}
	return false;
}

//the compare that decides the branch goes to the end, and with it the need for T in a register
void fuse_branch(RuntimeBlockInfo* blk,bool dead_next,bool dead_branch)
{
	Ops& ops=blk->oplist;
	if (blk->BlockType!=BET_Cond_0 && blk->BlockType!=BET_Cond_1)
		return;

	//where T is read for the branch
	s32 at=ops.size();
	for (size_t i=0;i<ops.size();i++)
		if (ops[i].op==shop_jcond) at=i;

	s32 c=at-1;
	while (c>=0 && !is_wall(ops[c]) && !writes(ops[c],reg_sr_T))
		c--;
	if (c<0 || is_wall(ops[c]) || !(is_compare(ops[c].op) || (is_fcompare(ops[c].op) && HOST_CPU==CPU_ARM)))
		return;

	const shil_opcode cmp=ops[c];
	for (size_t i=c+1;i<ops.size();i++)
	{
		if ((s32)i==at) continue;
		if (is_wall(ops[i]) || reads(ops[i],reg_sr_T) || writes(ops[i],reg_sr_T) ||
			(cmp.rs1.is_reg() && writes(ops[i],cmp.rs1._reg)) || (cmp.rs2.is_reg() && writes(ops[i],cmp.rs2._reg)))
			return;
	}

	//"dt": the subtraction right before it goes along, then it can set the flags itself
	shil_opcode calc;
	bool with_calc=false;
	if (c>0 && ((cmp.op==shop_seteq && cmp.rs2.is_imm() && cmp.rs2._imm==0) || (cmp.op==shop_test && cmp.rs2.is_reg() && cmp.rs2._reg==cmp.rs1._reg)))
	{
		calc=ops[c-1];
		with_calc=(calc.op==shop_sub || calc.op==shop_add || calc.op==shop_and) && calc.rd._reg==cmp.rs1._reg;
		for (size_t i=c+1;i<ops.size() && with_calc;i++)
			if ((s32)i!=at && (reads(ops[i],calc.rd._reg) || (calc.rs1.is_reg() && writes(ops[i],calc.rs1._reg)) || (calc.rs2.is_reg() && writes(ops[i],calc.rs2._reg))))
				with_calc=false;
	}

	if (at<(s32)ops.size()) ops.erase(ops.begin()+at);
	ops.erase(ops.begin()+c);
	if (with_calc)
	{
		ops.erase(ops.begin()+c-1);
		ops.push_back(calc);
	}
	ops.push_back(cmp);
	blk->has_jcond=false;
	blk->fused=1;
	if (HOST_CPU==CPU_ARM)
	{
		//only the flags; Relink stores T
		ops.back().rd=shil_param();
		blk->fused=2;
		blk->t_live_next=!dead_next;
		blk->t_live_branch=!dead_branch;
	}
}

}

void rec_optimise(RuntimeBlockInfo* blk)
{
	if (popt.rec&REC_CONST)
	{
		forward(blk);
		merge_pairs(blk->oplist);
	}

	bool dead_next=false,dead_branch=false,t_dead=false;
	if (popt.rec&REC_TDEAD)
	{
		if (blk->BlockType==BET_Cond_0 || blk->BlockType==BET_Cond_1)
		{
			dead_next=t_is_set_at(blk,blk->NextBlock);
			dead_branch=t_is_set_at(blk,blk->BranchBlock);
			t_dead=dead_next && dead_branch;
		}
		else if (blk->BlockType==BET_StaticJump || blk->BlockType==BET_StaticCall)
			t_dead=t_is_set_at(blk,blk->BranchBlock);
	}

	if (popt.rec&REC_FUSE)
		fuse_branch(blk,dead_next,dead_branch);
	if (popt.rec&REC_CONST)
		remove_dead(blk,t_dead);
}
#endif
