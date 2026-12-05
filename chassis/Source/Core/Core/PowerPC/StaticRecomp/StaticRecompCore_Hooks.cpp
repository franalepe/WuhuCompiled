// RecompCore: StaticRecomp CPU core - Memory and instruction fallback HLE hooks.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/StaticRecomp/StaticRecompCore.h"
#include "Core/System.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompLockstep.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/SystemTimers.h"
#include "Common/Logging/Log.h"
#include "Common/Swap.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

std::atomic<u64> g_wuhu_ext_read_calls{0};
std::atomic<u64> g_wuhu_ext_write_calls{0};
std::atomic<u64> g_wuhu_ext_mmio_us{0};
std::atomic<u32> g_wuhu_last_mmio_addr{0};
std::atomic<u64> g_wuhu_gp_flush_calls{0};
std::atomic<u64> g_wuhu_gp_flush_us{0};

namespace
{
constexpr u32 LOCKED_CACHE_BASE = 0xE0000000u;
}

void StaticRecompCore::FlushGuestGatherPipe()
{
  const u32 count = m_guest.gather_pipe_count;
  if (count == 0)
    return;

  const u64 gp_idx = g_wuhu_gp_flush_calls.fetch_add(1, std::memory_order_relaxed);
  const bool sample_gp = (gp_idx & 63u) == 0u;
  const auto gp_t0 = sample_gp ? std::chrono::steady_clock::now()
                               : std::chrono::steady_clock::time_point{};
  auto& ppc = m_system.GetPPCState();
  std::memcpy(ppc.gather_pipe_ptr, m_guest.gather_pipe_buf, count);
  ppc.gather_pipe_ptr += count;
  m_guest.gather_pipe_count = 0;
  m_system.GetGPFifo().FastCheckGatherPipe();
  if (sample_gp)
  {
    const auto us = static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - gp_t0)
            .count()) * 64u;
    g_wuhu_gp_flush_us.fetch_add(us, std::memory_order_relaxed);
  }
}

void StaticRecompCore::HookGatherPipeFlush(CPUState* cpu)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipe();
}

bool StaticRecompCore::HookHostCall(CPUState* cpu, u32 address)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  return core->m_module_source.host_call &&
         core->m_module_source.host_call(cpu, address, core->m_module_source.host_call_user);
}

u64 StaticRecompCore::HookExternalRead(CPUState* cpu, u32 ea, u8 size)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  if (core->m_has_rel_modules)
    ea = core->TranslateRelAddress(ea);

  const u8* ram_ptr = core->ResolvePhysicalRAM(ea, size);
  if (ram_ptr)
  {
    switch (size)
    {
    case 1:
      return *ram_ptr;
    case 2:
    {
      u16 val;
      std::memcpy(&val, ram_ptr, 2);
      return Common::swap16(val);
    }
    case 4:
    {
      u32 val;
      std::memcpy(&val, ram_ptr, 4);
      return Common::swap32(val);
    }
    case 8:
    {
      u64 val;
      std::memcpy(&val, ram_ptr, 8);
      return Common::swap64(val);
    }
    default:
      break;
    }
  }

  core->PropagateGuestMSR();
  const u64 read_idx = g_wuhu_ext_read_calls.fetch_add(1, std::memory_order_relaxed);
  const bool sample_mmio = (read_idx & 63u) == 0u;
  const auto mmio_t0 = sample_mmio ? std::chrono::steady_clock::now()
                                   : std::chrono::steady_clock::time_point{};
  auto& mmu = core->m_system.GetMMU();
  u64 value = 0;
  switch (size)
  {
  case 1:
    value = mmu.Read<u8>(ea);
    break;
  case 2:
    value = mmu.Read<u16>(ea);
    break;
  case 4:
    value = mmu.Read<u32>(ea);
    break;
  case 8:
    value = mmu.Read<u64>(ea);
    break;
  default:
    ERROR_LOG_FMT(POWERPC, "StaticRecomp: external read of bad size {} at 0x{:08X}", size, ea);
    return 0;
  }
  if (sample_mmio)
  {
    const auto us = static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - mmio_t0)
            .count()) * 64u;
    g_wuhu_ext_mmio_us.fetch_add(us, std::memory_order_relaxed);
    g_wuhu_last_mmio_addr.store(ea, std::memory_order_relaxed);
  }
  if (core->m_lockstep_verifier->m_ls_journaling &&
      StaticRecompLockstep::LsHwAccessInScope(mmu, ea))
  {
    core->m_lockstep_verifier->m_journal.native_reads.push_back({ea, static_cast<u32>(value), size});
  }
  return value;
}

