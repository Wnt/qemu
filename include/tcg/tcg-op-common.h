/* SPDX-License-Identifier: MIT */
/*
 * Target independent opcode generation functions.
 *
 * Copyright (c) 2008 Fabrice Bellard
 */

#ifndef TCG_TCG_OP_COMMON_H
#define TCG_TCG_OP_COMMON_H

#include "tcg/tcg.h"
#include "exec/helper-proto-common.h"
#include "exec/helper-gen-common.h"

QEMU_RET_NONNULL
TCGv_i32 tcg_constant_i32(int32_t val);
QEMU_RET_NONNULL
TCGv_i64 tcg_constant_i64(int64_t val);
QEMU_RET_NONNULL
TCGv_vaddr tcg_constant_vaddr(uintptr_t val);
QEMU_RET_NONNULL
TCGv_vec tcg_constant_vec(TCGType type, unsigned vece, int64_t val);
QEMU_RET_NONNULL
TCGv_vec tcg_constant_vec_matching(TCGv_vec match, unsigned vece, int64_t val);

QEMU_RET_NONNULL
TCGv_i128 tcg_zero_i128(void);

QEMU_RET_NONNULL
TCGv_i32 tcg_temp_new_i32(void);
QEMU_RET_NONNULL
TCGv_i64 tcg_temp_new_i64(void);
QEMU_RET_NONNULL
TCGv_ptr tcg_temp_new_ptr(void);
QEMU_RET_NONNULL
TCGv_i128 tcg_temp_new_i128(void);
QEMU_RET_NONNULL
TCGv_vec tcg_temp_new_vec(TCGType type);
QEMU_RET_NONNULL
TCGv_vec tcg_temp_new_vec_matching(TCGv_vec match);

QEMU_RET_NONNULL
TCGv_i32 tcg_global_mem_new_i32(TCGv_ptr reg, intptr_t off, const char *name);
QEMU_RET_NONNULL
TCGv_i64 tcg_global_mem_new_i64(TCGv_ptr reg, intptr_t off, const char *name);
QEMU_RET_NONNULL
TCGv_ptr tcg_global_mem_new_ptr(TCGv_ptr reg, intptr_t off, const char *name);

/* Generic ops.  */
static inline void tcg_gen_insn_start(uint64_t pc, uint64_t a1,
                                      uint64_t a2)
{
    TCGOp *op = tcg_emit_op(INDEX_op_insn_start, INSN_START_WORDS);
    tcg_set_insn_start_param(op, 0, pc);
    tcg_set_insn_start_param(op, 1, a1);
    tcg_set_insn_start_param(op, 2, a2);
}

QEMU_ARG_NONNULL void gen_set_label(TCGLabel *l);
QEMU_ARG_NONNULL void tcg_gen_br(TCGLabel *l);
void tcg_gen_mb(TCGBar);

/**
 * tcg_gen_exit_tb() - output exit_tb TCG operation
 * @tb: The TranslationBlock from which we are exiting
 * @idx: Direct jump slot index, or exit request
 *
 * See tcg/README for more info about this TCG operation.
 * See also tcg.h and the block comment above TB_EXIT_MASK.
 *
 * For a normal exit from the TB, back to the main loop, @tb should
 * be NULL and @idx should be 0.  Otherwise, @tb should be valid and
 * @idx should be one of the TB_EXIT_ values.
 */
void tcg_gen_exit_tb(const TranslationBlock *tb, unsigned idx);

/**
 * tcg_gen_goto_tb() - output goto_tb TCG operation
 * @idx: Direct jump slot index (0 or 1)
 *
 * See tcg/README for more info about this TCG operation.
 *
 * NOTE: In system emulation, direct jumps with goto_tb are only safe within
 * the pages this TB resides in because we don't take care of direct jumps when
 * address mapping changes, e.g. in tlb_flush(). In user mode, there's only a
 * static address translation, so the destination address is always valid, TBs
 * are always invalidated properly, and direct jumps are reset when mapping
 * changes.
 */
