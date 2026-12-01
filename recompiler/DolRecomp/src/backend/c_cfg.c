// SPDX-License-Identifier: GPL-3.0-or-later

#include "backend/c_cfg.h"

#include <stdlib.h>
#include <string.h>

static const u32* g_global_targets = NULL;
static u32 g_global_target_count = 0;

void c_cfg_set_global_targets(const u32* targets, u32 count) {
    g_global_targets = (targets && count) ? targets : NULL;
    g_global_target_count = (targets && count) ? count : 0;
}

static bool has_global_target(u32 addr) {
    if (!g_global_targets || !g_global_target_count)
        return false;
    u32 lo = 0, hi = g_global_target_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2u;
        u32 val = g_global_targets[mid];
        if (val < addr)
            lo = mid + 1u;
        else if (val > addr)
            hi = mid;
        else
            return true;
    }
    return false;
}

static bool instruction_uses_fallback(const PPCInst* inst) {
    switch (inst->op) {
    case PPC_OP_ICBI:
    case PPC_OP_UNKNOWN:
        return true;
    case PPC_OP_MFSPR:
        switch (inst->spr) {
        case 1:
        case 8:
        case 9:
        case 26:
        case 27:
        case 268:
        case 269:
        case 282:
        case 912:
        case 913:
        case 914:
        case 915:
        case 916:
        case 917:
        case 918:
        case 919:
        case 920:
            return false;
        default:
            return true;
        }
    case PPC_OP_MTSPR:
        switch (inst->spr) {
        case 1:
        case 8:
        case 9:
        case 26:
        case 27:
        case 282:
        case 912:
        case 913:
        case 914:
        case 915:
        case 916:
        case 917:
        case 918:
        case 919:
        case 920:
            return false;
        default:
            return true;
        }
    default:
        return false;
    }
}

static bool instruction_ends_block(const PPCInst* inst) {
    switch (inst->op) {
    case PPC_OP_B:
    case PPC_OP_BC:
    case PPC_OP_BCLR:
    case PPC_OP_BCCTR:
    case PPC_OP_SC:
    case PPC_OP_RFI:
    case PPC_OP_MTMSR:
        return true;
    default:
        return instruction_uses_fallback(inst);
    }
}

static u32 instruction_cycles(const PPCInst* inst) {
    if (inst->embedded_data || instruction_uses_fallback(inst))
        return 0;

    switch (inst->op) {
    case PPC_OP_MULLI:
        return 3;
    case PPC_OP_SC:
    case PPC_OP_RFI:
    case PPC_OP_TW:
        return 2;
    case PPC_OP_LMW:
    case PPC_OP_STMW:
        return 11;
    case PPC_OP_MULLW:
    case PPC_OP_MULLWO:
    case PPC_OP_MULHW:
    case PPC_OP_MULHWU:
        return 5;
    case PPC_OP_DIVW:
    case PPC_OP_DIVWO:
    case PPC_OP_DIVWU:
    case PPC_OP_DIVWUO:
        return 40;
    case PPC_OP_DCBZ:
        return 5;
    case PPC_OP_DCBTST:
    case PPC_OP_DCBT:
        return 2;
    case PPC_OP_MFSR:
    case PPC_OP_MFSRIN:
        return 3;
    case PPC_OP_MTSPR:
        return 2;
    case PPC_OP_SYNC:
        return 3;
    case PPC_OP_MTFSB0:
    case PPC_OP_MTFSB1:
    case PPC_OP_MTFSF:
    case PPC_OP_MTFSFI:
        return 3;
    case PPC_OP_FDIVS:
        return 17;
    case PPC_OP_FDIV:
        return 31;
    case PPC_OP_PS_DIV:
        return 17;
    case PPC_OP_PS_RSQRTE:
        return 2;
    default:
        return 1;
    }
}