void StaticRecompCore::HookExternalWrite(CPUState* cpu, u32 ea, u64 value, u8 size)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  if (core->m_has_rel_modules)
    ea = core->TranslateRelAddress(ea);

  // Gather-pipe fast path: stores to the write-gather pipe page at effective
  // 0xCC008000 go straight to GPFifo, mirroring the MMU's masked-write
  // special case without an MMU round trip. Keying on the effective page is
  // the same shortcut Dolphin's JITs take (optimizeGatherPipe). GPFifo
  // maintains ppc_state.gather_pipe_ptr internally.
  if ((ea & 0xFFFFF000) == 0xCC008000u)
  {
    if (core->m_lockstep_verifier->m_ls_journaling)
      core->m_lockstep_verifier->m_journal.native_mmio.push_back({ea, static_cast<u32>(value), size});
    auto& gpfifo = core->m_system.GetGPFifo();
    switch (size)
    {
    case 1:
      gpfifo.Write8(static_cast<u8>(value));
      return;
    case 2:
      gpfifo.Write16(static_cast<u16>(value));
      return;
    case 4:
      gpfifo.Write32(static_cast<u32>(value));
      return;
    default:
      for (u32 i = size * 8u; i > 0;)
      {
        i -= 8;
        gpfifo.Write8(static_cast<u8>(value >> i));
      }
      return;
    }
  }

  u8* ram_ptr = core->ResolvePhysicalRAM(ea, size);
  if (ram_ptr)
  {
    const u32 reserve_addr = cpu->reserve_addr & ~0x40000000u;
    const u32 store_addr = ea & ~0x40000000u;
    if (cpu->reserve_valid && ((reserve_addr ^ store_addr) & ~31u) == 0)
      cpu->reserve_valid = false;

    switch (size)
    {
    case 1:
      *ram_ptr = static_cast<u8>(value);
      return;
    case 2:
    {
      const u16 val = Common::swap16(static_cast<u16>(value));
      std::memcpy(ram_ptr, &val, 2);
      return;
    }
    case 4:
    {
      const u32 val = Common::swap32(static_cast<u32>(value));
      std::memcpy(ram_ptr, &val, 4);
      return;
    }
    case 8:
    {
      const u64 val = Common::swap64(value);
      std::memcpy(ram_ptr, &val, 8);
      return;
    }
    default:
      break;
    }
  }

  core->PropagateGuestMSR();
  const u64 write_idx = g_wuhu_ext_write_calls.fetch_add(1, std::memory_order_relaxed);
  const bool sample_mmio = (write_idx & 63u) == 0u;
  const auto mmio_t0 = sample_mmio ? std::chrono::steady_clock::now()
                                   : std::chrono::steady_clock::time_point{};
  auto& mmu = core->m_system.GetMMU();
  if (core->m_lockstep_verifier->m_ls_journaling &&
      StaticRecompLockstep::LsHwAccessInScope(mmu, ea))
  {
    core->m_lockstep_verifier->m_journal.native_mmio.push_back({ea, static_cast<u32>(value), size});
  }
  switch (size)
  {
  case 1:
    mmu.Write<u8>(static_cast<u8>(value), ea);
    break;
  case 2:
    mmu.Write<u16>(static_cast<u16>(value), ea);
    break;
  case 4:
    mmu.Write<u32>(static_cast<u32>(value), ea);
    break;
  case 8:
    mmu.Write<u64>(value, ea);
    break;
  default:
    ERROR_LOG_FMT(POWERPC, "StaticRecomp: external write of bad size {} at 0x{:08X}", size, ea);
    break;
  }
  if (sample_mmio)
  {
    const auto us = static_cast<u64>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - mmio_t0)
            .count()) * 64u;
    g_wuhu_ext_mmio_us.fetch_add(us, std::memory_order_relaxed);
    g_wuhu_last_mmio_addr.store(ea, std::memory_order_relaxed);
  }
  const u32 ex = core->m_system.GetPPCState().Exceptions;
  if ((ex & ~static_cast<u32>(EXCEPTION_EXTERNAL_INT | EXCEPTION_DECREMENTER |
                              EXCEPTION_PERFORMANCE_MONITOR)) != 0 ||
      ((ex & EXCEPTION_EXTERNAL_INT) != 0 && (cpu->msr & 0x8000u) != 0))
  {
    cpu->cycle_budget = 0;
  }
}