void tcg_gen_goto_tb(unsigned idx);

/**
 * tcg_gen_lookup_and_goto_ptr() - look up the current TB, jump to it if valid
 * @addr: Guest address of the target TB
 *
 * If the TB is not valid, jump to the epilogue.
 *
 * This operation is optional. If the TCG backend does not implement goto_ptr,
 * this op is equivalent to calling tcg_gen_exit_tb() with 0 as the argument.
 */
void tcg_gen_lookup_and_goto_ptr(void);
/* Jump to the code of a TB found by the caller; the TB allows goto_ptr. */
void tcg_gen_goto_ptr(TCGv_ptr ptr);

void tcg_gen_plugin_cb(unsigned from);
QEMU_ARG_NONNULL
void tcg_gen_plugin_mem_cb(TCGv_i64 addr, unsigned meminfo);

/*
 * Construct operations from templates.
 */

#define DEF1(NAME, T1) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1);
#define DEF2(NAME, T1, T2) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2);
#define DEF3(NAME, T1, T2, T3) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2, T3);
#define DEF4(NAME, T1, T2, T3, T4) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2, T3, T4);
#define DEF5(NAME, T1, T2, T3, T4, T5) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2, T3, T4, T5);
#define DEF6(NAME, T1, T2, T3, T4, T5, T6) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2, T3, T4, T5, T6);
#define DEF7(NAME, T1, T2, T3, T4, T5, T6, T7) \
    QEMU_ARG_NONNULL void glue(glue(tcg_gen_,NAME),TExt)(T1, T2, T3, T4, T5, T6, T7);

#define TCGV  glue(TCGv,TExt)
#define TExt  _i32
#define TINT  int32_t

#include "tcg-op-def.h.inc"

#undef TExt
#undef TINT

#define TExt  _i64
#define TINT  int64_t

#include "tcg-op-def.h.inc"

#undef TExt
#undef TINT
#undef TCGV

#undef DEF1
#undef DEF2
#undef DEF3
#undef DEF4
#undef DEF5
#undef DEF6
#undef DEF7

/* 32 bit ops */

QEMU_ARG_NONNULL
void tcg_gen_mulsu2_i32(TCGv_i32 rl, TCGv_i32 rh, TCGv_i32 arg1, TCGv_i32 arg2);
QEMU_ARG_NONNULL
void tcg_gen_bswap32_i32(TCGv_i32 ret, TCGv_i32 arg);
QEMU_ARG_NONNULL
void tcg_gen_hswap_i32(TCGv_i32 ret, TCGv_i32 arg);
QEMU_ARG_NONNULL
void tcg_gen_revbit32_i32(TCGv_i32 ret, TCGv_i32 arg);

/* 64 bit ops */

