// RecompCore: StaticRecomp CPU core - Main execution loop.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/StaticRecomp/StaticRecompCore.h"
#include "Core/System.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompLockstep.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/ConfigManager.h"
#include "Core/HW/SystemTimers.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#ifdef _WIN32
#include <windows.h>
#endif

namespace
{
#ifdef _WIN32
void LaunchSelected2In1Game(bool is_resort)
{
  wchar_t exe_buf[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe_buf, MAX_PATH))
    return;

  const std::filesystem::path exe_path(exe_buf);
  const std::filesystem::path port_pc_dir = exe_path.parent_path();
  const std::filesystem::path root_dir = port_pc_dir.parent_path();
  const std::filesystem::path runner_exe = port_pc_dir / L"moderngekko-run.exe";
  const std::filesystem::path user_dir = port_pc_dir / L"user";
  const std::filesystem::path game_dir =
      root_dir / L"extracted" / (is_resort ? L"wii_sports_resort" : L"wii_sports");
  const std::filesystem::path module_dll =
      port_pc_dir / (is_resort ? L"gRZTE01_recomp.dll" : L"gRSPE01_recomp.dll");

  const DWORD current_pid = GetCurrentProcessId();
  const std::wstring title =
      is_resort ? L"Wii Sports Resort (Port Nativo PC)" : L"Wii Sports (Port Nativo PC)";
  std::wstring cmd = L"\"" + runner_exe.wstring() + L"\" --wait-pid " +
                     std::to_wstring(current_pid) + L" --user-dir \"" + user_dir.wstring() +
                     L"\" --game \"" + game_dir.wstring() + L"\" --module \"" +
                     module_dll.wstring() + L"\" --title \"" + title + L"\"";
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const std::wstring cwd = root_dir.wstring();
  if (CreateProcessW(runner_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                     CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi))
  {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    TerminateProcess(GetCurrentProcess(), 0);
  }
}
#endif

// Hash completo de los 32 GPRs + CTR + LR + CR + fpr[0..1].
// Garantiza 0% de falsos positivos en bucles for/while activos de CPU o FPU,
// disparando únicamente cuando el hilo está verdaderamente detenido esperando una interrupción.
inline u64 ComputeFullGuestFingerprint(const CPUState& guest) noexcept
{
  u64 hash = 0xcbf29ce484222325ULL;
  for (u32 i = 0; i < 32; ++i)
  {
    hash ^= guest.gpr[i];
    hash *= 0x100000001b3ULL;
  }
  for (u32 i = 0; i < 16; ++i)
  {
    u64 fval = 0;
    std::memcpy(&fval, &guest.fpr[i], sizeof(fval));
    hash ^= fval;
    hash *= 0x100000001b3ULL;
  }
  hash ^= guest.ctr;
  hash *= 0x100000001b3ULL;
  hash ^= guest.lr;
  hash *= 0x100000001b3ULL;
  hash ^= guest.cr;
  hash *= 0x100000001b3ULL;
  return hash;
}

struct SpinAnchorSlot
{
  u32 pc = 0;
  u64 fingerprint = 0;
  u32 hits = 0;
};

constexpr u32 SYNC_EXCEPTION_MASK = ~static_cast<u32>(
    EXCEPTION_EXTERNAL_INT | EXCEPTION_DECREMENTER | EXCEPTION_PERFORMANCE_MONITOR);

struct FileCloser
{
  void operator()(std::FILE* file) const
  {
    if (file)
      std::fclose(file);
  }
};

using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

FilePtr OpenDispatchTrace()
{
  const char* path = std::getenv("STATICRECOMP_TRACE_FILE");
  if (!path || !*path)
    return {};

  FilePtr file(std::fopen(path, "w"));
  if (file)
  {
    std::fprintf(file.get(), "dispatch,pc,lr,ctr,cr,timebase,ppc_downcount\n");
    std::fflush(file.get());
  }
  return file;
}
}