u32 StaticRecompCore::HookExternalRead32(CPUState* cpu, u32 ea, u8 rid)
{
  // eciwx external-control read. EAR-enable and alignment were checked by the
  // generated helper; Dolphin's interpreter services the access as a plain
  // MMU read (the rid is carried in EAR only).
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  if (core->m_has_rel_modules)
    ea = core->TranslateRelAddress(ea);

  const u8* ram_ptr = core->ResolvePhysicalRAM(ea, 4);
  if (ram_ptr)
  {
    u32 val;
    std::memcpy(&val, ram_ptr, 4);
    return Common::swap32(val);
  }

  core->PropagateGuestMSR();
  auto& mmu = core->m_system.GetMMU();
  const u32 value = mmu.Read<u32>(ea);
  if (core->m_lockstep_verifier->m_ls_journaling &&
      StaticRecompLockstep::LsHwAccessInScope(mmu, ea))
  {
    core->m_lockstep_verifier->m_journal.native_reads.push_back({ea, value, 4});
  }
  return value;
}

void StaticRecompCore::HookExternalWrite32(CPUState* cpu, u32 ea, u32 value, u8 rid)
{
  // ecowx external-control write; see HookExternalRead32.
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  if (core->m_has_rel_modules)
    ea = core->TranslateRelAddress(ea);

  u8* ram_ptr = core->ResolvePhysicalRAM(ea, 4);
  if (ram_ptr)
  {
    const u32 val = Common::swap32(value);
    std::memcpy(ram_ptr, &val, 4);
    return;
  }

  core->PropagateGuestMSR();
  auto& mmu = core->m_system.GetMMU();
  if (core->m_lockstep_verifier->m_ls_journaling &&
      StaticRecompLockstep::LsHwAccessInScope(mmu, ea))
  {
    core->m_lockstep_verifier->m_journal.native_mmio.push_back({ea, value, 4});
  }
  mmu.Write<u32>(value, ea);
}

void* StaticRecompCore::HookExternalPointer(CPUState* cpu, u32 ea, u32 size)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  return core->ResolvePhysicalRAM(ea, size);
}

u32 StaticRecompCore::HookSPRRead(CPUState* cpu, u16 spr, u32 cia)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  auto& ppc = core->m_system.GetPPCState();
  if (spr >= 1024)
  {
    ppc_program_exception(cpu, PPC_PROGRAM_ILLEGAL, cia);
    return 0;
  }

  switch (spr)
  {
  case SPR_DEC:
    if ((ppc.spr[SPR_DEC] & 0x80000000u) == 0)
      ppc.spr[SPR_DEC] = core->m_system.GetSystemTimers().GetFakeDecrementer();
    break;
  case SPR_WPAR:
    if (core->m_system.GetGPFifo().IsBNE())
      ppc.spr[SPR_WPAR] |= 1;
    else
      ppc.spr[SPR_WPAR] &= ~1u;
    break;
  case SPR_UPMC1:
    return ppc.spr[SPR_PMC1];
  case SPR_UPMC2:
    return ppc.spr[SPR_PMC2];
  case SPR_UPMC3:
    return ppc.spr[SPR_PMC3];
  case SPR_UPMC4:
    return ppc.spr[SPR_PMC4];
  case SPR_IABR:
    return ppc.spr[SPR_IABR] & ~1u;
  default:
    break;
  }
  return ppc.spr[spr];
}