QEMU_ARG_NONNULL
void tcg_gen_addN_i64(int n, TCGv_i64 *r, TCGv_i64 *a, TCGv_i64 *b);
QEMU_ARG_NONNULL
void tcg_gen_mulsu2_i64(TCGv_i64 rl, TCGv_i64 rh, TCGv_i64 arg1, TCGv_i64 arg2);
QEMU_ARG_NONNULL
void tcg_gen_ext32s_i64(TCGv_i64 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_ext32u_i64(TCGv_i64 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_bswap32_i64(TCGv_i64 ret, TCGv_i64 arg, unsigned flags);
QEMU_ARG_NONNULL
void tcg_gen_bswap64_i64(TCGv_i64 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_hswap_i64(TCGv_i64 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_wswap_i64(TCGv_i64 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_revbit32_i64(TCGv_i64 ret, TCGv_i64 arg, unsigned flags);
QEMU_ARG_NONNULL
void tcg_gen_revbit64_i64(TCGv_i64 ret, TCGv_i64 arg);

QEMU_ARG_NONNULL
void tcg_gen_st32_i64(TCGv_i64 arg1, TCGv_ptr arg2, tcg_target_long offset);

QEMU_ARG_NONNULL
void tcg_gen_ld32u_i64(TCGv_i64 ret, TCGv_ptr arg2, tcg_target_long offset);
QEMU_ARG_NONNULL
void tcg_gen_ld32s_i64(TCGv_i64 ret, TCGv_ptr arg2, tcg_target_long offset);

/* Size changing operations.  */

QEMU_ARG_NONNULL
void tcg_gen_extu_i32_i64(TCGv_i64 ret, TCGv_i32 arg);
QEMU_ARG_NONNULL
void tcg_gen_ext_i32_i64(TCGv_i64 ret, TCGv_i32 arg);
QEMU_ARG_NONNULL
void tcg_gen_concat_i32_i64(TCGv_i64 dest, TCGv_i32 low, TCGv_i32 high);
QEMU_ARG_NONNULL
void tcg_gen_extrl_i64_i32(TCGv_i32 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_extrh_i64_i32(TCGv_i32 ret, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_extr_i64_i32(TCGv_i32 lo, TCGv_i32 hi, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_extr32_i64(TCGv_i64 lo, TCGv_i64 hi, TCGv_i64 arg);
QEMU_ARG_NONNULL
void tcg_gen_concat32_i64(TCGv_i64 ret, TCGv_i64 lo, TCGv_i64 hi);

QEMU_ARG_NONNULL
void tcg_gen_extr_i128_i64(TCGv_i64 lo, TCGv_i64 hi, TCGv_i128 arg);
QEMU_ARG_NONNULL
void tcg_gen_concat_i64_i128(TCGv_i128 ret, TCGv_i64 lo, TCGv_i64 hi);

/* 128 bit ops */

QEMU_ARG_NONNULL
void tcg_gen_mov_i128(TCGv_i128 dst, TCGv_i128 src);
QEMU_ARG_NONNULL
void tcg_gen_ld_i128(TCGv_i128 ret, TCGv_ptr base, tcg_target_long offset);
QEMU_ARG_NONNULL
void tcg_gen_st_i128(TCGv_i128 val, TCGv_ptr base, tcg_target_long offset);

QEMU_ARG_NONNULL
void tcg_gen_qemu_ld_chk_i128(TCGv_i128, TCGTemp *, TCGArg, MemOp, TCGType);
QEMU_ARG_NONNULL
void tcg_gen_qemu_st_chk_i128(TCGv_i128, TCGTemp *, TCGArg, MemOp, TCGType);

/* MO_128 accesses on V128 temps; see tcg_can_emit_qemu_ldst_vec() */
bool tcg_can_emit_qemu_ldst_vec(void);
void tcg_gen_qemu_ld_vec_chk(TCGv_vec, TCGTemp *, TCGArg, MemOp, TCGType);
void tcg_gen_qemu_st_vec_chk(TCGv_vec, TCGTemp *, TCGArg, MemOp, TCGType);

/*
 * Anchored guest accesses, for runs of accesses at constant offsets from
 * one base, 64-bit guest addresses.  tcg_gen_qemu_anchor() reads the TLB
 * entry for mmu index idx of the page of lo = base + lo_ofs (truncated
 * to 32 bits when narrow, as all addresses here): *e becomes that entry
 * when it maps the page for loads (ld) or stores and hi = base + hi_ofs
 * is on the same page, else an entry that maps nothing; *pg the page of
 * lo; *p the host address of lo less lo_ofs.  An anchored access to
 * base + ofs, within [lo, hi], goes to p + ofs while e maps pg for the
 * access, through the slow path otherwise.  Not for plugin-instrumented
 * code.
 */
bool tcg_can_emit_qemu_anchor(void);
void tcg_gen_qemu_anchor(TCGv_ptr *e, TCGv_i64 *pg, TCGv_ptr *p,
                         TCGv_i64 base, int32_t lo_ofs, int32_t hi_ofs,
                         bool narrow, TCGArg idx, bool ld);
void tcg_gen_qemu_ld_anc_i32(TCGv_i32 val, TCGv_ptr e, TCGv_i64 pg,
                             TCGv_ptr p, TCGv_i64 base, int32_t ofs,
                             bool narrow, TCGArg idx, MemOp memop);
void tcg_gen_qemu_ld_anc_i64(TCGv_i64 val, TCGv_ptr e, TCGv_i64 pg,
                             TCGv_ptr p, TCGv_i64 base, int32_t ofs,
                             bool narrow, TCGArg idx, MemOp memop);
void tcg_gen_qemu_st_anc_i32(TCGv_i32 val, TCGv_ptr e, TCGv_i64 pg,
                             TCGv_ptr p, TCGv_i64 base, int32_t ofs,
                             bool narrow, TCGArg idx, MemOp memop);
void tcg_gen_qemu_st_anc_i64(TCGv_i64 val, TCGv_ptr e, TCGv_i64 pg,
                             TCGv_ptr p, TCGv_i64 base, int32_t ofs,
                             bool narrow, TCGArg idx, MemOp memop);

QEMU_ARG_NONNULL
void tcg_gen_atomic_cmpxchg_chk_i128(TCGv_i128, TCGTemp *, TCGv_i128,
                                     TCGv_i128, TCGArg, MemOp, TCGType);
QEMU_ARG_NONNULL
void tcg_gen_nonatomic_cmpxchg_chk_i128(TCGv_i128, TCGTemp *, TCGv_i128,
                                        TCGv_i128, TCGArg, MemOp, TCGType);
QEMU_ARG_NONNULL
void tcg_gen_atomic_xchg_chk_i128(TCGv_i128, TCGTemp *, TCGv_i128,
                                  TCGArg, MemOp, TCGType);
QEMU_ARG_NONNULL
void tcg_gen_atomic_fetch_and_chk_i128(TCGv_i128, TCGTemp *, TCGv_i128,
                                       TCGArg, MemOp, TCGType);
QEMU_ARG_NONNULL
void tcg_gen_atomic_fetch_or_chk_i128(TCGv_i128, TCGTemp *, TCGv_i128,
                                      TCGArg, MemOp, TCGType);

/* Vector ops */

QEMU_ARG_NONNULL
void tcg_gen_mov_vec(TCGv_vec, TCGv_vec);
QEMU_ARG_NONNULL
void tcg_gen_dup_i32_vec(unsigned vece, TCGv_vec, TCGv_i32);
QEMU_ARG_NONNULL
void tcg_gen_dup_i64_vec(unsigned vece, TCGv_vec, TCGv_i64);
/* Returns false and emits no code if the V64 bit transfer is unsupported. */
QEMU_ARG_NONNULL
bool tcg_gen_mov_vec_i64(TCGv_i64, TCGv_vec);
QEMU_ARG_NONNULL
void tcg_gen_dup_mem_vec(unsigned vece, TCGv_vec, TCGv_ptr, tcg_target_long);
QEMU_ARG_NONNULL
void tcg_gen_dupi_vec(unsigned vece, TCGv_vec, uint64_t);
QEMU_ARG_NONNULL
void tcg_gen_add_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_sub_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_mul_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_and_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_or_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_xor_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_andc_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_orc_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_nand_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_nor_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_eqv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_not_vec(unsigned vece, TCGv_vec r, TCGv_vec a);
QEMU_ARG_NONNULL
void tcg_gen_neg_vec(unsigned vece, TCGv_vec r, TCGv_vec a);
QEMU_ARG_NONNULL
void tcg_gen_abs_vec(unsigned vece, TCGv_vec r, TCGv_vec a);
QEMU_ARG_NONNULL
void tcg_gen_ssadd_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_usadd_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_sssub_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_ussub_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_smin_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_umin_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_smax_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
QEMU_ARG_NONNULL
void tcg_gen_umax_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);

QEMU_ARG_NONNULL
void tcg_gen_shli_vec(unsigned vece, TCGv_vec r, TCGv_vec a, int64_t i);
QEMU_ARG_NONNULL
void tcg_gen_shri_vec(unsigned vece, TCGv_vec r, TCGv_vec a, int64_t i);
QEMU_ARG_NONNULL
void tcg_gen_sari_vec(unsigned vece, TCGv_vec r, TCGv_vec a, int64_t i);
QEMU_ARG_NONNULL
void tcg_gen_rotli_vec(unsigned vece, TCGv_vec r, TCGv_vec a, int64_t i);
QEMU_ARG_NONNULL
void tcg_gen_rotri_vec(unsigned vece, TCGv_vec r, TCGv_vec a, int64_t i);

QEMU_ARG_NONNULL
void tcg_gen_shls_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_i32 s);
QEMU_ARG_NONNULL
void tcg_gen_shrs_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_i32 s);
QEMU_ARG_NONNULL
void tcg_gen_sars_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_i32 s);
QEMU_ARG_NONNULL
void tcg_gen_rotls_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_i32 s);

QEMU_ARG_NONNULL
void tcg_gen_shlv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec s);
QEMU_ARG_NONNULL
void tcg_gen_shrv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec s);
QEMU_ARG_NONNULL
void tcg_gen_sarv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec s);
QEMU_ARG_NONNULL
void tcg_gen_rotlv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec s);
QEMU_ARG_NONNULL
void tcg_gen_rotrv_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec s);