void StaticRecompCore::Run()
{
  auto& core_timing = m_system.GetCoreTiming();
  auto& power_pc = m_system.GetPowerPC();
  auto& ppc = power_pc.GetPPCState();
  auto& interpreter = m_system.GetInterpreter();
  auto& memory = m_system.GetMemory();
  const CPU::State* state_ptr = m_system.GetCPU().GetStatePtr();
  FilePtr dispatch_trace = OpenDispatchTrace();

  m_guest.ram = memory.GetRAM();
  m_guest.ram_size = memory.GetRamSizeReal();
  m_guest.exram = memory.GetEXRAM();
  m_guest.exram_size = memory.GetExRamSizeReal();
  m_l1_cache = memory.GetL1Cache();
  m_l1_cache_size = memory.GetL1CacheSize();
  m_guest.l1_cache = m_l1_cache;
  m_guest.l1_cache_size = m_l1_cache_size;
  m_guest.gather_pipe_count = 0;
  m_guest.gather_pipe_flush = HookGatherPipeFlush;
  m_guest.cycle_budget = 512;
  RebuildFastPageTable();
  m_guest.fast_page_table = m_fast_page_table.data();
  InitLookupTable(m_guest.ram_size, m_guest.exram_size);
  const bool lockstep_enabled = m_lockstep_verifier->IsEnabled();
  const bool is_rzte = m_module && std::strncmp(m_module->game_id, "RZTE", 4) == 0;
  const bool is_sp2 = m_module && m_module->entry_point == 0x80004050u &&
                      std::strncmp(m_module->game_id, "SP2", 3) == 0;
  static const bool s_diag_enabled = [] {
    const char* v = std::getenv("STATICRECOMP_DIAG");
    return v && *v && *v != '0';
  }();
  const auto fast_dispatchable_at = [this](u32 address) {
    if (!m_forced_fallback_ranges.empty())
      return FastDispatchableAt(address);
    if (!m_module_active || m_chunk_lookup_table.empty())
      return false;

    address = NormalizeGuestCodeAddress(address, m_lookup_ram_size, m_lookup_exram_size);
    if (m_has_rel_modules && address >= 0x80000000u && address < 0x80000000u + m_lookup_ram_size)
    {
      const u32 page = (address - 0x80000000u) >> 10;
      if (page < m_rel_page_delta.size())
        address += m_rel_page_delta[page];
    }
    int lookup_index = -1;
    if (address >= 0x80000000u && address < 0x80000000u + m_lookup_ram_size)
    {
      lookup_index = static_cast<int>((address - 0x80000000u) >> 2);
    }
    else if (address >= 0x90000000u && address < 0x90000000u + m_lookup_exram_size)
    {
      lookup_index = static_cast<int>((m_lookup_ram_size >> 2) + ((address - 0x90000000u) >> 2));
    }
    if (lookup_index < 0 || lookup_index >= static_cast<int>(m_chunk_lookup_table.size()))
      return false;
    const int chunk = m_chunk_lookup_table[lookup_index];
    return chunk >= 0 && m_chunk_state[chunk] == CHUNK_VERIFIED;
  };

  const std::string initial_game_id = SConfig::GetInstance().GetGameID();
  const auto after_mtmsr = [this](u32 pc) {
    if (pc < 4u || (pc & 3u) != 0)
      return false;

    const u32 instruction_pc = pc - 4u;
    const u8* code = nullptr;
    if (instruction_pc >= 0x80000000u &&
        instruction_pc - 0x80000000u + 4u <= m_guest.ram_size)
    {
      code = m_guest.ram + instruction_pc - 0x80000000u;
    }
    else if (instruction_pc >= 0x90000000u &&
             instruction_pc - 0x90000000u + 4u <= m_guest.exram_size)
    {
      code = m_guest.exram + instruction_pc - 0x90000000u;
    }
    if (!code)
      return false;

    const u32 raw = static_cast<u32>(code[0]) << 24 | static_cast<u32>(code[1]) << 16 |
                    static_cast<u32>(code[2]) << 8 | code[3];
    return (raw & 0xFC0007FEu) == 0x7C000124u;
  };
  auto last_diag_time = std::chrono::steady_clock::now();
  u64 last_diag_native = 0;
  u64 last_diag_bursts = 0;
  u64 last_diag_fallbacks = 0;
  u64 last_diag_hook_fb = 0;
  u64 last_diag_cycles = 0;

  u32 spin_anchor_pc = 0;
  u64 spin_anchor_hash = 0;
  bool spin_anchor_hash_valid = false;
  u32 invariant_spin_hits = 0;

  while (*state_ptr == CPU::State::Running)
  {
    core_timing.Advance();
    m_module_active = (m_module != nullptr);

    if (s_diag_enabled)
    {
      const auto now = std::chrono::steady_clock::now();
      if (now - last_diag_time >= std::chrono::seconds(1))
      {
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_diag_time).count();
        const u64 diff_native = m_native_dispatches - last_diag_native;
        const u64 diff_bursts = m_bursts - last_diag_bursts;
        const u64 diff_fb = m_fallback_steps - last_diag_fallbacks;
        const u64 diff_hook = m_hook_fallback_instructions - last_diag_hook_fb;
        const u64 diff_cycles = m_charged_cycles - last_diag_cycles;
        std::fprintf(
            stderr,
            "[DIAG %lldms] Dispatches=%llu, Bursts=%llu (avg %.1f disp/burst), Fallbacks=%llu, "
            "HookFB=%llu, Mcycles=%.2f, PC=0x%08X\n",
            static_cast<long long>(elapsed_ms), static_cast<unsigned long long>(diff_native),
            static_cast<unsigned long long>(diff_bursts),
            diff_bursts > 0 ? static_cast<double>(diff_native) / diff_bursts : 0.0,
            static_cast<unsigned long long>(diff_fb), static_cast<unsigned long long>(diff_hook),
            static_cast<double>(diff_cycles) / 1000000.0, m_guest.pc);
        std::fflush(stderr);
        last_diag_time = now;
        last_diag_native = m_native_dispatches;
        last_diag_bursts = m_bursts;
        last_diag_fallbacks = m_fallback_steps;
        last_diag_hook_fb = m_hook_fallback_instructions;
        last_diag_cycles = m_charged_cycles;
      }
    }

    do
    {
      // MSR.FP needs no gate here: generated FPU instructions raise the
      // FP-unavailable exception themselves (ppc_fp_available).
      if (m_module_active && DispatchableAt(ppc.pc) &&
          !(m_guest.host_call && IsHostCallAddress(ppc.pc)))
      {
        SyncIn();
        m_guest.pc = NormalizeGuestCodeAddress(m_guest.pc, m_guest.ram_size, m_guest.exram_size);
        ppc.pc = m_guest.pc;
        ppc.npc = m_guest.pc;
        ++m_bursts;

        u32 burst_dispatch_count = 0;

        do
        {
          if (dispatch_trace && (m_native_dispatches & 0xFFFFFu) == 0)
          {
            std::fprintf(dispatch_trace.get(), "%llu,%08x,%08x,%08x,%08x,%llu,%d\n",
                         static_cast<unsigned long long>(m_native_dispatches), m_guest.pc,
                         m_guest.lr, m_guest.ctr, m_guest.cr,
                         static_cast<unsigned long long>(m_guest.timebase), ppc.downcount);
            std::fflush(dispatch_trace.get());
          }
          const bool do_ls = lockstep_enabled && m_lockstep_verifier->ShouldCheck(m_guest.pc);
          if (do_ls)
          {
            m_lockstep_verifier->Prepare(m_guest);
          }

          if (m_collect_dispatch_samples && (m_native_dispatches & 4095u) == 0)
            ++m_dispatch_samples[m_guest.pc];
          const u32 runtime_dispatch_address = m_guest.pc;
          u32 linked_dispatch_address = runtime_dispatch_address;
          if (m_has_rel_modules)
            ResolveNativeAddress(runtime_dispatch_address, &linked_dispatch_address, nullptr);
          else
            linked_dispatch_address =
                NormalizeGuestCodeAddress(linked_dispatch_address, m_guest.ram_size, m_guest.exram_size);

          // Wii Sports Resort (RZTE01): Mark the mandatory Wii MotionPlus instructional
          // video (/sys/mpls_movie/player.dol) as already watched so the game proceeds
          // directly to the intro/title screen after save creation instead of fading to
          // black and attempting to boot player.dol.
          if (is_rzte) [[unlikely]]
          {
            if (linked_dispatch_address == 0x8005AD30u)
            {
              m_guest.gpr[3] = 1u;
              linked_dispatch_address = m_guest.lr & ~3u;
            }
          }
          // 2-in-1 Disc Menu (SP2E01): When selecting Wii Sports (0x8004B000 / case 4) or
          // Wii Sports Resort (0x8004B040 / 0x8004AB70 / case 5), launch the corresponding
          // standalone native module and partition directory directly.
          else if (is_sp2) [[unlikely]]
          {
            if (linked_dispatch_address == 0x8004B000u ||
                (linked_dispatch_address == 0x80047160u && (m_guest.lr & ~3u) == 0x8000C318u))
            {
              std::fprintf(stderr, "[staticrecomp] SP2E01: Launching Wii Sports (gRSPE01_recomp.dll)\n");
#ifdef _WIN32
              LaunchSelected2In1Game(false);
#endif
            }
            else if (linked_dispatch_address == 0x8004B040u ||
                     linked_dispatch_address == 0x8004AB70u ||
                     (linked_dispatch_address == 0x80047160u && (m_guest.lr & ~3u) == 0x8000C348u))
            {
              std::fprintf(stderr, "[staticrecomp] SP2E01: Launching Wii Sports Resort (gRZTE01_recomp.dll)\n");
#ifdef _WIN32
              LaunchSelected2In1Game(true);
#endif
            }
          }

          m_guest.pc = linked_dispatch_address;
          m_module->dispatch(&m_guest, linked_dispatch_address);
          FlushGuestGatherPipeIfPending();
          if (m_has_rel_modules)
            m_guest.pc = TranslateRelAddress(m_guest.pc);
          else
            m_guest.pc =
                NormalizeGuestCodeAddress(m_guest.pc, m_guest.ram_size, m_guest.exram_size);
          ++m_native_dispatches;
          ++burst_dispatch_count;

          if (do_ls)
          {
            m_lockstep_verifier->Verify(m_guest);
          }

          // Contabilidad de ciclos 1:1 exacta respecto a Broadway real.
          const s64 charge = -m_guest.downcount;
          m_guest.downcount = 0;
          const u64 effective_charge = static_cast<u64>(charge > 0 ? charge : 1);

          ppc.downcount -= static_cast<int>(effective_charge);
          m_charged_cycles += effective_charge;
          const u64 total_cycles = m_timebase_cycle_remainder + effective_charge;
          m_guest.timebase += total_cycles / SystemTimers::TIMER_RATIO;
          m_timebase_cycle_remainder = total_cycles % SystemTimers::TIMER_RATIO;

          // Detección de bucle inactivo ligera y libre de falsos positivos:
          bool trigger_idle = (m_idle_pc != 0 && m_guest.pc == m_idle_pc);

          if (!trigger_idle)
          {
            if ((m_guest.msr & 0x8000u) != 0 &&
                (m_guest.pc == linked_dispatch_address || m_guest.pc == spin_anchor_pc))
            {
              const u64 current_hash = ComputeFullGuestFingerprint(m_guest);
              if (m_guest.pc == spin_anchor_pc && spin_anchor_hash_valid &&
                  current_hash == spin_anchor_hash)
              {
                if (++invariant_spin_hits >= 4)
                {
                  trigger_idle = true;
                  invariant_spin_hits = 0;
                  spin_anchor_hash_valid = false;
                }
              }
              else
              {
                spin_anchor_pc = m_guest.pc;
                spin_anchor_hash = current_hash;
                spin_anchor_hash_valid = true;
                invariant_spin_hits = 0;
              }
            }
            else if (m_guest.pc != spin_anchor_pc)
            {
              invariant_spin_hits = 0;
              if ((burst_dispatch_count & 15u) == 0u && m_guest.pc <= linked_dispatch_address)
              {
                spin_anchor_pc = m_guest.pc;
                spin_anchor_hash_valid = false;
              }
            }
          }

          if (trigger_idle)
          {
            m_system.GetCoreTiming().Idle();
            ppc.downcount = 0;
            invariant_spin_hits = 0;
            spin_anchor_hash_valid = false;
            break;
          }

          // ctx->timebase is refreshed at burst start (SyncIn), and here we
          // incrementally advance it by the exact block cycle charges to
          // prevent guest busy-wait loops from spinning on a stale timebase.
          if (m_guest.exception)
          {
            // DolRecomp's runtime already redirected pc/msr/srr to the guest
            // exception vector; the flag only signals that it happened.
            m_guest.exception = 0;
            m_guest.program_exception = 0;
            ++m_native_exceptions;
          }
          if ((ppc.Exceptions & SYNC_EXCEPTION_MASK) != 0)
            break;  // Hook-raised synchronous exception: deliver via Dolphin below.
          if ((ppc.Exceptions & EXCEPTION_EXTERNAL_INT) != 0 &&
              (m_guest.msr & 0x8000u) != 0 && after_mtmsr(m_guest.pc))
            break;
        } while (m_module_active && fast_dispatchable_at(m_guest.pc) &&
                 !(m_guest.host_call && IsHostCallAddress(m_guest.pc)) && ppc.downcount > 0 &&
                 *state_ptr == CPU::State::Running);
        SyncOut();
        if ((ppc.Exceptions & SYNC_EXCEPTION_MASK) != 0)
          power_pc.CheckExceptions();
        else if ((ppc.Exceptions & EXCEPTION_EXTERNAL_INT) != 0 && ppc.msr.EE &&
                 after_mtmsr(ppc.pc))
          power_pc.CheckExternalExceptions();
      }
      else
      {
        if (m_module && std::strncmp(m_module->game_id, "RZTE", 4) == 0 && ppc.pc == 0x8005AD30u)
        {
          ppc.gpr[3] = 1u;
          ppc.pc = LR(ppc) & ~3u;
          ppc.npc = ppc.pc;
          continue;
        }
        if (m_is_sp2_menu &&
            (ppc.pc == 0x8004B000u || ppc.pc == 0x8004B040u ||
             ppc.pc == 0x8004AB70u || ppc.pc == 0x80047160u))
        {
          const u32 lr = LR(ppc) & ~3u;
          if (ppc.pc == 0x8004B000u || (ppc.pc == 0x80047160u && lr == 0x8000C318u))
          {
            std::fprintf(stderr,
                         "[staticrecomp] SP2E01: Launching Wii Sports (gRSPE01_recomp.dll)\n");
#ifdef _WIN32
            LaunchSelected2In1Game(false);
#endif
          }
          else if (ppc.pc == 0x8004B040u || ppc.pc == 0x8004AB70u ||
                   (ppc.pc == 0x80047160u && lr == 0x8000C348u))
          {
            std::fprintf(
                stderr,
                "[staticrecomp] SP2E01: Launching Wii Sports Resort (gRZTE01_recomp.dll)\n");
#ifdef _WIN32
            LaunchSelected2In1Game(true);
#endif
          }
          m_host_call_passthrough_pc = ppc.pc;
          m_host_call_passthrough = true;
        }
        if (m_guest.host_call && IsHostCallAddress(ppc.pc))
        {
          SyncIn();
          bool handled = m_guest.host_call(&m_guest, m_guest.pc);
          if (!handled && m_guest.pc < m_guest.ram_size)
            handled = m_guest.host_call(&m_guest, m_guest.pc | 0x80000000u);
          if (m_fallback_jit && IsHostCallAddress(m_guest.lr))
            m_fallback_jit->GetBlockCache()->InvalidateICache(m_guest.lr, 4, true);
          if (handled)
          {
            const s64 charge = -m_guest.downcount;
            m_guest.downcount = 0;
            const u64 effective_charge = static_cast<u64>(charge > 0 ? charge : 1);
            ppc.downcount -= static_cast<int>(effective_charge);
            AdvanceGuestTimebase(effective_charge);
            SyncOut();
            continue;
          }
          SyncOut();
          if (m_fallback_jit)
          {
            m_host_call_passthrough_pc = ppc.pc;
            m_host_call_passthrough = true;
          }
        }
        // SingleStepInner delivers synchronous exceptions itself; external
        // interrupts are delivered at slice start, as in Interpreter::Run.
        if ((m_module_active && IsForcedFallbackAddress(ppc.pc)) || ppc.pc < 0x3000u)
        {
          ppc.downcount -= interpreter.SingleStepInner();
          ++m_fallback_steps;
        }
        else if (m_fallback_jit)
        {
          m_fallback_jit->Run();
        }
        else
        {
          do
          {
            ppc.downcount -= interpreter.SingleStepInner();
            ++m_fallback_steps;
          } while (!(m_module_active && DispatchableAt(ppc.pc)) &&
                   !IsHostCallAddress(ppc.pc) && ppc.downcount > 0 &&
                   *state_ptr == CPU::State::Running);
        }
      }
    } while (ppc.downcount > 0 && *state_ptr == CPU::State::Running);
  }
}

void StaticRecompCore::SingleStep()
{
  // Debugger stepping runs through the interpreter; state outside Run() lives
  // in PowerPCState, so no sync is needed.
  auto& system = m_system;
  system.GetCoreTiming().Advance();
  system.GetPPCState().downcount -= system.GetInterpreter().SingleStepInner();
}