void StaticRecompCore::HookSPRWrite(CPUState* cpu, u16 spr, u32 value, u32 cia)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  auto& system = core->m_system;
  auto& ppc = system.GetPPCState();
  if (spr >= 1024)
  {
    ppc_program_exception(cpu, PPC_PROGRAM_ILLEGAL, cia);
    return;
  }

  const u32 old_value = ppc.spr[spr];
  ppc.spr[spr] = value;

  switch (spr)
  {
  case SPR_TL_W:
    TL(ppc) = value;
    system.GetSystemTimers().TimeBaseSet();
    return;
  case SPR_TU_W:
    TU(ppc) = value;
    system.GetSystemTimers().TimeBaseSet();
    return;
  case SPR_PVR:
    ppc.spr[SPR_PVR] = old_value;
    return;
  case SPR_HID0:
  {
    if (HID0(ppc).ICFI)
    {
      HID0(ppc).ICFI = 0;
      ppc.iCache.Reset(system.GetJitInterface());
    }
    return;
  }
  case SPR_HID1:
    ppc.spr[SPR_HID1] &= 0xF8000000u;
    return;
  case SPR_HID4:
    if (old_value != value)
    {
      system.GetMMU().IBATUpdated();
      system.GetMMU().DBATUpdated();
    }
    return;
  case SPR_WPAR:
    system.GetGPFifo().ResetGatherPipe();
    return;
  case SPR_DMAL:
    if (DMAL(ppc).DMA_T)
    {
      const u32 mem_address = DMAU(ppc).MEM_ADDR << 5;
      const u32 cache_address = DMAL(ppc).LC_ADDR << 5;
      u32 length = (DMAU(ppc).DMA_LEN_U << 2) | DMAL(ppc).DMA_LEN_L;
      if (length == 0)
        length = 128;
      const u32 byte_len = length * 32u;
      const u32 lc_off = cache_address & 0x3FFFFu;
      u8* ram_ptr = ((mem_address & 0x0F000000u) != 0x08000000u &&
                     (mem_address & 0x0F000000u) != 0x0C000000u)
                        ? core->ResolvePhysicalRAM(mem_address, byte_len)
                        : nullptr;
      if (core->m_l1_cache && lc_off + byte_len <= core->m_l1_cache_size && ram_ptr) [[likely]]
      {
        u8* lc_ptr = core->m_l1_cache + lc_off;
        if (DMAL(ppc).DMA_LD)
          std::memcpy(lc_ptr, ram_ptr, byte_len);
        else
          std::memcpy(ram_ptr, lc_ptr, byte_len);
      }
      else if (DMAL(ppc).DMA_LD)
      {
        system.GetMMU().DMA_MemoryToLC(cache_address, mem_address, length);
      }
      else
      {
        system.GetMMU().DMA_LCToMemory(mem_address, cache_address, length);
      }
    }
    DMAL(ppc).DMA_T = 0;
    return;
  case SPR_DEC:
    if ((old_value >> 31) == 0 && (value >> 31) != 0)
    {
      ppc.Exceptions |= EXCEPTION_DECREMENTER;
      cpu->cycle_budget = 0;
    }
    system.GetSystemTimers().DecrementerSet();
    return;
  case SPR_SDR:
    system.GetMMU().SDRUpdated();
    return;
  case SPR_MMCR0:
  case SPR_MMCR1:
    PowerPC::MMCRUpdated(ppc);
    return;
  case SPR_THRM1:
  case SPR_THRM2:
  case SPR_THRM3:
  {
    const auto update = [&ppc](UReg_THRM12* reg) {
      if (!THRM3(ppc).E || !reg->V)
      {
        reg->TIV = 0;
      }
      else
      {
        reg->TIV = 1;
        reg->TIN = reg->TID ? 42 < reg->THRESHOLD : 42 > reg->THRESHOLD;
      }
    };
    update(&THRM1(ppc));
    update(&THRM2(ppc));
    return;
  }
  default:
    break;
  }

  const bool ibat = (spr >= SPR_IBAT0U && spr <= SPR_IBAT3L) ||
                    (spr >= SPR_IBAT4U && spr <= SPR_IBAT7L);
  const bool dbat = (spr >= SPR_DBAT0U && spr <= SPR_DBAT3L) ||
                    (spr >= SPR_DBAT4U && spr <= SPR_DBAT7L);
  if (old_value != value && ibat)
    system.GetMMU().IBATUpdated();
  else if (old_value != value && dbat)
    system.GetMMU().DBATUpdated();
}