QEMU_ARG_NONNULL
void tcg_gen_cmp_vec(TCGCond cond, unsigned vece, TCGv_vec r,
                     TCGv_vec a, TCGv_vec b);

QEMU_ARG_NONNULL
void tcg_gen_bitsel_vec(unsigned vece, TCGv_vec r, TCGv_vec a,
                        TCGv_vec b, TCGv_vec c);
QEMU_ARG_NONNULL
void tcg_gen_cmpsel_vec(TCGCond cond, unsigned vece, TCGv_vec r,
                        TCGv_vec a, TCGv_vec b, TCGv_vec c, TCGv_vec d);

/*
 * Scalar IEEE binary floating point on the host, round to nearest even,
 * on the low 64 bits of V64 temps holding doubles.  desc is an
 * FPARITH_* operation, optionally ORed with FPARITH_SINGLE (operate in
 * single precision; the result is widened to double), FPARITH_INEXACT
 * and, for the single operations, FPARITH_SGL_* for operands known to
 * be singles.  Two-operand operations take a and b; c is ignored.
 *
 * The status word: so = (si & ~mask) | the 32-bit word at env + tbl
 * + 4 * st, st being FPARITH_ST_INEXACT (with FPARITH_INEXACT: the
 * result was rounded) | FPARITH_ST_NEG (the result is negative) | the
 * result's FPARITH_CLASS_* << FPARITH_ST_CLASS.  Results the host
 * operation and its inexact test cannot vouch for (non-normal and
 * near-underflow results, operands too small for the error terms,
 * single operations on non-single inputs) come from the function set
 * with tcg_set_fparith_ref(), which the generated code calls with the
 * env pointer, a, c, b, desc and si; it returns r and so and must not
 * raise exceptions.
 */