static bool instruction_is_pc_transparent(const PPCInst* inst) {
    switch (inst->op) {
    case PPC_OP_MULLI:
    case PPC_OP_SUBFIC:
    case PPC_OP_ADDI:
    case PPC_OP_ADDIC:
    case PPC_OP_ADDIC_DOT:
    case PPC_OP_ADDIS:
    case PPC_OP_CMPI:
    case PPC_OP_CMPLI:
    case PPC_OP_CMP:
    case PPC_OP_CMPL:
    case PPC_OP_ORI:
    case PPC_OP_ORIS:
    case PPC_OP_XORI:
    case PPC_OP_XORIS:
    case PPC_OP_ANDI:
    case PPC_OP_ANDIS:
    case PPC_OP_ADD:
    case PPC_OP_ADDC:
    case PPC_OP_ADDE:
    case PPC_OP_ADDME:
    case PPC_OP_ADDZE:
    case PPC_OP_SUBF:
    case PPC_OP_SUBFC:
    case PPC_OP_SUBFE:
    case PPC_OP_SUBFME:
    case PPC_OP_SUBFZE:
    case PPC_OP_NEG:
    case PPC_OP_AND:
    case PPC_OP_ANDC:
    case PPC_OP_OR:
    case PPC_OP_ORC:
    case PPC_OP_XOR:
    case PPC_OP_NAND:
    case PPC_OP_NOR:
    case PPC_OP_EQV:
    case PPC_OP_CNTLZW:
    case PPC_OP_EXTSB:
    case PPC_OP_EXTSH:
    case PPC_OP_SLW:
    case PPC_OP_SRW:
    case PPC_OP_SRAW:
    case PPC_OP_SRAWI:
    case PPC_OP_RLWINM:
    case PPC_OP_RLWNM:
    case PPC_OP_RLWIMI:
    case PPC_OP_MULLW:
    case PPC_OP_MULHW:
    case PPC_OP_MULHWU:
    case PPC_OP_DIVW:
    case PPC_OP_DIVWU:
    case PPC_OP_CRAND:
    case PPC_OP_CRANDC:
    case PPC_OP_CREQV:
    case PPC_OP_CRNAND:
    case PPC_OP_CRNOR:
    case PPC_OP_CROR:
    case PPC_OP_CRORC:
    case PPC_OP_CRXOR:
    case PPC_OP_MCRF:
    case PPC_OP_MFCR:
    case PPC_OP_MTCRF:
    case PPC_OP_B:
    case PPC_OP_BC:
    case PPC_OP_FADDS:
    case PPC_OP_FSUBS:
    case PPC_OP_FMULS:
    case PPC_OP_FDIVS:
    case PPC_OP_FRES:
    case PPC_OP_FMADDS:
    case PPC_OP_FMSUBS:
    case PPC_OP_FNMADDS:
    case PPC_OP_FNMSUBS:
    case PPC_OP_FADD:
    case PPC_OP_FSUB:
    case PPC_OP_FMUL:
    case PPC_OP_FDIV:
    case PPC_OP_FRSQRTE:
    case PPC_OP_FMADD:
    case PPC_OP_FMSUB:
    case PPC_OP_FNMADD:
    case PPC_OP_FNMSUB:
    case PPC_OP_FCTIW:
    case PPC_OP_FCTIWZ:
    case PPC_OP_FMR:
    case PPC_OP_FNEG:
    case PPC_OP_FABS:
    case PPC_OP_FNABS:
    case PPC_OP_FRSP:
    case PPC_OP_FSEL:
    case PPC_OP_FCMPU:
    case PPC_OP_FCMPO:
    case PPC_OP_MFFS:
    case PPC_OP_PS_ADD:
    case PPC_OP_PS_SUB:
    case PPC_OP_PS_MUL:
    case PPC_OP_PS_DIV:
    case PPC_OP_PS_RES:
    case PPC_OP_PS_RSQRTE:
    case PPC_OP_PS_MADD:
    case PPC_OP_PS_MSUB:
    case PPC_OP_PS_NMADD:
    case PPC_OP_PS_NMSUB:
    case PPC_OP_PS_NEG:
    case PPC_OP_PS_ABS:
    case PPC_OP_PS_NABS:
    case PPC_OP_PS_MR:
    case PPC_OP_PS_SUM0:
    case PPC_OP_PS_SUM1:
    case PPC_OP_PS_MULS0:
    case PPC_OP_PS_MULS1:
    case PPC_OP_PS_MADDS0:
    case PPC_OP_PS_MADDS1:
    case PPC_OP_PS_MERGE00:
    case PPC_OP_PS_MERGE01:
    case PPC_OP_PS_MERGE10:
    case PPC_OP_PS_MERGE11:
    case PPC_OP_PS_CMPU0:
    case PPC_OP_PS_CMPO0:
    case PPC_OP_PS_CMPU1:
    case PPC_OP_PS_CMPO1:
    case PPC_OP_PS_SEL:
    case PPC_OP_DCBST:
    case PPC_OP_DCBF:
    case PPC_OP_DCBI:
    case PPC_OP_DCBT:
    case PPC_OP_DCBTST:
        return true;
    default:
        return false;
    }
}