void StaticRecompCore::HookCacheControl(CPUState* cpu, u8 operation, u32 ea, u32 cia)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  auto& ppc = core->m_system.GetPPCState();
  if (operation != PPC_CACHE_ICBI && !ppc.m_enable_dcache) [[likely]]
    return;

  core->FlushGuestGatherPipeIfPending();
  ea = core->TranslateRelAddress(ea);
  core->PropagateGuestMSR();
  auto& mmu = core->m_system.GetMMU();

  if (operation == PPC_CACHE_ICBI)
  {
    ppc.iCache.Invalidate(core->m_system.GetMemory(), core->m_system.GetJitInterface(), ea);
    return;
  }

  if (!ppc.m_enable_dcache)
  {
    // In this unified host memory architecture, data writes go directly
    // to guest RAM. Do not invalidate the instruction cache on data flushes.
    return;
  }

  switch (operation)
  {
  case PPC_CACHE_DCBST:
    mmu.StoreDCacheLine(ea);
    break;
  case PPC_CACHE_DCBF:
    mmu.FlushDCacheLine(ea);
    break;
  case PPC_CACHE_DCBI:
    mmu.InvalidateDCacheLine(ea);
    break;
  default:
    ppc_program_exception(cpu, PPC_PROGRAM_ILLEGAL, cia);
    break;
  }
}

