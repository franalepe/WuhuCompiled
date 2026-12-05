// RecompCore per-game native module export glue (game id set at build time).
//
// Wraps the DolRecomp-generated constant-time chunk dispatcher behind the
// StaticRecomp module ABI. All environment access goes through the CPUState
// hook pointers the chassis installs; this dylib has no host dependencies.

#include "generated.h"

#include "StaticRecompABI.h"
#include <string.h>

#if defined(DOLRECOMP_MODULE_HAVE_X86_64_V3) && defined(_MSC_VER)
#include <intrin.h>
#elif defined(DOLRECOMP_MODULE_HAVE_X86_64_V3) && defined(__x86_64__) && \
    (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>
#endif

#if defined(DOLRECOMP_MODULE_HAVE_X86_64_V3)
static int host_has_x86_64_v3(void)
{
#if defined(_M_X64) && defined(_MSC_VER)
    int leaf[4];
    __cpuid(leaf, 1);
    const unsigned int leaf1_ecx = (unsigned int)leaf[2];
    const unsigned int leaf1_required = (1u << 12) | (1u << 22) | (1u << 27) |
        (1u << 28) | (1u << 29);
    if ((leaf1_ecx & leaf1_required) != leaf1_required ||
        (_xgetbv(0) & 6u) != 6u)
        return 0;
    __cpuidex(leaf, 7, 0);
    if (((unsigned int)leaf[1] & ((1u << 3) | (1u << 5) | (1u << 8))) !=
        ((1u << 3) | (1u << 5) | (1u << 8)))
        return 0;
    __cpuid(leaf, (int)0x80000001u);
    return ((unsigned int)leaf[2] & (1u << 5)) != 0;
#elif defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    static int supported = -1;
    if (supported < 0)
    {
        unsigned int eax, ebx, ecx, edx;
        supported = __get_cpuid(1, &eax, &ebx, &ecx, &edx) != 0;
        const unsigned int leaf1_required = (1u << 12) | (1u << 22) | (1u << 27) |
            (1u << 28) | (1u << 29);
        supported = supported && (ecx & leaf1_required) == leaf1_required;
        if (supported)
        {
            unsigned int xcr0_low;
            unsigned int xcr0_high;
            __asm__ volatile("xgetbv" : "=a"(xcr0_low), "=d"(xcr0_high) : "c"(0));
            supported = (xcr0_low & 6u) == 6u;
        }
        supported = supported && __get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) != 0 &&
            (ebx & ((1u << 3) | (1u << 5) | (1u << 8))) ==
                ((1u << 3) | (1u << 5) | (1u << 8));
        supported = supported && __get_cpuid(0x80000001u, &eax, &ebx, &ecx, &edx) != 0 &&
            (ecx & (1u << 5)) != 0;
    }
    return supported;
#else
    return 0;
#endif
}
#endif

static int selected_dispatch(CPUState* ctx, u32 address)
{
#if defined(DOLRECOMP_MODULE_HAVE_X86_64_V3)
    if (host_has_x86_64_v3())
        return dolrecomp_call__x86_64_v3(ctx, address);
#endif
    return dolrecomp_call(ctx, address);
}

void dolrecomp_indirect_dispatch(CPUState* ctx, u32 address)
{
    (void)selected_dispatch(ctx, address);
}

