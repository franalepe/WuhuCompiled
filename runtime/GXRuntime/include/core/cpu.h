// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOLRECOMP_CPU_H
#define DOLRECOMP_CPU_H

#include "types.h"
#include <math.h>
#ifdef __cplusplus
extern "C" {
#endif
// more msvc shit fuck msvc
#if defined(_MSC_VER)
#define GXRUNTIME_ALWAYS_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define GXRUNTIME_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define GXRUNTIME_ALWAYS_INLINE inline
#endif

#if defined(__GNUC__) || defined(__clang__)
#define GXRUNTIME_LIKELY(x) __builtin_expect(!!(x), 1)
#define GXRUNTIME_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define GXRUNTIME_LIKELY(x) (x)
#define GXRUNTIME_UNLIKELY(x) (x)
#endif

// Minimal CPU support ABI for generated code and CPU tests.
//
// ABI status:
// - Fields up through `ram_size` intentionally mirror DolRecomp's current
//   generated-code CPUState contract.
// - GXRuntime extends that contract only at the tail with `external_pointer`,
//   used as a fast path for host-backed external memory such as locked cache.
// - Do not insert fields into the mirrored prefix without coordinating a
//   generated-code ABI bump with DolRecomp.
// - ABI v2 adds `downcount` at the tail: a guest-cycle charge accumulator.
//   Generated code subtracts each basic block's Gekko cycle cost (mirroring
//   Dolphin's PPCTables costs) at block entry; the embedding environment
//   consumes and resets it (Dolphin chassis: per-dispatch flush into
//   ppc_state.downcount). Hosts that do not meter guest time may ignore it
//   (s64: it cannot wrap in any realistic session).
// - ABI v4 adds `cycle_budget` directly after `downcount`, mirroring the
//   field DolRecomp added to its generated-code CPUState in f0a86be. The
//   prefix is shared with generated code, so the field must sit at the same
//   offset on both sides; hosts that do not meter guest time may ignore it.
// - ABI v5 adds `l1_cache`, `l1_cache_size`, `gather_pipe_count`,
//   `gather_pipe_flush`, and `gather_pipe_buf[128]` for direct L1 cache access
//   and in-DLL buffered GX Write-Gather Pipe transfers.
// - ABI v6 adds `fast_page_table` (128 KB page lookup table) at the tail.
#define GXRUNTIME_CPU_ABI_VERSION 6u
#define GXRUNTIME_CPU_ABI_DOLRECOMP_PREFIX 1u
#define GXRUNTIME_CPU_ABI_EXTERNAL_POINTER_EXTENSION 1u

#define GC_MAIN_RAM_SIZE    (24 * 1024 * 1024)
#define GC_RAM_BASE         0x80000000u
#define GC_RAM_UNCACHED     0xC0000000u

#define PPC_EXC_PROGRAM        0x00000001u
#define PPC_EXC_DSI            0x00000002u
#define PPC_EXC_ALIGNMENT      0x00000004u
#define PPC_EXC_SYSTEM_CALL    0x00000008u
#define PPC_EXC_MACHINE_CHECK  0x00000010u
#define PPC_EXC_FP_UNAVAILABLE 0x00000020u

#define PPC_PROGRAM_FP        0x00100000u
#define PPC_PROGRAM_ILLEGAL   0x00080000u
#define PPC_PROGRAM_PRIV      0x00040000u
#define PPC_PROGRAM_TRAP      0x00020000u

#define PPC_DSI_EAR_DISABLED  0x00100000u

#define PPC_VECTOR_MACHINE_CHECK  0x00200u
#define PPC_VECTOR_DSI            0x00300u
#define PPC_VECTOR_ALIGNMENT      0x00600u
#define PPC_VECTOR_PROGRAM        0x00700u
#define PPC_VECTOR_FP_UNAVAILABLE 0x00800u
#define PPC_VECTOR_SYSTEM_CALL    0x00C00u

#define PPC_HID2_LSQE   0x80000000u
#define PPC_HID2_PSE    0x20000000u
#define PPC_HID2_LCE    0x10000000u
#define PPC_HID2_DCHERR 0x00800000u
#define PPC_HID2_DCHEE  0x00080000u

#define PPC_BIT(n) (1u << (31u - (n)))
#define PPC_MSR_RFI_MASK 0x87C0FFFFu
#define PPC_MSR_POW PPC_BIT(13)
#define PPC_MSR_ILE PPC_BIT(15)
#define PPC_MSR_EE  PPC_BIT(16)
#define PPC_MSR_PR  PPC_BIT(17)
#define PPC_MSR_FP  PPC_BIT(18)
#define PPC_MSR_ME  PPC_BIT(19)
#define PPC_MSR_FE0 PPC_BIT(20)
#define PPC_MSR_SE  PPC_BIT(21)
#define PPC_MSR_BE  PPC_BIT(22)
#define PPC_MSR_FE1 PPC_BIT(23)
#define PPC_MSR_IP  PPC_BIT(25)
#define PPC_MSR_IR  PPC_BIT(26)
#define PPC_MSR_DR  PPC_BIT(27)
#define PPC_MSR_PM  PPC_BIT(29)
#define PPC_MSR_RI  PPC_BIT(30)
#define PPC_MSR_LE  PPC_BIT(31)

#define PPC_EAR_ENABLE 0x80000000u
#define PPC_SRR1_MACHINE_CHECK_DCBZL PPC_BIT(10)

typedef struct CPUState CPUState;

typedef u64 (*PPCExternalRead)(CPUState* cpu, u32 ea, u8 size);
typedef void (*PPCExternalWrite)(CPUState* cpu, u32 ea, u64 value, u8 size);
typedef u32 (*PPCExternalRead32)(CPUState* cpu, u32 ea, u8 rid);
typedef void (*PPCExternalWrite32)(CPUState* cpu, u32 ea, u32 value, u8 rid);
typedef void* (*PPCExternalPointer)(CPUState* cpu, u32 ea, u32 size);
typedef void (*PPCInstructionFallback)(CPUState* cpu, u32 raw, u32 cia);
typedef bool (*PPCHostCall)(CPUState* cpu, u32 address);
typedef u32 (*PPCSPRRead)(CPUState* cpu, u16 spr, u32 cia);
typedef void (*PPCSPRWrite)(CPUState* cpu, u16 spr, u32 value, u32 cia);
typedef void (*PPCCacheControl)(CPUState* cpu, u8 operation, u32 ea, u32 cia);
typedef void (*PPCGatherPipeFlush)(CPUState* cpu);

enum {
    PPC_CACHE_DCBST,
    PPC_CACHE_DCBF,
    PPC_CACHE_DCBI,
    PPC_CACHE_ICBI,
};

struct CPUState {
    u32 gpr[32];
    f64 fpr[32];
    f64 ps1[32];
    u32 pc;
    u32 lr;
    u32 ctr;
    u32 cr;
    u32 xer;
    u32 fpscr;
    u32 msr;
    u32 srr0;
    u32 srr1;
    u32 dar;
    u32 dsisr;
    u32 ear;
    u32 hid2;
    u64 timebase;
    u32 sr[16];
    u32 gqr[8];
    u32 exception;
    u32 program_exception;
    u32 tlb_last_vps;
    u32 tlb_last_index;
    u32 tlb_invalidate_count;
    u32 external_addr;
    u32 external_value;
    u8 external_rid;
    u8 external_read_count;
    u8 external_write_count;
    u32 reserve_addr;
    bool reserve_valid;
    u32 locked_cache_tag[512];
    bool locked_cache_valid[512];
    PPCExternalRead external_read;
    PPCExternalWrite external_write;
    PPCExternalRead32 external_read32;
    PPCExternalWrite32 external_write32;
    PPCInstructionFallback instruction_fallback;
    PPCHostCall host_call;
    void* external_user_data;

    u8* ram;
    u32 ram_size;
    PPCExternalPointer external_pointer;
    s64 downcount;
    s64 cycle_budget;
    u8* exram;
    u32 exram_size;
    PPCSPRRead spr_read;
    PPCSPRWrite spr_write;
    PPCCacheControl cache_control;
    u8* l1_cache;
    u32 l1_cache_size;
    u32 gather_pipe_count;
    PPCGatherPipeFlush gather_pipe_flush;
    u8 gather_pipe_buf[128];
    u8** fast_page_table;
};

#include <stdio.h>

typedef void (*PPCMemWriteJournal)(u32 offset, u32 size, void* user);
extern PPCMemWriteJournal g_mem_write_journal;
extern void* g_mem_write_journal_user;

struct gxruntime_guest_ram_alias { u64 opaque; };
extern struct gxruntime_guest_ram_alias g_gxruntime_guest_ram;

u64 mem_read64_slow(CPUState* cpu, u32 addr);
u32 mem_read32_slow(CPUState* cpu, u32 addr);
u16 mem_read16_slow(CPUState* cpu, u32 addr);
u8  mem_read8_slow(CPUState* cpu, u32 addr);
void mem_write64_slow(CPUState* cpu, u32 addr, u64 value);
void mem_write32_slow(CPUState* cpu, u32 addr, u32 value);
void mem_write16_slow(CPUState* cpu, u32 addr, u16 value);
void mem_write8_slow(CPUState* cpu, u32 addr, u8 value);

static GXRUNTIME_ALWAYS_INLINE u8* get_ram_ptr(CPUState* cpu, u32 addr, u32 size, u32* out_offset) {
    u32 masked_addr = addr & ~0x40000000u;
    
    // Check MEM2 (EXRAM) first as it is much more common in Wii titles
    if (GXRUNTIME_LIKELY(cpu->exram != NULL && cpu->exram_size >= size)) {
        u32 offset = masked_addr - 0x90000000u;
        if (offset <= cpu->exram_size - size) {
            if (out_offset) *out_offset = (u32)-1;
            return cpu->exram + offset;
        }
    }
    
    // Check MEM1
    if (GXRUNTIME_LIKELY(cpu->ram_size >= size)) {
        u32 offset = masked_addr - 0x80000000u;
        if (offset <= cpu->ram_size - size) {
            if (out_offset) *out_offset = offset;
            return cpu->ram + offset;
        }
    }

    // Check Locked L1 Cache (0xE0000000) directly without masking 0x40000000
    if (GXRUNTIME_UNLIKELY(cpu->l1_cache != NULL && cpu->l1_cache_size >= size &&
                           (addr - 0xE0000000u) <= cpu->l1_cache_size - size)) {
        if (out_offset) *out_offset = (u32)-1;
        return cpu->l1_cache + (addr - 0xE0000000u);
    }
    
    return NULL;
}

static GXRUNTIME_ALWAYS_INLINE void clear_matching_reservation(CPUState* cpu, u32 addr) {
    if (GXRUNTIME_UNLIKELY(cpu->reserve_valid)) {
        u32 reserve_addr = cpu->reserve_addr & ~0x40000000u;
        u32 store_addr = addr & ~0x40000000u;
        if (((reserve_addr ^ store_addr) & ~31u) == 0)
            cpu->reserve_valid = false;
    }
}

static GXRUNTIME_ALWAYS_INLINE u64 mem_read64(CPUState* cpu, u32 addr) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFF8u)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u64 val;
        __asm__("movq (%1, %2, 1), %0"
                : "=r"(val)
                : "r"(page), "r"((u64)off), "m"(g_gxruntime_guest_ram));
        return bswap64(val);