enum {
    FPARITH_ADD,        /* a + b */
    FPARITH_SUB,        /* a - b */
    FPARITH_MUL,        /* a * b */
    FPARITH_DIV,        /* a / b */
    FPARITH_MADD,       /* a * c + b */
    FPARITH_MSUB,       /* a * c - b */
    FPARITH_NMADD,      /* -(a * c + b) */
    FPARITH_NMSUB,      /* -(a * c - b) */
    FPARITH_RSP,        /* a rounded to single */
    FPARITH_OP_MASK = 0xf,
    FPARITH_SINGLE = 0x10,
    FPARITH_INEXACT = 0x20,
    FPARITH_SGL_A = 0x40,
    FPARITH_SGL_B = 0x80,
    FPARITH_SGL_C = 0x100,
};

enum {
    FPARITH_ST_INEXACT = 1,
    FPARITH_ST_NEG = 2,
    FPARITH_ST_CLASS = 2,       /* shift of the 3-bit class */
};

enum {
    FPARITH_CLASS_NORMAL,
    FPARITH_CLASS_ZERO,
    FPARITH_CLASS_SUBNORMAL,
    FPARITH_CLASS_INF,
    FPARITH_CLASS_QNAN,
};

void tcg_set_fparith_ref(FParithRef fn);
bool tcg_can_emit_fparith(void);