static bool instruction_is_outlinable(const PPCInst* inst) {
    if (instruction_is_pc_transparent(inst))
        return true;

    switch (inst->op) {
    case PPC_OP_LWZ:
    case PPC_OP_LWZU:
    case PPC_OP_LBZ:
    case PPC_OP_LBZU:
    case PPC_OP_LHZ:
    case PPC_OP_LHZU:
    case PPC_OP_LHA:
    case PPC_OP_LHAU:
    case PPC_OP_STW:
    case PPC_OP_STWU:
    case PPC_OP_STB:
    case PPC_OP_STBU:
    case PPC_OP_STH:
    case PPC_OP_STHU:
    case PPC_OP_LWZX:
    case PPC_OP_LWZUX:
    case PPC_OP_LBZX:
    case PPC_OP_LBZUX:
    case PPC_OP_LHZX:
    case PPC_OP_LHZUX:
    case PPC_OP_LHAX:
    case PPC_OP_LHAUX:
    case PPC_OP_LWBRX:
    case PPC_OP_LHBRX:
    case PPC_OP_STWX:
    case PPC_OP_STWUX:
    case PPC_OP_STBX:
    case PPC_OP_STBUX:
    case PPC_OP_STHX:
    case PPC_OP_STHUX:
    case PPC_OP_STWBRX:
    case PPC_OP_STHBRX:
    case PPC_OP_LFS:
    case PPC_OP_LFSU:
    case PPC_OP_LFD:
    case PPC_OP_LFDU:
    case PPC_OP_LFSX:
    case PPC_OP_LFSUX:
    case PPC_OP_LFDX:
    case PPC_OP_LFDUX:
    case PPC_OP_STFS:
    case PPC_OP_STFSU:
    case PPC_OP_STFD:
    case PPC_OP_STFDU:
    case PPC_OP_STFSX:
    case PPC_OP_STFSUX:
    case PPC_OP_STFDX:
    case PPC_OP_STFDUX:
    case PPC_OP_STFIWX:
    case PPC_OP_PSQ_L:
    case PPC_OP_PSQ_LU:
    case PPC_OP_PSQ_LX:
    case PPC_OP_PSQ_LUX:
    case PPC_OP_PSQ_ST:
    case PPC_OP_PSQ_STU:
    case PPC_OP_PSQ_STX:
    case PPC_OP_PSQ_STUX:
    case PPC_OP_DCBZ:
        return true;
    default:
        return false;
    }
}

bool c_function_cfg_contains(const CFunctionCFG* cfg, u32 function_address,
                             u32 address) {
    u32 end = function_address + cfg->count * 4u;
    return address >= function_address && address < end &&
           ((address - function_address) & 3u) == 0;
}

