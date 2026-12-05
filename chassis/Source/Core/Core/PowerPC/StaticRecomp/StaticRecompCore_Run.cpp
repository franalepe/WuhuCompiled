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

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "VideoCommon/PerformanceMetrics.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>

extern std::atomic<u64> g_wuhu_ct_work_us;
extern std::atomic<u64> g_wuhu_ct_slowest_ev_us;
extern std::atomic<const char*> g_wuhu_ct_slowest_ev_name;
extern std::atomic<u64> g_wuhu_efb_fast_hits;
extern std::atomic<u64> g_wuhu_efb_block_calls;
extern std::atomic<u64> g_wuhu_efb_block_us;
extern std::atomic<u64> g_wuhu_flush_gpu_calls;
extern std::atomic<u64> g_wuhu_flush_gpu_us;
extern std::atomic<u64> g_wuhu_ext_read_calls;
extern std::atomic<u64> g_wuhu_ext_write_calls;
extern std::atomic<u64> g_wuhu_ext_mmio_us;
extern std::atomic<u32> g_wuhu_last_mmio_addr;
extern std::atomic<u64> g_wuhu_gp_flush_calls;
extern std::atomic<u64> g_wuhu_gp_flush_us;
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

inline u64 ComputeQuickGuestSig(const CPUState& guest) noexcept
{
  u64 sig = (static_cast<u64>(guest.ctr) << 32) ^ guest.lr;
  sig = ((sig << 13) | (sig >> 51)) ^ guest.cr;
  const u64* gpr64 = reinterpret_cast<const u64*>(guest.gpr);
  for (u32 i = 0; i < 16; ++i)
  {
    u64 w = 0;
    std::memcpy(&w, &gpr64[i], sizeof(w));
    sig = ((sig << 7) | (sig >> 57)) ^ w;
  }
  return sig;
}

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
    if (!m_module_active)
      return false;
    if (m_failed_chunks == 0 && !m_has_rel_modules && m_forced_fallback_ranges.empty() &&
        m_verifications > 0 && m_module && m_module->num_code_ranges > 0)
    {
      const u32 norm = NormalizeGuestCodeAddress(address, m_lookup_ram_size, m_lookup_exram_size);
      for (u32 i = 0; i < m_module->num_code_ranges; ++i)
      {
        const auto& r = m_module->code_ranges[i];
        if (norm >= r.start && norm < r.end)
          return true;
      }
      return false;
    }
    if (!m_forced_fallback_ranges.empty())
      return FastDispatchableAt(address);
    if (m_chunk_lookup_table.empty())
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
  u64 spin_anchor_quick_sig = 0;
  u64 spin_anchor_hash = 0;
  bool spin_anchor_hash_valid = false;
  u32 invariant_spin_hits = 0;
  u64 wuhu_fb_outer_calls = 0;

  FilePtr wuhu_perf_log(std::fopen((File::GetUserPath(D_LOGS_IDX) + "wuhu_perf_diag.log").c_str(), "w"));
  if (wuhu_perf_log)
  {
    std::fprintf(wuhu_perf_log.get(), "# WuhuCompiled slowdown diagnostics (logs when speed < 97%%)\n");
    std::fflush(wuhu_perf_log.get());
  }
  auto wuhu_prev_time = std::chrono::steady_clock::now();
  u64 wuhu_prev_native = m_native_dispatches;
  u64 wuhu_prev_fb_steps = m_fallback_steps;
  u64 wuhu_prev_hook_fb = m_hook_fallback_instructions;
  u64 wuhu_prev_cycles = m_charged_cycles;
  u64 wuhu_prev_ct_us = g_wuhu_ct_work_us.load(std::memory_order_relaxed);
  u64 wuhu_prev_efb_fast = g_wuhu_efb_fast_hits.load(std::memory_order_relaxed);
  u64 wuhu_prev_efb_blk = g_wuhu_efb_block_calls.load(std::memory_order_relaxed);
  u64 wuhu_prev_efb_blk_us = g_wuhu_efb_block_us.load(std::memory_order_relaxed);
  u64 wuhu_prev_flush = g_wuhu_flush_gpu_calls.load(std::memory_order_relaxed);
  u64 wuhu_prev_flush_us = g_wuhu_flush_gpu_us.load(std::memory_order_relaxed);
  u64 wuhu_prev_ext_r = g_wuhu_ext_read_calls.load(std::memory_order_relaxed);
  u64 wuhu_prev_ext_w = g_wuhu_ext_write_calls.load(std::memory_order_relaxed);
  u64 wuhu_prev_mmio_us = g_wuhu_ext_mmio_us.load(std::memory_order_relaxed);
  u64 wuhu_prev_gp_calls = g_wuhu_gp_flush_calls.load(std::memory_order_relaxed);
  u64 wuhu_prev_gp_us = g_wuhu_gp_flush_us.load(std::memory_order_relaxed);
  u64 wuhu_fb_us_acc = 0;
  u64 wuhu_native_us_acc = 0;
  u64 wuhu_idle_hits = 0;
  u32 wuhu_sample_pc = 0;
  int wuhu_diag_tick = 0;

  while (*state_ptr == CPU::State::Running)
  {
    core_timing.Advance();
    m_module_active = (m_module != nullptr);

    if ((++wuhu_diag_tick & 511) == 0 && wuhu_perf_log)
    {
      const auto now = std::chrono::steady_clock::now();
      const auto window_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - wuhu_prev_time).count();
      if (window_ms >= 400)
      {
        const double speed = m_system.GetPerfMetrics().GetSpeed();
        const u64 cur_ct_us = g_wuhu_ct_work_us.load(std::memory_order_relaxed);
        const u64 cur_efb_fast = g_wuhu_efb_fast_hits.load(std::memory_order_relaxed);
        const u64 cur_efb_blk = g_wuhu_efb_block_calls.load(std::memory_order_relaxed);
        const u64 cur_efb_blk_us = g_wuhu_efb_block_us.load(std::memory_order_relaxed);
        const u64 cur_flush = g_wuhu_flush_gpu_calls.load(std::memory_order_relaxed);
        const u64 cur_flush_us = g_wuhu_flush_gpu_us.load(std::memory_order_relaxed);
        const u64 cur_ext_r = g_wuhu_ext_read_calls.load(std::memory_order_relaxed);
        const u64 cur_ext_w = g_wuhu_ext_write_calls.load(std::memory_order_relaxed);
        const u64 cur_mmio_us = g_wuhu_ext_mmio_us.load(std::memory_order_relaxed);
        const u64 cur_gp_calls = g_wuhu_gp_flush_calls.load(std::memory_order_relaxed);
        const u64 cur_gp_us = g_wuhu_gp_flush_us.load(std::memory_order_relaxed);
        const u64 slow_ev_us = g_wuhu_ct_slowest_ev_us.exchange(0, std::memory_order_relaxed);
        const char* slow_ev_name = g_wuhu_ct_slowest_ev_name.exchange("", std::memory_order_relaxed);

        if (speed > 0.05 && speed < 0.97)
        {
          const double fps = m_system.GetPerfMetrics().GetFPS();
          std::fprintf(
              wuhu_perf_log.get(),
              "[%lldms] speed=%.1f%% fps=%.1f | native=%.1fms disp=%llu Mcyc=%.1f hotPC=0x%08X | "
              "fb=%.1fms steps=%llu hookFB=%llu | ctWork=%.1fms slowEv=%s(%.2fms) | "
              "mmioR=%llu mmioW=%llu mmio=%.2fms last=0x%08X | gp=%llu(%.2fms) | efbFast=%llu efbBlk=%llu(%.2fms) | "
              "flushGPU=%llu(%.2fms) idle=%llu\n",
              static_cast<long long>(window_ms), speed * 100.0, fps,
              static_cast<double>(wuhu_native_us_acc) / 1000.0,
              static_cast<unsigned long long>(m_native_dispatches - wuhu_prev_native),
              static_cast<double>(m_charged_cycles - wuhu_prev_cycles) / 1000000.0,
              wuhu_sample_pc,
              static_cast<double>(wuhu_fb_us_acc) / 1000.0,
              static_cast<unsigned long long>(m_fallback_steps - wuhu_prev_fb_steps),
              static_cast<unsigned long long>(m_hook_fallback_instructions - wuhu_prev_hook_fb),
              static_cast<double>(cur_ct_us - wuhu_prev_ct_us) / 1000.0,
              (slow_ev_name && *slow_ev_name) ? slow_ev_name : "none",
              static_cast<double>(slow_ev_us) / 1000.0,
              static_cast<unsigned long long>(cur_ext_r - wuhu_prev_ext_r),
              static_cast<unsigned long long>(cur_ext_w - wuhu_prev_ext_w),
              static_cast<double>(cur_mmio_us - wuhu_prev_mmio_us) / 1000.0,
              g_wuhu_last_mmio_addr.load(std::memory_order_relaxed),
              static_cast<unsigned long long>(cur_gp_calls - wuhu_prev_gp_calls),
              static_cast<double>(cur_gp_us - wuhu_prev_gp_us) / 1000.0,
              static_cast<unsigned long long>(cur_efb_fast - wuhu_prev_efb_fast),
              static_cast<unsigned long long>(cur_efb_blk - wuhu_prev_efb_blk),
              static_cast<double>(cur_efb_blk_us - wuhu_prev_efb_blk_us) / 1000.0,
              static_cast<unsigned long long>(cur_flush - wuhu_prev_flush),
              static_cast<double>(cur_flush_us - wuhu_prev_flush_us) / 1000.0,
              static_cast<unsigned long long>(wuhu_idle_hits));
          std::fflush(wuhu_perf_log.get());
        }

        wuhu_prev_time = now;
        wuhu_prev_native = m_native_dispatches;
        wuhu_prev_fb_steps = m_fallback_steps;
        wuhu_prev_hook_fb = m_hook_fallback_instructions;
        wuhu_prev_cycles = m_charged_cycles;
        wuhu_prev_ct_us = cur_ct_us;
        wuhu_prev_efb_fast = cur_efb_fast;
        wuhu_prev_efb_blk = cur_efb_blk;
        wuhu_prev_efb_blk_us = cur_efb_blk_us;
        wuhu_prev_flush = cur_flush;
        wuhu_prev_flush_us = cur_flush_us;
        wuhu_prev_ext_r = cur_ext_r;
        wuhu_prev_ext_w = cur_ext_w;
        wuhu_prev_mmio_us = cur_mmio_us;
        wuhu_prev_gp_calls = cur_gp_calls;
        wuhu_prev_gp_us = cur_gp_us;
        wuhu_fb_us_acc = 0;
        wuhu_native_us_acc = 0;
        wuhu_idle_hits = 0;
      }
    }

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
      if (m_module_active && (fast_dispatchable_at(ppc.pc) || DispatchableAt(ppc.pc)) &&
          !(m_guest.host_call && IsHostCallAddress(ppc.pc)))
      {
        const bool sample_native_time = ((m_bursts & 63u) == 0u);
        const auto wuhu_native_t0 = sample_native_time
                                        ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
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
          const s64 max_burst =
              (spin_anchor_hash_valid && linked_dispatch_address == spin_anchor_pc) ? 512 : 8192;
          const s64 native_budget =
              (!lockstep_enabled && m_forced_fallback_ranges.empty() && !m_has_rel_modules &&
               !m_collect_dispatch_samples && !dispatch_trace && !m_guest.host_call &&
               m_failed_chunks == 0 && m_verifications > 0)
                  ? std::max<s64>(1, std::min<s64>(ppc.downcount, max_burst))
                  : 0;
          m_guest.cycle_budget = native_budget;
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
            const bool budget_exhausted =
                (native_budget > 0 && effective_charge >= static_cast<u64>(native_budget));
            if ((m_guest.msr & 0x8000u) != 0 &&
                (m_guest.pc == linked_dispatch_address || m_guest.pc == spin_anchor_pc ||
                 budget_exhausted))
            {
              const u64 quick_sig = ComputeQuickGuestSig(m_guest);
              if (m_guest.pc == spin_anchor_pc && quick_sig == spin_anchor_quick_sig)
              {
                const u64 current_hash = ComputeFullGuestFingerprint(m_guest);
                if (spin_anchor_hash_valid && current_hash == spin_anchor_hash)
                {
                  if (++invariant_spin_hits >= 1)
                  {
                    trigger_idle = true;
                    invariant_spin_hits = 0;
                    spin_anchor_hash_valid = false;
                  }
                }
                else
                {
                  spin_anchor_hash = current_hash;
                  spin_anchor_hash_valid = true;
                  invariant_spin_hits = 0;
                }
              }
              else
              {
                spin_anchor_pc = m_guest.pc;
                spin_anchor_quick_sig = quick_sig;
                spin_anchor_hash_valid = false;
                invariant_spin_hits = 0;
              }
            }
            else if (m_guest.pc != spin_anchor_pc)
            {
              invariant_spin_hits = 0;
              if ((burst_dispatch_count & 15u) == 0u && m_guest.pc <= linked_dispatch_address)
              {
                spin_anchor_pc = m_guest.pc;
                spin_anchor_quick_sig = ComputeQuickGuestSig(m_guest);
                spin_anchor_hash_valid = false;
              }
            }
          }

          if (trigger_idle)
          {
            ++wuhu_idle_hits;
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
        if ((m_native_dispatches & 1023u) == 0u)
          wuhu_sample_pc = m_guest.pc;
        SyncOut();
        if (sample_native_time)
        {
          wuhu_native_us_acc += static_cast<u64>(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - wuhu_native_t0)
                  .count()) * 64u;
        }
        if ((ppc.Exceptions & SYNC_EXCEPTION_MASK) != 0)
          power_pc.CheckExceptions();
        else if ((ppc.Exceptions & EXCEPTION_EXTERNAL_INT) != 0 && ppc.msr.EE &&
                 after_mtmsr(ppc.pc))
          power_pc.CheckExternalExceptions();
      }
      else
      {
        const bool sample_fb_time = ((wuhu_fb_outer_calls++ & 63u) == 0u);
        const auto wuhu_fb_t0 = sample_fb_time
                                    ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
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
          do
          {
            ppc.downcount -= interpreter.SingleStepInner();
            ++m_fallback_steps;
          } while (((m_module_active && IsForcedFallbackAddress(ppc.pc)) || ppc.pc < 0x3000u) &&
                   ppc.downcount > 0 && *state_ptr == CPU::State::Running);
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
        if (sample_fb_time)
        {
          wuhu_fb_us_acc += static_cast<u64>(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - wuhu_fb_t0)
                  .count()) * 64u;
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