/*
 * IEEE single (the 32 bits of an i32 temp) and double (a V64 temp) for
 * loads and stores of singles.  f32to64: the double of equal value, or
 * for a NaN the function set with tcg_set_fcvt_ref().  f64to32: the
 * single of equal value when there is one (a zero, an infinity, a single
 * normal or subnormal), else that function; with sgl, d is known to
 * hold a single or a NaN.
 */
void tcg_set_fcvt_ref(FCvt32to64Ref to64, FCvt64to32Ref to32);
bool tcg_can_emit_fcvt(void);
void tcg_gen_f32to64_vec(TCGv_vec r, TCGv_i32 s);
void tcg_gen_f64to32_vec(TCGv_i32 r, TCGv_vec d, bool sgl);
void tcg_gen_fparith_vec(unsigned desc, TCGv_vec r, TCGv_i64 so,
                         TCGv_vec a, TCGv_vec c, TCGv_vec b, TCGv_i64 si,
                         int32_t tbl, uint32_t mask);

/*
 * Single precision on the four 32-bit lanes of V128 temps on the host,
 * round to nearest even (VFPARITH_RI* excepted), subnormals neither
 * flushed nor treated as zero.  desc is a VFPARITH_* operation, ORed
 * for the conversions with a scale n << VFPARITH_SCALE.  Unary
 * operations take b.
 *
 * When a lane has a subnormal operand or, for ADD through RI*, a NaN
 * operand or result or, for ADD through RSQRT, a nonzero result of
 * magnitude below 2^-125, r comes from the function set with
 * tcg_set_vfparith_ref() instead, which the generated code calls with
 * the env pointer, desc and a VFParithBuf holding a, b and c.
 */
enum {
    VFPARITH_ADD,       /* a + b */
    VFPARITH_SUB,       /* a - b */
    VFPARITH_MADD,      /* a * c + b, fused */
    VFPARITH_NMSUB,     /* -(a * c - b), fused */
    VFPARITH_RE,        /* 1 / b */
    VFPARITH_RSQRT,     /* 1 / sqrt(b), each rounded */
    VFPARITH_MAX,       /* maximum, -0 < +0 */
    VFPARITH_MIN,       /* minimum, -0 < +0 */
    VFPARITH_RIN,       /* b to integral: nearest even */
    VFPARITH_RIZ,       /* toward zero */
    VFPARITH_RIP,       /* toward +inf */
    VFPARITH_RIM,       /* toward -inf */
    VFPARITH_CMPEQ,     /* all ones if a == b, NaN unordered */
    VFPARITH_CMPGE,     /* a >= b */
    VFPARITH_CMPGT,     /* a > b */
    VFPARITH_CMPB,      /* bit 31: !(a <= b), bit 30: !(a >= -b) */
    VFPARITH_CFS,       /* signed integer b / 2^n */
    VFPARITH_CFU,       /* unsigned integer b / 2^n */
    VFPARITH_CTS,       /* trunc(b * 2^n), saturated; NaN 0 */
    VFPARITH_CTU,       /* same, unsigned */
    VFPARITH_CTS_SAT,   /* all ones where CTS saturates */
    VFPARITH_CTU_SAT,   /* all ones where CTU saturates */
    VFPARITH_OP_MASK = 0x1f,
    VFPARITH_SCALE = 8,
};