static int chassis_dispatch(CPUState* ctx, u32 address)
{
    const s64 budget = ctx->cycle_budget;
    if (budget <= 0 || ctx->host_call != NULL)
        return selected_dispatch(ctx, address);

    const int is_rzte = (MODULE_GAME_ID[0] == 'R' && MODULE_GAME_ID[1] == 'Z' &&
                         MODULE_GAME_ID[2] == 'T' && MODULE_GAME_ID[3] == 'E');
    const int is_sp2 = (MODULE_GAME_ID[0] == 'S' && MODULE_GAME_ID[1] == 'P' &&
                        MODULE_GAME_ID[2] == '2');
    u32 pc = address;
    int executed = 0;
    s64 total_cycles = 0;

    for (;;)
    {
        if (pc < ctx->ram_size)
            pc |= 0x80000000u;
        else if (pc >= 0xC0000000u && pc < 0xC0000000u + ctx->ram_size)
            pc -= 0x40000000u;
        else if (pc >= 0xD0000000u && pc < 0xD0000000u + ctx->exram_size)
            pc -= 0x40000000u;

        if (executed && is_rzte && pc == 0x8005AD30u)
            break;
        if (executed && is_sp2 &&
            (pc == 0x8004B000u || pc == 0x8004B040u ||
             pc == 0x8004AB70u || pc == 0x80047160u))
            break;

        ctx->pc = pc;
        ctx->downcount = 0;
        ctx->cycle_budget = total_cycles + 1;

        /* RZTE01 (Wii Sports Resort): inline hot OS kernel helpers directly inside
         * chassis_dispatch to eliminate 0x00000C00 syscall interpreter round-trips,
         * O(N) cache-flush loops, and chunk_0001/0018/0019 XMM spills + binary switches. */
        if (is_rzte)
        {
            if (pc >= 0x800077ECu && pc <= 0x80007918u && (pc & 3u) == 0u)
            {
                const u32 r11 = ctx->gpr[11];
                if (pc >= 0x800078D0u)
                {
                    const u32 k = (pc - 0x800078D0u) >> 2;
                    for (u32 r = 14u + k; r <= 31u; ++r)
                        ctx->gpr[r] = mem_read32(ctx, r11 + (u32)((s32)(r - 32u) * 4));
                    total_cycles += (s64)(19u - k);
                    pc = ctx->lr & ~3u;
                    executed = 1;
                }
                else if (pc >= 0x80007884u)
                {
                    const u32 k = (pc - 0x80007884u) >> 2;
                    for (u32 r = 14u + k; r <= 31u; ++r)
                        mem_write32(ctx, r11 + (u32)((s32)(r - 32u) * 4), ctx->gpr[r]);
                    total_cycles += (s64)(19u - k);
                    pc = ctx->lr & ~3u;
                    executed = 1;
                }
                else if (pc >= 0x80007838u)
                {
                    const u32 k = (pc - 0x80007838u) >> 2;
                    if (k < 18u && !ppc_fp_available_inline(ctx, pc))
                    {
                        pc = ctx->pc;
                        executed = 1;
                        break;
                    }
                    for (u32 r = 14u + k; r <= 31u; ++r)
                        ctx->fpr[r] = dolrecomp_f64_from_bits(
                            mem_read64(ctx, r11 + (u32)((s32)(r - 32u) * 8)));
                    total_cycles += (s64)(19u - k);
                    pc = ctx->lr & ~3u;
                    executed = 1;
                }
                else
                {
                    const u32 k = (pc - 0x800077ECu) >> 2;
                    if (k < 18u && !ppc_fp_available_inline(ctx, pc))
                    {
                        pc = ctx->pc;
                        executed = 1;
                        break;
                    }
                    for (u32 r = 14u + k; r <= 31u; ++r)
                        mem_write64(ctx, r11 + (u32)((s32)(r - 32u) * 8),
                                    dolrecomp_f64_to_bits(ctx->fpr[r]));
                    total_cycles += (s64)(19u - k);
                    pc = ctx->lr & ~3u;
                    executed = 1;
                }
                if (ctx->exception || ctx->cycle_budget <= 0 || total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x80051920u) /* OSDisableInterrupts */
            {
                const u32 old_msr = ctx->msr;
                ctx->gpr[4] = old_msr & 0xFFFF7FFFu;
                ctx->msr = ctx->gpr[4];
                ctx->gpr[3] = (old_msr >> 15) & 1u;
                total_cycles += 5;
                pc = ctx->lr & ~3u;
                executed = 1;
                if (total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x80051940u) /* OSEnableInterrupts */
            {
                const u32 old_msr = ctx->msr;
                ctx->gpr[4] = old_msr | 0x8000u;
                ctx->msr = ctx->gpr[4];
                ctx->gpr[3] = (old_msr >> 15) & 1u;
                total_cycles += 5;
                pc = ctx->lr & ~3u;
                executed = 1;
                if (total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x80051960u) /* OSRestoreInterrupts */
            {
                const s32 enable = (s32)ctx->gpr[3];
                u32 cr0 = (enable < 0) ? 0x8u : ((enable > 0) ? 0x4u : 0x2u);
                cr0 |= (ctx->xer >> 31) & 1u;
                ctx->cr = (ctx->cr & 0x0FFFFFFFu) | (cr0 << 28);
                const u32 old_msr = ctx->msr;
                ctx->gpr[4] = old_msr;
                ctx->gpr[5] = (enable == 0) ? (old_msr & 0xFFFF7FFFu) : (old_msr | 0x8000u);
                ctx->msr = ctx->gpr[5];
                ctx->gpr[3] = (old_msr >> 15) & 1u;
                total_cycles += 7;
                pc = ctx->lr & ~3u;
                executed = 1;
                if (total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x8004C9E0u || pc == 0x8004CA10u ||
                pc == 0x8004CA40u || pc == 0x8004CA70u)
            {
                const int has_sc = (pc == 0x8004C9E0u || pc == 0x8004CA10u);
                const int sc_is_noop =
                    (!has_sc) ||
                    (ctx->ram != NULL && ctx->ram_size >= 0x1000u &&
                     read_be32(ctx->ram + 0x0C00u) == 0x7D30FAA6u);
                if (sc_is_noop)
                {
                    const u32 len = ctx->gpr[4];
                    u32 cr0 = (len == 0u) ? 0x2u : 0x4u;
                    cr0 |= (ctx->xer >> 31) & 1u;
                    ctx->cr = (ctx->cr & 0x0FFFFFFFu) | (cr0 << 28);
                    if (len == 0u)
                    {
                        total_cycles += 2;
                    }
                    else
                    {
                        const u32 r5 = ctx->gpr[3] & 31u;
                        const u32 count = ((len + r5 + 31u) >> 5) & 0x07FFFFFFu;
                        ctx->gpr[5] = r5;
                        ctx->gpr[4] = count;
                        ctx->gpr[3] += count * 32u;
                        ctx->ctr = 0u;
                        total_cycles += 9 + (s64)count * 3 + (has_sc ? 12 : 0);
                    }
                    pc = ctx->lr & ~3u;
                    executed = 1;
                    if (total_cycles >= budget)
                        break;
                    continue;
                }
            }
            if (pc == 0x8006BE40u && ctx->ram != NULL && ctx->ram_size >= 0x1000u &&
                read_be32(ctx->ram + 0x0C00u) == 0x7D30FAA6u) /* __OSSystemCall */
            {
                total_cycles += 12;
                pc = ctx->lr & ~3u;
                executed = 1;
                if (total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x801372D0u && (ctx->msr & 0x2000u) != 0u &&
                (ctx->hid2 & PPC_HID2_LSQE) != 0u &&
                ((ctx->gqr[0] >> 16) & 7u) == 0u && (ctx->gqr[0] & 7u) == 0u) /* PSVECAdd */
            {
                const u32 dst = ctx->gpr[3];
                const u32 a = ctx->gpr[4];
                const u32 b = ctx->gpr[5];
                u32 uax = mem_read32(ctx, a), uay = mem_read32(ctx, a + 4u), uaz = mem_read32(ctx, a + 8u);
                u32 ubx = mem_read32(ctx, b), uby = mem_read32(ctx, b + 4u), ubz = mem_read32(ctx, b + 8u);
                float ax, ay, az, bx, by, bz;
                memcpy(&ax, &uax, 4); memcpy(&ay, &uay, 4); memcpy(&az, &uaz, 4);
                memcpy(&bx, &ubx, 4); memcpy(&by, &uby, 4); memcpy(&bz, &ubz, 4);
                const float rx = ax + bx, ry = ay + by, rz = az + bz;
                u32 urx, ury, urz;
                memcpy(&urx, &rx, 4); memcpy(&ury, &ry, 4); memcpy(&urz, &rz, 4);
                mem_write32(ctx, dst, urx);
                mem_write32(ctx, dst + 4u, ury);
                mem_write32(ctx, dst + 8u, urz);
                ctx->fpr[0] = (f64)rz; ctx->ps1[0] = 2.0;
                ctx->fpr[1] = (f64)bz; ctx->ps1[1] = 1.0;
                ctx->fpr[2] = (f64)az; ctx->ps1[2] = 1.0;
                total_cycles += 9;
                pc = ctx->lr & ~3u;
                executed = 1;
                if (total_cycles >= budget)
                    break;
                continue;
            }
            if (pc == 0x80004000u && ctx->gpr[5] > 0u) /* memcpy / memmove */
            {
                const u32 dst = ctx->gpr[3];
                const u32 src = ctx->gpr[4];
                const u32 len = ctx->gpr[5];
                u8* dp = NULL;
                u8* sp = NULL;
                if (ctx->ram && dst >= 0x80000000u && dst - 0x80000000u <= ctx->ram_size &&
                    len <= ctx->ram_size - (dst - 0x80000000u))
                    dp = ctx->ram + (dst - 0x80000000u);
                else if (ctx->exram && dst >= 0x90000000u && dst - 0x90000000u <= ctx->exram_size &&
                         len <= ctx->exram_size - (dst - 0x90000000u))
                    dp = ctx->exram + (dst - 0x90000000u);
                if (ctx->ram && src >= 0x80000000u && src - 0x80000000u <= ctx->ram_size &&
                    len <= ctx->ram_size - (src - 0x80000000u))
                    sp = ctx->ram + (src - 0x80000000u);
                else if (ctx->exram && src >= 0x90000000u && src - 0x90000000u <= ctx->exram_size &&
                         len <= ctx->exram_size - (src - 0x90000000u))
                    sp = ctx->exram + (src - 0x90000000u);
                if (dp != NULL && sp != NULL)
                {
                    if (dp != sp)
                        memmove(dp, sp, len);
                    ctx->reserve_valid = false;
                    total_cycles += (s64)(10u + (len >> 2));
                    pc = ctx->lr & ~3u;
                    executed = 1;
                    if (total_cycles >= budget)
                        break;
                    continue;
                }
            }
        }

        if (dolrecomp_dispatch_replacement(ctx, pc))
        {
            executed = 1;
        }
        else
        {
            DolRecompFunction fn = dolrecomp_find_original(pc);
            if (!fn)
                break;
            fn(ctx);
            executed = 1;
        }

        const s64 step_cycles = -ctx->downcount;
        total_cycles += (step_cycles > 0) ? step_cycles : 1;
        pc = ctx->pc;
        if (ctx->exception || ctx->cycle_budget <= 0 || total_cycles >= budget)
            break;
    }

    ctx->downcount = -total_cycles;
    ctx->pc = pc;
    return executed;
}

static void chassis_on_state_loaded(CPUState* ctx)
{
    // Re-arm host FP rounding/flush state from the freshly loaded guest FPSCR.
    ppc_fpscr_updated(ctx);
}

#include "module_tables.inc"

static const StaticRecompModuleDesc s_desc = {
    STATICRECOMP_ABI_VERSION,
    GXRUNTIME_CPU_ABI_VERSION,
    (u32)sizeof(CPUState),
    MODULE_GAME_ID,
    DOLRECOMP_ENTRY_POINT,
    chassis_dispatch,
    chassis_on_state_loaded,
    s_code_ranges,
    MODULE_CODE_RANGE_COUNT,
    s_smc_ranges,
    MODULE_SMC_RANGE_COUNT,
    s_chunk_ranges,
    MODULE_CHUNK_RANGE_COUNT,
    s_chunk_hashes,
};

#if defined(_WIN32)
#define RECOMP_MODULE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define RECOMP_MODULE_EXPORT __attribute__((visibility("default")))
#else
#define RECOMP_MODULE_EXPORT
#endif

RECOMP_MODULE_EXPORT const StaticRecompModuleDesc* staticrecomp_get_module(void)
{
    return &s_desc;
}