#else
        return read_be64(page + off);
#endif
    }
#endif
    return mem_read64_slow(cpu, addr);
}

static GXRUNTIME_ALWAYS_INLINE void mem_write64(CPUState* cpu, u32 addr, u64 value) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFF8u)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u64 sw = bswap64(value);
        __asm__("movq %1, (%2, %3, 1)"
                : "+m"(g_gxruntime_guest_ram)
                : "r"(sw), "r"(page), "r"((u64)off));
#else
        write_be64(page + off, value);
#endif
        return;
    }
#endif
    mem_write64_slow(cpu, addr, value);
}

static GXRUNTIME_ALWAYS_INLINE u32 mem_read32(CPUState* cpu, u32 addr) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFFCu)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u32 val;
        __asm__("movl (%1, %2, 1), %0"
                : "=r"(val)
                : "r"(page), "r"((u64)off), "m"(g_gxruntime_guest_ram));
        return bswap32(val);
#else
        return read_be32(page + off);
#endif
    }
#endif
    return mem_read32_slow(cpu, addr);
}

static GXRUNTIME_ALWAYS_INLINE void mem_write32(CPUState* cpu, u32 addr, u32 value) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFFCu)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u32 sw = bswap32(value);
        __asm__("movl %1, (%2, %3, 1)"
                : "+m"(g_gxruntime_guest_ram)
                : "r"(sw), "r"(page), "r"((u64)off));