void StaticRecompCore::HookInstructionFallback(CPUState* cpu, u32 raw, u32 cia)
{
  auto* core = static_cast<StaticRecompCore*>(cpu->external_user_data);
  core->FlushGuestGatherPipeIfPending();
  cia = core->TranslateRelAddress(cia);
  ++core->m_hook_fallback_instructions;

  // Lockstep: a block that fell back to the interpreter for an unmodeled
  // instruction (DMA mtspr, cache op, ...) performed side effects not captured
  // by the RAM journal / MMIO hooks, so re-running it on the shadow would
  // double-issue them. Mark it unsafe to differentially check.
  if (core->m_lockstep_verifier->m_ls_journaling)
    core->m_lockstep_verifier->m_ls_fallback_seen = true;

  auto& system = core->m_system;
  auto& ppc = system.GetPPCState();

  if ((raw >> 26) == 31u)
  {
    const u32 xo = (raw >> 1) & 0x3FFu;

    // Fast path for dcbf/dcbst/dcbi/icbi, including full CTR loop collapsing
    // for Nintendo SDK cache functions (DCInvalidateRange, DCFlushRange,
    // DCStoreRange, ICInvalidateRange) which execute:
    //   <cache_op> 0, rB
    //   addi       rB, rB, 32
    //   bdnz       -8
    if (!ppc.m_enable_dcache &&
        (xo == 86u || xo == 54u || xo == 982u || (xo == 470u && (cpu->msr & 0x4000u) == 0)))
    {
      const u32 ra = (raw >> 16) & 31u;
      const u32 rb = (raw >> 11) & 31u;
      const u32 ea = (ra ? cpu->gpr[ra] : 0u) + cpu->gpr[rb];

      const auto read_code = [core](u32 pc) -> u32 {
        pc = core->TranslateRelAddress(pc);
        if (pc >= 0x80000000u && pc - 0x80000000u + 4u <= core->m_guest.ram_size)
        {
          const u8* code = core->m_guest.ram + (pc - 0x80000000u);
          return (static_cast<u32>(code[0]) << 24) | (static_cast<u32>(code[1]) << 16) |
                 (static_cast<u32>(code[2]) << 8) | code[3];
        }
        if (pc >= 0x90000000u && pc - 0x90000000u + 4u <= core->m_guest.exram_size)
        {
          const u8* code = core->m_guest.exram + (pc - 0x90000000u);
          return (static_cast<u32>(code[0]) << 24) | (static_cast<u32>(code[1]) << 16) |
                 (static_cast<u32>(code[2]) << 8) | code[3];
        }
        return 0;
      };

      const u32 inst_next = read_code(cia + 4u);
      const u32 inst_branch = read_code(cia + 8u);
      u32 reg_inc = 0xFFFFFFFFu;
      if (inst_next == (0x38000020u | (rb << 21) | (rb << 16)))
        reg_inc = rb;
      else if (ra != 0 && inst_next == (0x38000020u | (ra << 21) | (ra << 16)))
        reg_inc = ra;

      const bool is_ctr_loop = (reg_inc != 0xFFFFFFFFu) &&
                               (inst_branch == 0x4200FFF8u || inst_branch == 0x4240FFF8u);
      if (is_ctr_loop && cpu->ctr > 0)
      {
        const u32 count = cpu->ctr;
        cpu->gpr[reg_inc] += count * 32u;
        cpu->ctr = 0;
        cpu->pc = cia + 12u;
        if (xo == 982u)
        {
          ppc.iCache.Invalidate(system.GetMemory(), system.GetJitInterface(), ea);
        }
        ppc.downcount -= static_cast<int>(count * 2u);
        return;
      }

      if (xo == 982u)
        ppc.iCache.Invalidate(system.GetMemory(), system.GetJitInterface(), ea);
      ppc.downcount -= (xo == 982u) ? 4 : 1;
      cpu->pc = cia + 4u;
      return;
    }

    // Fast path for mfspr
    if (xo == 339u)
    {
      const u32 rd = (raw >> 21) & 31u;
      const u16 spr = static_cast<u16>(((raw >> 16) & 31u) | (((raw >> 11) & 31u) << 5));
      if (spr == SPR_LR)
        cpu->gpr[rd] = cpu->lr;
      else if (spr == SPR_CTR)
        cpu->gpr[rd] = cpu->ctr;
      else if (spr == SPR_XER)
        cpu->gpr[rd] = cpu->xer;
      else if (spr >= SPR_GQR0 && spr <= SPR_GQR0 + 7)
        cpu->gpr[rd] = cpu->gqr[spr - SPR_GQR0];
      else if (spr == SPR_SRR0)
        cpu->gpr[rd] = cpu->srr0;
      else if (spr == SPR_SRR1)
        cpu->gpr[rd] = cpu->srr1;
      else if (spr == SPR_DAR)
        cpu->gpr[rd] = cpu->dar;
      else if (spr == SPR_DSISR)
        cpu->gpr[rd] = cpu->dsisr;
      else if (spr == SPR_EAR)
        cpu->gpr[rd] = cpu->ear;
      else if (spr == SPR_HID2)
        cpu->gpr[rd] = cpu->hid2;
      else
        cpu->gpr[rd] = HookSPRRead(cpu, spr, cia);
      ppc.downcount -= 1;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for mtspr
    else if (xo == 467u)
    {
      const u32 rs = (raw >> 21) & 31u;
      const u16 spr = static_cast<u16>(((raw >> 16) & 31u) | (((raw >> 11) & 31u) << 5));
      if (spr == SPR_LR)
        cpu->lr = cpu->gpr[rs];
      else if (spr == SPR_CTR)
        cpu->ctr = cpu->gpr[rs];
      else if (spr == SPR_XER)
        cpu->xer = cpu->gpr[rs];
      else if (spr >= SPR_GQR0 && spr <= SPR_GQR0 + 7)
        cpu->gqr[spr - SPR_GQR0] = cpu->gpr[rs];
      else if (spr == SPR_SRR0)
        cpu->srr0 = cpu->gpr[rs];
      else if (spr == SPR_SRR1)
        cpu->srr1 = cpu->gpr[rs];
      else if (spr == SPR_DAR)
        cpu->dar = cpu->gpr[rs];
      else if (spr == SPR_DSISR)
        cpu->dsisr = cpu->gpr[rs];
      else if (spr == SPR_EAR)
        cpu->ear = cpu->gpr[rs];
      else if (spr == SPR_HID2)
        cpu->hid2 = cpu->gpr[rs];
      else
        HookSPRWrite(cpu, spr, cpu->gpr[rs], cia);
      ppc.downcount -= 2;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for mftb (TBL / TBU)
    else if (xo == 371u)
    {
      const u32 rd = (raw >> 21) & 31u;
      const u16 tbr = static_cast<u16>(((raw >> 16) & 31u) | (((raw >> 11) & 31u) << 5));
      const u64 prior_cycles =
          (cpu->cycle_budget > 1) ? static_cast<u64>(cpu->cycle_budget - 1) : 0;
      const u64 cur_cycles = (cpu->downcount < 0) ? static_cast<u64>(-cpu->downcount) : 0;
      const u64 elapsed_tb =
          (prior_cycles + cur_cycles + core->m_timebase_cycle_remainder) /
          SystemTimers::TIMER_RATIO;
      const u64 tb = cpu->timebase + elapsed_tb;
      if (tbr == 268u || tbr == 284u)
        cpu->gpr[rd] = static_cast<u32>(tb);
      else if (tbr == 269u || tbr == 285u)
        cpu->gpr[rd] = static_cast<u32>(tb >> 32);
      else
        cpu->gpr[rd] = 0;
      ppc.downcount -= 1;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for mfmsr
    else if (xo == 83u)
    {
      const u32 rd = (raw >> 21) & 31u;
      cpu->gpr[rd] = cpu->msr;
      ppc.downcount -= 1;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for mtmsr
    else if (xo == 146u)
    {
      const u32 rs = (raw >> 21) & 31u;
      cpu->msr = cpu->gpr[rs];
      core->PropagateGuestMSR();
      if ((core->m_system.GetPPCState().Exceptions & EXCEPTION_EXTERNAL_INT) != 0 &&
          (cpu->msr & 0x8000u) != 0)
      {
        cpu->cycle_budget = 0;
      }
      ppc.downcount -= 2;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for sync (598), isync (150), eieio (854)
    else if (xo == 598u || xo == 150u || xo == 854u)
    {
      ppc.downcount -= 1;
      cpu->pc = cia + 4u;
      return;
    }
    // Fast path for dcbz (1014)
    else if (xo == 1014u)
    {
      const u32 ra = (raw >> 16) & 31u;
      const u32 rb = (raw >> 11) & 31u;
      u32 ea = ((ra ? cpu->gpr[ra] : 0u) + cpu->gpr[rb]) & ~31u;
      ea = core->TranslateRelAddress(ea);
      if (ea >= 0x80000000u && (ea - 0x80000000u + 32u) <= core->m_guest.ram_size)
      {
        std::memset(core->m_guest.ram + (ea - 0x80000000u), 0, 32);
      }
      else if (ea >= 0x90000000u && (ea - 0x90000000u + 32u) <= core->m_guest.exram_size)
      {
        std::memset(core->m_guest.exram + (ea - 0x90000000u), 0, 32);
      }
      else
      {
        auto& mmu = system.GetMMU();
        for (u32 i = 0; i < 32; i += 4)
          mmu.Write<u32>(0, ea + i);
      }
      ppc.downcount -= 3;
      cpu->pc = cia + 4u;
      return;
    }
  }

  // The recompiled segment resumes via the dispatcher at the PC this leaves
  // behind, so this must execute exactly the instruction at cia via
  // Dolphin's interpreter and hand the register state back.
  core->SyncOut();
  ppc.pc = cia;
  ppc.npc = cia + 4;
  ppc.downcount -= system.GetInterpreter().SingleStepInner();
  core->SyncIn();
}