void tcg_set_vfparith_ref(VFParithRef fn);
bool tcg_can_emit_vfparith(void);
void tcg_gen_vfparith_vec(unsigned desc, TCGv_vec r,
                          TCGv_vec a, TCGv_vec b, TCGv_vec c);

/*
 * Two-table byte permute of V128 temps, in host byte order: byte i of r
 * is byte idx[i] of a if idx[i] < 16, byte idx[i] - 16 of b if
 * idx[i] < 32; undefined for idx[i] >= 32.
 */
bool tcg_can_emit_perm2(void);
void tcg_gen_perm2_vec(TCGv_vec r, TCGv_vec a, TCGv_vec b, TCGv_vec idx);

/*
 * Each vece element of r = lo(a) * lo(b) + hi(a) * hi(b) of its halves,
 * signed (s) or unsigned (u), modulo 2^(8 << vece).
 */
void tcg_gen_dot2s_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);
void tcg_gen_dot2u_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);

/* r = (a * b + 2^(n - 2)) >> (n - 1) for signed n-bit elements, modulo 2^n */
void tcg_gen_mulhrs_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b);

/*
 * Element 2i of r = element i of a, element 2i + 1 = element i of b, of
 * their low halves, or of their high halves if hi; in host order.
 */
void tcg_gen_zip_vec(unsigned vece, TCGv_vec r, TCGv_vec a, TCGv_vec b,
                     bool hi);

/* V128: r = bytes ofs .. ofs + 15 of the 32 bytes ah:al, 0 < ofs < 16 */
bool tcg_can_emit_extract2_vec(void);
void tcg_gen_extract2_vec(TCGv_vec r, TCGv_vec al, TCGv_vec ah,
                          unsigned ofs);

QEMU_ARG_NONNULL
void tcg_gen_ld_vec(TCGv_vec r, TCGv_ptr base, TCGArg offset);
QEMU_ARG_NONNULL
void tcg_gen_st_vec(TCGv_vec r, TCGv_ptr base, TCGArg offset);
QEMU_ARG_NONNULL
void tcg_gen_stl_vec(TCGv_vec r, TCGv_ptr base, TCGArg offset, TCGType t);

/* Host pointer ops */

TCGv_ptr tcg_constant_ptr_int(intptr_t x);
#define tcg_constant_ptr(X)  tcg_constant_ptr_int((intptr_t)(X))

QEMU_ARG_NONNULL void tcg_gen_ld_ptr(TCGv_ptr r, TCGv_ptr a, intptr_t o);
QEMU_ARG_NONNULL void tcg_gen_st_ptr(TCGv_ptr r, TCGv_ptr a, intptr_t o);
QEMU_ARG_NONNULL void tcg_gen_discard_ptr(TCGv_ptr a);
QEMU_ARG_NONNULL void tcg_gen_add_ptr(TCGv_ptr r, TCGv_ptr a, TCGv_ptr b);
QEMU_ARG_NONNULL void tcg_gen_addi_ptr(TCGv_ptr r, TCGv_ptr a, intptr_t b);
QEMU_ARG_NONNULL void tcg_gen_mov_ptr(TCGv_ptr d, TCGv_ptr s);
QEMU_ARG_NONNULL void tcg_gen_movi_ptr(TCGv_ptr d, intptr_t s);
QEMU_ARG_NONNULL void tcg_gen_brcondi_ptr(TCGCond cond, TCGv_ptr a,
                                          intptr_t b, TCGLabel *label);
QEMU_ARG_NONNULL void tcg_gen_ext_i32_ptr(TCGv_ptr r, TCGv_i32 a);
QEMU_ARG_NONNULL void tcg_gen_trunc_i64_ptr(TCGv_ptr r, TCGv_i64 a);
QEMU_ARG_NONNULL void tcg_gen_extu_ptr_i64(TCGv_i64 r, TCGv_ptr a);
QEMU_ARG_NONNULL void tcg_gen_trunc_ptr_i32(TCGv_i32 r, TCGv_ptr a);

#endif /* TCG_TCG_OP_COMMON_H */