#else
        write_be32(page + off, value);
#endif
        return;
    }
#endif
    mem_write32_slow(cpu, addr, value);
}

static GXRUNTIME_ALWAYS_INLINE u16 mem_read16(CPUState* cpu, u32 addr) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFFEu)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u32 val;
        __asm__("movzwl (%1, %2, 1), %0"
                : "=r"(val)
                : "r"(page), "r"((u64)off), "m"(g_gxruntime_guest_ram));
        return bswap16((u16)val);
#else
        return read_be16(page + off);
#endif
    }
#endif
    return mem_read16_slow(cpu, addr);
}

static GXRUNTIME_ALWAYS_INLINE void mem_write16(CPUState* cpu, u32 addr, u16 value) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    u32 off = addr & 0x1FFFFu;
    if (GXRUNTIME_LIKELY(page != NULL && off <= 0x1FFFEu)) {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u16 sw = bswap16(value);
        __asm__("movw %w1, (%2, %3, 1)"
                : "+m"(g_gxruntime_guest_ram)
                : "r"(sw), "r"(page), "r"((u64)off));
#else
        write_be16(page + off, value);
#endif
        return;
    }
#endif
    mem_write16_slow(cpu, addr, value);
}

static GXRUNTIME_ALWAYS_INLINE u8 mem_read8(CPUState* cpu, u32 addr) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    if (GXRUNTIME_LIKELY(page != NULL)) {
        u32 off = addr & 0x1FFFFu;
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        u32 val;
        __asm__("movzbl (%1, %2, 1), %0"
                : "=r"(val)
                : "r"(page), "r"((u64)off), "m"(g_gxruntime_guest_ram));
        return (u8)val;
#else
        return page[off];
#endif
    }