bool c_function_cfg_build(CFunctionCFG* cfg, const PPCInst* insts, u32 count,
                          u32 function_address) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->count = count;
    cfg->leaders = (u8*)calloc(count ? count : 1u, sizeof(*cfg->leaders));
    cfg->block_cycles =
        (u32*)calloc(count ? count : 1u, sizeof(*cfg->block_cycles));
    cfg->materialize_pc =
        (u8*)malloc((count ? count : 1u) * sizeof(*cfg->materialize_pc));
    cfg->return_targets =
        (u8*)calloc(count ? count : 1u, sizeof(*cfg->return_targets));
    cfg->loop_ends =
        (u32*)malloc((count ? count : 1u) * sizeof(*cfg->loop_ends));
    if (!cfg->leaders || !cfg->block_cycles || !cfg->materialize_pc ||
        !cfg->return_targets || !cfg->loop_ends) {
        c_function_cfg_destroy(cfg);
        return false;
    }
    memset(cfg->materialize_pc, 1, count ? count : 1u);
    for (u32 i = 0; i < (count ? count : 1u); ++i)
        cfg->loop_ends[i] = UINT32_MAX;

    if (count)
        cfg->leaders[0] = 1;

    for (u32 i = 0; i < count; ++i) {
        const PPCInst* inst = &insts[i];
        if (inst->embedded_data)
            continue;
        if (instruction_ends_block(inst) && i + 1u < count)
            cfg->leaders[i + 1u] = 1;
        if (inst->lk && i + 1u < count)
            cfg->return_targets[i + 1u] = 1;
        if ((inst->op == PPC_OP_B || inst->op == PPC_OP_BC) &&
            c_function_cfg_contains(cfg, function_address,
                                    inst->branch_target)) {
            cfg->leaders[(inst->branch_target - function_address) / 4u] = 1;
        }
        if (has_global_target(inst->address) ||
            (i > 0u && insts[i - 1u].embedded_data) ||
            (i > 0u && insts[i - 1u].raw == 0x60000000u &&
             (inst->address & 15u) == 0u) ||
            (inst->raw == 0x7C0802A6u &&
             (i == 0u || insts[i - 1u].op != PPC_OP_STWU)) ||
            (inst->op == PPC_OP_STWU && inst->rD == 1 && inst->rA == 1 &&
             (i == 0u || (insts[i - 1u].raw != 0x7C0802A6u &&
                          insts[i - 1u].raw != 0x90010004u)))) {
            cfg->leaders[i] = 1;
        }
    }

    for (u32 i = 0; i < count; ++i) {
        if (!cfg->leaders[i] && !cfg->return_targets[i] &&
            insts[i].op != PPC_OP_B && insts[i].op != PPC_OP_BC &&
            instruction_is_pc_transparent(&insts[i])) {
            cfg->materialize_pc[i] = 0;
        }
    }

    for (u32 i = 0; i < count; ++i) {
        if (!cfg->leaders[i])
            continue;
        for (u32 j = i; j < count; ++j) {
            cfg->block_cycles[i] += instruction_cycles(&insts[j]);
            if (instruction_ends_block(&insts[j]) || j + 1u == count ||
                cfg->leaders[j + 1u]) {
                break;
            }
        }
    }

    for (u32 last = 0; last < count; ++last) {
        if (!c_function_cfg_can_loop_directly(cfg, insts, function_address,
                                              last)) {
            continue;
        }
        u32 first =
            (insts[last].branch_target - function_address) / 4u;
        for (u32 i = first; i <= last; ++i) {
            if (instruction_is_pc_transparent(&insts[i]))
                cfg->materialize_pc[i] = 0;
        }

        bool straight_line = true;
        bool outlinable = true;
        for (u32 i = first; i < last; ++i)
            straight_line &= !instruction_ends_block(&insts[i]);
        for (u32 i = first; i <= last; ++i)
            outlinable &= instruction_is_outlinable(&insts[i]);
        if (straight_line && outlinable && first < last)
            cfg->loop_ends[first] = last;
    }
    return true;
}

void c_function_cfg_destroy(CFunctionCFG* cfg) {
    free(cfg->leaders);
    free(cfg->block_cycles);
    free(cfg->materialize_pc);
    free(cfg->return_targets);
    free(cfg->loop_ends);
    memset(cfg, 0, sizeof(*cfg));
}

bool c_function_cfg_can_loop_directly(const CFunctionCFG* cfg,
                                      const PPCInst* insts,
                                      u32 function_address,
                                      u32 branch_index) {
    const PPCInst* branch = &insts[branch_index];
    if ((branch->op != PPC_OP_B && branch->op != PPC_OP_BC) ||
        branch->lk ||
        !c_function_cfg_contains(cfg, function_address, branch->branch_target) ||
        branch->branch_target > branch->address) {
        return false;
    }

    u32 first = (branch->branch_target - function_address) / 4u;
    for (u32 i = first; i <= branch_index; ++i) {
        if (insts[i].op == PPC_OP_MFTB ||
            (insts[i].op == PPC_OP_MFSPR &&
             (insts[i].spr == 268 || insts[i].spr == 269))) {
            return false;
        }
    }
    return true;
}