#endif
    return mem_read8_slow(cpu, addr);
}

static GXRUNTIME_ALWAYS_INLINE void mem_write8(CPUState* cpu, u32 addr, u8 value) {
#ifndef DOLRECOMP_ENABLE_WRITE_JOURNAL
    u8** pt = cpu->fast_page_table;
    u8* page = GXRUNTIME_LIKELY(pt != NULL) ? pt[addr >> 17] : NULL;
    if (GXRUNTIME_LIKELY(page != NULL)) {
        u32 off = addr & 0x1FFFFu;
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        __asm__("movb %b1, (%2, %3, 1)"
                : "+m"(g_gxruntime_guest_ram)
                : "q"(value), "r"(page), "r"((u64)off));
#else
        page[off] = value;
#endif
        return;
    }
#endif
    mem_write8_slow(cpu, addr, value);
}

bool cpu_init(CPUState* cpu);
void cpu_free(CPUState* cpu);
void cpu_reset(CPUState* cpu);

f64 ppc_approx_reciprocal(f64 value);
f64 ppc_approx_rsqrt(f64 value);
bool ppc_fres(CPUState* cpu, f64 value, f64* result);
bool ppc_frsqrte(CPUState* cpu, f64 value, f64* result);
void ppc_ps_res(CPUState* cpu, f64 a, f64 b, f64* result_a, f64* result_b);
void ppc_ps_rsqrte(CPUState* cpu, f64 a, f64 b, f64* result_a, f64* result_b);
bool ppc_fma(CPUState* cpu, f64 a, f64 c, f64 b, bool single,
             bool subtract, bool negative, f64* output);
bool ppc_fctiw(CPUState* cpu, f64 value, bool toward_zero, u64* result);

/* Instruction-shaped FP unit mirroring Dolphin's interpreter bit-exactly
 * (Interpreter_FloatingPoint/Paired + Interpreter_FPUtils NI_* semantics:
 * PPC NaN propagation, Force25Bit frC rounding, single-precision Fill of
 * both PS lanes, FPSCR FPRF/FI/FR/exception updates, VE/ZE write gating).
 * Generated code calls these; the register indices select CPUState lanes. */
void ppc_fadds(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fsubs(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fmuls(CPUState* cpu, u8 d, u8 a, u8 c);
void ppc_fdivs(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fadd(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fsub(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fmul(CPUState* cpu, u8 d, u8 a, u8 c);
void ppc_fdiv(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_fmadd_op(CPUState* cpu, u8 d, u8 a, u8 c, u8 b,
                  bool single, bool subtract, bool negative);
void ppc_frsp(CPUState* cpu, u8 d, u8 b);
void ppc_fres_op(CPUState* cpu, u8 d, u8 b);
void ppc_frsqrte_op(CPUState* cpu, u8 d, u8 b);
void ppc_fctiw_op(CPUState* cpu, u8 d, u8 b, bool toward_zero);
void ppc_fcmp(CPUState* cpu, u8 crfd, f64 a, f64 b, bool ordered);
void ppc_ps_add_op(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_ps_sub_op(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_ps_mul_op(CPUState* cpu, u8 d, u8 a, u8 c);
void ppc_ps_div_op(CPUState* cpu, u8 d, u8 a, u8 b);
void ppc_ps_madd_op(CPUState* cpu, u8 d, u8 a, u8 c, u8 b,
                    bool subtract, bool negative);
void ppc_ps_madds0(CPUState* cpu, u8 d, u8 a, u8 c, u8 b);
void ppc_ps_madds1(CPUState* cpu, u8 d, u8 a, u8 c, u8 b);
void ppc_ps_sum0(CPUState* cpu, u8 d, u8 a, u8 c, u8 b);
void ppc_ps_sum1(CPUState* cpu, u8 d, u8 a, u8 c, u8 b);
void ppc_ps_muls0(CPUState* cpu, u8 d, u8 a, u8 c);
void ppc_ps_muls1(CPUState* cpu, u8 d, u8 a, u8 c);
void ppc_ps_res_op(CPUState* cpu, u8 d, u8 b);
void ppc_ps_rsqrte_op(CPUState* cpu, u8 d, u8 b);
/* FP loads/stores with Dolphin's alignment exception + lfs/stfs ConvertTo*
 * bit repack. Return false when an exception was taken (callers skip the
 * update-form RA write-back). */
bool ppc_lfs_op(CPUState* cpu, u8 d, u32 ea, u32 cia);
bool ppc_lfd_op(CPUState* cpu, u8 d, u32 ea, u32 cia);
bool ppc_stfs_op(CPUState* cpu, u8 s, u32 ea, u32 cia);
bool ppc_stfd_op(CPUState* cpu, u8 s, u32 ea, u32 cia);
bool ppc_lwarx_op(CPUState* cpu, u8 d, u32 ea, u32 cia);
void ppc_stwcx_op(CPUState* cpu, u8 s, u32 ea, u32 cia);
/* stswi/stswx store-string: mirrors Dolphin's Helper_StoreString word-based
 * read-modify-write of the head/tail partial words. n = byte count, r =
 * first source GPR (wraps). */
void ppc_stsw(CPUState* cpu, u32 ea, u32 n, u8 r, u32 cia);
/* FPSCR control write (mtfsf/mtfsb/mtfsfi/mcrfs): recompute VX/FEX and re-arm
 * the host FPU rounding/flush mode from RN/NI (Dolphin FPSCRUpdated chain). */
void ppc_fpscr_control_updated(CPUState* cpu);
void ppc_mtfsb0_op(CPUState* cpu, u8 bit);
void ppc_mtfsb1_op(CPUState* cpu, u8 bit);
u32 ppc_mfspr(CPUState* cpu, u16 spr, u32 cia);
void ppc_mtspr(CPUState* cpu, u16 spr, u32 value, u32 cia);
void ppc_lswx(CPUState* cpu, u8 rD, u8 rA, u8 rB, u32 cia);
void ppc_cache_control(CPUState* cpu, u8 operation, u32 ea, u32 cia);

bool ppc_add_overflowed(u32 a, u32 b, u32 result);
bool ppc_trap_condition(u8 to, u32 a, u32 b);
void ppc_set_xer_ov(CPUState* cpu, bool ov);
void ppc_take_exception(CPUState* cpu, u32 exception, u32 vector, u32 srr0, u32 srr1_info);
void ppc_program_exception(CPUState* cpu, u32 cause, u32 cia);

/* Gekko lazy FP: generated FPU instructions call this first. Returns true
 * when MSR[FP] is set; otherwise raises the FP-unavailable exception (srr0 =
 * cia so the instruction retries after the OS restores the FP context) and
 * returns false. ppc_lazy_fp_set_enabled(false) restores the historical
 * execute-regardless behavior for hosts that eagerly restore FP state
 * themselves (StrikersRecomp standalone; see recomp-codegen.md Lazy FPU). */
bool ppc_fp_available(CPUState* cpu, u32 cia);
void ppc_lazy_fp_set_enabled(bool enabled);

/* Same contract, inlined. The emitter puts this in front of every FPU
 * instruction, so on a float-heavy title it is one of the hottest things in the
 * module: a `sample` of a Mario Kart race showed the out-of-line call at ~7% of
 * self time inside StaticRecompCore::Run, second only to the hottest guest loop.
 * Nearly every call takes the fast path -- a running game has MSR[FP] set -- so
 * the work was the call itself, not the test. Only the raise stays out of line.
 *
 * ppc_fp_available() is deliberately kept as a real symbol: the LLVM backend
 * emits calls to it by name (llvm_runtime_lowering.cpp), so it cannot become
 * header-only. */
extern bool g_ppc_lazy_fp_enabled;
bool ppc_fp_raise_unavailable(CPUState* cpu, u32 cia);

static GXRUNTIME_ALWAYS_INLINE bool ppc_fp_available_inline(CPUState* cpu, u32 cia) {
    if (GXRUNTIME_LIKELY((cpu->msr & PPC_MSR_FP) != 0u || !g_ppc_lazy_fp_enabled))
        return true;
    return ppc_fp_raise_unavailable(cpu, cia);
}
void ppc_fallback_instruction(CPUState* cpu, u32 raw, u32 cia);
bool ppc_host_call(CPUState* cpu, u32 address);
void ppc_system_call_exception(CPUState* cpu, u32 cia);
void ppc_dsi_exception(CPUState* cpu, u32 ea, u32 cia, u32 dsisr);
void ppc_alignment_exception(CPUState* cpu, u32 ea, u32 cia);
u32 ppc_mftb(CPUState* cpu, u16 tbr, u32 cia);
void ppc_rfi(CPUState* cpu, u32 cia);
void ppc_dcbz_l(CPUState* cpu, u32 ea, u32 cia);
bool ppc_psq_load(CPUState* cpu, u8 frD, u32 ea, bool w, u8 gqr, bool indexed, u32 cia);
bool ppc_psq_store(CPUState* cpu, u8 frS, u32 ea, bool w, u8 gqr, bool indexed, u32 cia);

static GXRUNTIME_ALWAYS_INLINE bool ppc_psq_load_inline(CPUState* cpu, u8 frD, u32 ea, bool w,
                                                        u8 gqr_index, bool indexed, u32 cia) {
    if (GXRUNTIME_UNLIKELY(!indexed && (cpu->hid2 & PPC_HID2_LSQE) == 0u)) {
        ppc_program_exception(cpu, PPC_PROGRAM_ILLEGAL, cia);
        return false;
    }
    const u32 gqr = cpu->gqr[gqr_index & 7u];
    if (GXRUNTIME_LIKELY(((gqr >> 16) & 7u) == 0u)) {
        if (w) {
            cpu->fpr[frD] = (f64)f32_value(mem_read32(cpu, ea));
            cpu->ps1[frD] = 1.0;
        } else {
            u64 pair = mem_read64(cpu, ea);
            cpu->fpr[frD] = (f64)f32_value((u32)(pair >> 32));
            cpu->ps1[frD] = (f64)f32_value((u32)pair);
        }
        return true;
    }
    return ppc_psq_load(cpu, frD, ea, w, gqr_index, indexed, cia);
}

static GXRUNTIME_ALWAYS_INLINE bool ppc_psq_store_inline(CPUState* cpu, u8 frS, u32 ea, bool w,
                                                         u8 gqr_index, bool indexed, u32 cia) {
    if (GXRUNTIME_UNLIKELY(!indexed && (cpu->hid2 & PPC_HID2_LSQE) == 0u)) {
        ppc_program_exception(cpu, PPC_PROGRAM_ILLEGAL, cia);
        return false;
    }
    const u32 gqr = cpu->gqr[gqr_index & 7u];
    if (GXRUNTIME_LIKELY((gqr & 7u) == 0u)) {
        u32 s0 = convert_to_single_ftz(f64_bits(cpu->fpr[frS]));
        if (w) {
            mem_write32(cpu, ea, s0);
        } else {
            u32 s1 = convert_to_single_ftz(f64_bits(cpu->ps1[frS]));
            mem_write64(cpu, ea, ((u64)s0 << 32) | (u64)s1);
        }
        return true;
    }
    return ppc_psq_store(cpu, frS, ea, w, gqr_index, indexed, cia);
}
u32 ppc_eciwx(CPUState* cpu, u32 ea, u32 cia);
void ppc_ecowx(CPUState* cpu, u32 ea, u32 value, u32 cia);
void ppc_tlbie(CPUState* cpu, u32 ea, u32 cia);
void ppc_fpscr_updated(CPUState* cpu);
void ppc_memory_fence(void);

#ifndef DOLRECOMP_EXACT_FP
/* --- Inlined SSE2 hardware fast-paths for FPU & Paired-Singles ---
 * cpu_interpreter_float.c defines DOLRECOMP_EXACT_FP=1 so it keeps exporting
 * the exact IEEE/FPSCR out-of-line implementations while generated C chunks
 * inline every arithmetic and paired-single operation into XMM registers. */
static GXRUNTIME_ALWAYS_INLINE void ppc_fadds_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r = (f32)(cpu->fpr[a] + cpu->fpr[b]);
    cpu->fpr[d] = cpu->ps1[d] = (f64)r;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fsubs_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r = (f32)(cpu->fpr[a] - cpu->fpr[b]);
    cpu->fpr[d] = cpu->ps1[d] = (f64)r;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fmuls_fast(CPUState* cpu, u8 d, u8 a, u8 c) {
    f32 r = (f32)(cpu->fpr[a] * (f64)(f32)cpu->fpr[c]);
    cpu->fpr[d] = cpu->ps1[d] = (f64)r;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fdivs_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r = (f32)(cpu->fpr[a] / cpu->fpr[b]);
    cpu->fpr[d] = cpu->ps1[d] = (f64)r;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fadd_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    cpu->fpr[d] = cpu->fpr[a] + cpu->fpr[b];
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fsub_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    cpu->fpr[d] = cpu->fpr[a] - cpu->fpr[b];
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fmul_fast(CPUState* cpu, u8 d, u8 a, u8 c) {
    cpu->fpr[d] = cpu->fpr[a] * cpu->fpr[c];
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fdiv_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    cpu->fpr[d] = cpu->fpr[a] / cpu->fpr[b];
}

static GXRUNTIME_ALWAYS_INLINE void ppc_frsp_fast(CPUState* cpu, u8 d, u8 b) {
    f32 r = (f32)cpu->fpr[b];
    cpu->fpr[d] = cpu->ps1[d] = (f64)r;
}

static GXRUNTIME_ALWAYS_INLINE bool ppc_fma_fast(CPUState* cpu, f64 a, f64 c, f64 b, bool single,
                                                 bool subtract, bool negative, f64* output) {
    (void)cpu;
    f64 addend = subtract ? -b : b;
    if (single) {
        f32 res32 = (f32)(a * (f64)(f32)c + addend);
        if (negative && !isnan(res32))
            res32 = -res32;
        *output = (f64)res32;
    } else {
        f64 res64 = a * c + addend;
        if (negative && !isnan(res64))
            res64 = -res64;
        *output = res64;
    }
    return true;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fmadd_op_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b,
                                                      bool single, bool subtract, bool negative) {
    f64 out;
    ppc_fma_fast(cpu, cpu->fpr[a], cpu->fpr[c], cpu->fpr[b], single, subtract, negative, &out);
    cpu->fpr[d] = out;
    if (single)
        cpu->ps1[d] = out;
}

static GXRUNTIME_ALWAYS_INLINE bool ppc_fres_fast(CPUState* cpu, f64 value, f64* result) {
    if (GXRUNTIME_LIKELY(value != 0.0 && !isnan(value))) {
        *result = (f64)(1.0f / (f32)value);
        return true;
    }
    return ppc_fres(cpu, value, result);
}

static GXRUNTIME_ALWAYS_INLINE bool ppc_frsqrte_fast(CPUState* cpu, f64 value, f64* result) {
    if (GXRUNTIME_LIKELY(value > 0.0)) {
        *result = 1.0 / sqrt(value);
        return true;
    }
    return ppc_frsqrte(cpu, value, result);
}

static GXRUNTIME_ALWAYS_INLINE void ppc_fcmp_fast(CPUState* cpu, u8 crfd, f64 a, f64 b, bool ordered) {
    if (GXRUNTIME_UNLIKELY(isnan(a) || isnan(b))) {
        ppc_fcmp(cpu, crfd, a, b, ordered);
        return;
    }
    u32 compare = (a < b) ? 0x8u : ((a > b) ? 0x4u : 0x2u);
    cpu->fpscr = (cpu->fpscr & ~(0xFu << 12)) | (compare << 12);
    u32 shift = 4u * (7u - crfd);
    cpu->cr = (cpu->cr & ~(0xFu << shift)) | (compare << shift);
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_add_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r0 = (f32)(cpu->fpr[a] + cpu->fpr[b]);
    f32 r1 = (f32)(cpu->ps1[a] + cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_sub_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r0 = (f32)(cpu->fpr[a] - cpu->fpr[b]);
    f32 r1 = (f32)(cpu->ps1[a] - cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_mul_fast(CPUState* cpu, u8 d, u8 a, u8 c) {
    f64 c0 = (f64)(f32)cpu->fpr[c];
    f64 c1 = (f64)(f32)cpu->ps1[c];
    f32 r0 = (f32)(cpu->fpr[a] * c0);
    f32 r1 = (f32)(cpu->ps1[a] * c1);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_div_fast(CPUState* cpu, u8 d, u8 a, u8 b) {
    f32 r0 = (f32)(cpu->fpr[a] / cpu->fpr[b]);
    f32 r1 = (f32)(cpu->ps1[a] / cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_madd_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b,
                                                     bool subtract, bool negative) {
    f64 b0 = subtract ? -cpu->fpr[b] : cpu->fpr[b];
    f64 b1 = subtract ? -cpu->ps1[b] : cpu->ps1[b];
    f32 r0 = (f32)(cpu->fpr[a] * (f64)(f32)cpu->fpr[c] + b0);
    f32 r1 = (f32)(cpu->ps1[a] * (f64)(f32)cpu->ps1[c] + b1);
    if (negative) {
        if (!isnan(r0))
            r0 = -r0;
        if (!isnan(r1))
            r1 = -r1;
    }
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_madds0_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f64 c0 = (f64)(f32)cpu->fpr[c];
    f32 r0 = (f32)(cpu->fpr[a] * c0 + cpu->fpr[b]);
    f32 r1 = (f32)(cpu->ps1[a] * c0 + cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_madds1_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f64 c1 = (f64)(f32)cpu->ps1[c];
    f32 r0 = (f32)(cpu->fpr[a] * c1 + cpu->fpr[b]);
    f32 r1 = (f32)(cpu->ps1[a] * c1 + cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_sum0_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f32 r0 = (f32)(cpu->fpr[a] + cpu->ps1[b]);
    f32 r1 = (f32)cpu->ps1[c];
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_sum1_fast(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f32 r0 = (f32)cpu->fpr[c];
    f32 r1 = (f32)(cpu->fpr[a] + cpu->ps1[b]);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_muls0_fast(CPUState* cpu, u8 d, u8 a, u8 c) {
    f64 c0 = (f64)(f32)cpu->fpr[c];
    f32 r0 = (f32)(cpu->fpr[a] * c0);
    f32 r1 = (f32)(cpu->ps1[a] * c0);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_muls1_fast(CPUState* cpu, u8 d, u8 a, u8 c) {
    f64 c1 = (f64)(f32)cpu->ps1[c];
    f32 r0 = (f32)(cpu->fpr[a] * c1);
    f32 r1 = (f32)(cpu->ps1[a] * c1);
    cpu->fpr[d] = (f64)r0;
    cpu->ps1[d] = (f64)r1;
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_res_fast(CPUState* cpu, u8 d, u8 b) {
    f64 a0 = cpu->fpr[b];
    f64 a1 = cpu->ps1[b];
    if (GXRUNTIME_LIKELY(a0 != 0.0 && a1 != 0.0 && !isnan(a0) && !isnan(a1))) {
        cpu->fpr[d] = (f64)(1.0f / (f32)a0);
        cpu->ps1[d] = (f64)(1.0f / (f32)a1);
    } else {
        ppc_ps_res_op(cpu, d, b);
    }
}

static GXRUNTIME_ALWAYS_INLINE void ppc_ps_rsqrte_fast(CPUState* cpu, u8 d, u8 b) {
    f64 a0 = cpu->fpr[b];
    f64 a1 = cpu->ps1[b];
    if (GXRUNTIME_LIKELY(a0 > 0.0 && a1 > 0.0)) {
        cpu->fpr[d] = (f64)(f32)(1.0 / sqrt(a0));
        cpu->ps1[d] = (f64)(f32)(1.0 / sqrt(a1));
    } else {
        ppc_ps_rsqrte_op(cpu, d, b);
    }
}

#define ppc_fadds ppc_fadds_fast
#define ppc_fsubs ppc_fsubs_fast
#define ppc_fmuls ppc_fmuls_fast
#define ppc_fdivs ppc_fdivs_fast
#define ppc_fadd ppc_fadd_fast
#define ppc_fsub ppc_fsub_fast
#define ppc_fmul ppc_fmul_fast
#define ppc_fdiv ppc_fdiv_fast
#define ppc_frsp ppc_frsp_fast
#define ppc_fma ppc_fma_fast
#define ppc_fmadd_op ppc_fmadd_op_fast
#define ppc_fres ppc_fres_fast
#define ppc_frsqrte ppc_frsqrte_fast
#define ppc_fcmp ppc_fcmp_fast
#define ppc_ps_add_op ppc_ps_add_fast
#define ppc_ps_sub_op ppc_ps_sub_fast
#define ppc_ps_mul_op ppc_ps_mul_fast
#define ppc_ps_div_op ppc_ps_div_fast
#define ppc_ps_madd_op ppc_ps_madd_fast
#define ppc_ps_madds0 ppc_ps_madds0_fast
#define ppc_ps_madds1 ppc_ps_madds1_fast
#define ppc_ps_sum0 ppc_ps_sum0_fast
#define ppc_ps_sum1 ppc_ps_sum1_fast
#define ppc_ps_muls0 ppc_ps_muls0_fast
#define ppc_ps_muls1 ppc_ps_muls1_fast
#define ppc_ps_res_op ppc_ps_res_fast
#define ppc_ps_rsqrte_op ppc_ps_rsqrte_fast

#if (defined(__GNUC__) || defined(__clang__)) && !defined(DOLRECOMP_IN_GXRUNTIME)
static GXRUNTIME_ALWAYS_INLINE void ppc_fallback_instruction_fast(CPUState* cpu, u32 raw, u32 cia) {
    if (__builtin_constant_p(raw) && (raw >> 26) == 31u) {
        const u32 xo = (raw >> 1) & 0x3FFu;
        if (xo == 54u || xo == 86u)
            return;
        if (xo == 470u) {
            if (GXRUNTIME_UNLIKELY((cpu->msr & 0x4000u) != 0u))
                ppc_program_exception(cpu, PPC_PROGRAM_PRIV, cia);
            return;
        }
    }
    ppc_fallback_instruction(cpu, raw, cia);
}
#define ppc_fallback_instruction ppc_fallback_instruction_fast
#endif
#endif /* DOLRECOMP_EXACT_FP */

#undef GXRUNTIME_ALWAYS_INLINE
#undef GXRUNTIME_LIKELY
#undef GXRUNTIME_UNLIKELY

#ifdef __cplusplus
}
#endif

#endif /* DOLRECOMP_CPU_H */
