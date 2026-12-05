#include "frontend_config.hpp"
#include "dol_patch.hpp"
#include "launcher_savestates.hpp"
#include "moderngekko/game.hpp"
#include "netplay_session.hpp"

#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"
#include "Common/HttpRequest.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#endif

namespace fs = std::filesystem;

namespace
{
#ifndef MODERNGEKKO_FRONTEND_NAME
#define MODERNGEKKO_FRONTEND_NAME "WuhuCompiled"
#endif

#ifndef MODERNGEKKO_RUNNER_FILENAME
#define MODERNGEKKO_RUNNER_FILENAME "moderngekko-run"
#endif

#ifndef MODERNGEKKO_USER_DIRECTORY_NAME
#define MODERNGEKKO_USER_DIRECTORY_NAME "moderngekko"
#endif

constexpr float kPi = 3.14159265358979323846f;

// Wii Console Porcelain & Cyan Palette
constexpr ImU32 kColBgTop = IM_COL32(244, 248, 252, 255);
constexpr ImU32 kColBgBot = IM_COL32(226, 234, 243, 255);
constexpr ImU32 kColStripe = IM_COL32(180, 196, 214, 20);
constexpr ImU32 kColCyan = IM_COL32(0, 154, 199, 255);
constexpr ImU32 kColCyanGlow = IM_COL32(43, 186, 236, 255);
constexpr ImU32 kColSlate = IM_COL32(44, 56, 70, 255);
constexpr ImU32 kColSlateSoft = IM_COL32(106, 122, 140, 255);
constexpr ImU32 kColBezel = IM_COL32(198, 210, 224, 255);
constexpr ImU32 kColCardBg = IM_COL32(252, 254, 255, 255);
constexpr ImU32 kColReady = IM_COL32(22, 163, 94, 255);
constexpr ImU32 kColWarn = IM_COL32(217, 119, 6, 255);

struct ExtractionState
{
  std::atomic<bool> running{false};
  std::atomic<unsigned> completed{0};
  std::atomic<unsigned> total{1};
  std::mutex mutex;
  std::string status;
  std::string error;
  std::optional<fs::path> finished_game;
};

struct DialogState
{
  std::mutex mutex;
  std::optional<fs::path> selected;
  std::string error;
};

struct ControllerOption
{
  std::string label;
  std::string device;
};

struct LanguageOption
{
  const char* label;
  std::uint8_t sysconf_id;
};

constexpr std::array<LanguageOption, 3> GAME_LANGUAGES = {{
    {"Español (Latinoamérica / España)", 4},
    {"English (Inglés)", 1},
    {"Français (Francés)", 3},
}};

struct AntiAliasingOption
{
  const char* label;
  int msaa;
  bool ssaa;
};

constexpr std::array<AntiAliasingOption, 5> AA_OPTIONS = {{
    {"Desactivado (1x — Máximo Rendimiento)", 1, false},
    {"MSAA 2x (Bordes Suaves — Ligero)", 2, false},
    {"MSAA 4x (Calidad Alta — Recomendado)", 4, false},
    {"MSAA 8x (Calidad Ultra)", 8, false},
    {"SSAA 4x (Super-Sampling Completo)", 4, true},
}};

struct AnisotropyOption
{
  const char* label;
  int shift_val;
};

constexpr std::array<AnisotropyOption, 5> ANISO_OPTIONS = {{
    {"1x (Original Wii)", 0},
    {"2x Anisotrópico", 1},
    {"4x Anisotrópico", 2},
    {"8x Anisotrópico", 3},
    {"16x Anisotrópico Ultra (Recomendado)", 4},
}};

struct FpsTargetOption
{
  const char* label;
  const char* short_tag;
  int interp_target_hz;
};

constexpr std::array<FpsTargetOption, 6> FPS_OPTIONS = {{
    {"60 FPS Nativo (Original)", "60 FPS", 0},
    {"Auto (Hz del Monitor)", "Auto Hz", -1},
    {"90 FPS (Interpolado)", "90 FPS", 90},
    {"120 FPS (Interpolado)", "120 FPS", 120},
    {"144 FPS (Interpolado)", "144 FPS", 144},
    {"Ilimitado (Interpolado)", "Ilimitado", 999},
}};

struct AdvancedGfxSettings
{
  int aa_index = 2;
  int aniso_index = 4;
  int fps_mode_index = 0;
  bool vsync = false;
  bool preload_shaders = true;
};

struct BundledGameTarget
{
  const char* id;
  const char* folder_name;
  const char* dll_name;
  const char* card_title;
  const char* subtitle;
  const char* tag_code;
  const char* window_title;
  ImVec4 accent_color;
};

constexpr std::array<BundledGameTarget, 3> BUNDLED_GAMES = {{
    {
        "RSPE01",
        "wii_sports",
        "gRSPE01_recomp.dll",
        "Wii Sports",
        "5 deportes clásicos • Arranque directo",
        "RSPE01",
        "WuhuCompiled — Wii Sports [RSPE01]",
        ImVec4(0.06f, 0.62f, 0.86f, 1.0f),
    },
    {
        "RZTE01",
        "wii_sports_resort",
        "gRZTE01_recomp.dll",
        "Wii Sports Resort",
        "12 deportes en Isla Wuhu • MotionPlus",
        "RZTE01",
        "WuhuCompiled — Wii Sports Resort [RZTE01]",
        ImVec4(0.00f, 0.56f, 0.82f, 1.0f),
    },
    {
        "SP2E01",
        "sp2e01",
        "gSP2E01_recomp.dll",
        "Canal 2-en-1",
        "Selector original de disco Wii",
        "SP2E01",
        "WuhuCompiled — Menú 2-en-1 Oficial [SP2E01]",
        ImVec4(0.18f, 0.52f, 0.78f, 1.0f),
    },
}};

// ============================================================================
// Persistent Launcher UI Preferences (Music track, mute state, volume)
// ============================================================================
struct LauncherAudioSettings
{
  bool muted = false;
  float volume = 0.36f;
  int track_index = 0;
};

LauncherAudioSettings LoadLauncherAudioSettings(const fs::path& user_directory)
{
  LauncherAudioSettings s;
  std::ifstream in(user_directory / "Config" / "launcher_ui.ini");
  if (!in)
    return s;
  std::string line;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.starts_with("music_muted ="))
      s.muted = (line.find("True") != std::string::npos || line.find("true") != std::string::npos ||
                 line.find('1') != std::string::npos);
    else if (line.starts_with("music_volume ="))
      s.volume = std::clamp(static_cast<float>(std::atof(line.c_str() + 14)), 0.0f, 1.0f);
    else if (line.starts_with("music_track ="))
      s.track_index = std::clamp(std::atoi(line.c_str() + 13), 0, 3);
  }
  return s;
}

void SaveLauncherAudioSettings(const fs::path& user_directory, const LauncherAudioSettings& s)
{
  std::error_code ec;
  fs::create_directories(user_directory / "Config", ec);
  std::ofstream out(user_directory / "Config" / "launcher_ui.ini", std::ios::trunc);
  if (!out)
    return;
  out << "[LauncherAudio]\n"
      << "music_muted = " << (s.muted ? "True" : "False") << '\n'
      << "music_volume = " << s.volume << '\n'
      << "music_track = " << s.track_index << '\n';
}

// ============================================================================
// Big-Endian Helpers + Native Wii BRSTM Decoder + Menu SFX Synth
// ============================================================================
inline std::uint16_t ReadBE16(const std::uint8_t* p)
{
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

inline std::int16_t ReadBE16S(const std::uint8_t* p)
{
  return static_cast<std::int16_t>(ReadBE16(p));
}

inline std::uint32_t ReadBE32(const std::uint8_t* p)
{
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

struct DecodedTrack
{
  std::vector<float> stereo_48k; // interleaved L, R at 48000 Hz
  std::uint32_t total_frames = 0;
  std::uint32_t loop_start_frame = 0;
  bool loops = true;
  bool is_real_brstm = false;
};

struct BrstmTrackSpec
{
  const char* short_name;
  const char* display_name;
  const char* relative_path;
};

constexpr std::array<BrstmTrackSpec, 4> BGM_TRACKS = {{
    {"Menú Wii", "Selector 2-en-1 (Menú Wii)", "sp2e01/files/Sound/stream/BGM_launcher.brstm"},
    {"Isla Wuhu", "Isla Wuhu — Selección", "sp2e01/files/US/sys/resort/Sound/Static/stream/STM_SELECT_01.brstm"},
    {"Wii Sports", "Wii Sports — Tema Principal", "sp2e01/files/US/sys/sports/Sound/RPSportsCommon/stream/RP_SportsCommon_Bgm_Title.t.32.c4.brstm"},
    {"Resort", "Wii Sports Resort — Título", "sp2e01/files/US/sys/resort/Sound/Static/stream/wisp2_title.ry.32.brstm"},
}};

bool DecodeBrstmFile(const fs::path& path, DecodedTrack* out)
{
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    return false;
  const std::streamsize file_size_ss = in.tellg();
  if (file_size_ss < 0x80)
    return false;
  const std::size_t file_size = static_cast<std::size_t>(file_size_ss);
  std::vector<std::uint8_t> data(file_size);
  in.seekg(0);
  if (!in.read(reinterpret_cast<char*>(data.data()), file_size_ss))
    return false;

  if (std::string_view(reinterpret_cast<const char*>(data.data()), 4) != "RSTM")
    return false;

  const std::uint32_t head_off = ReadBE32(data.data() + 0x10);
  if (head_off + 0x40 > file_size ||
      std::string_view(reinterpret_cast<const char*>(data.data() + head_off), 4) != "HEAD")
    return false;

  const std::uint32_t p1 = ReadBE32(data.data() + head_off + 0x0C);
  const std::uint32_t p3 = ReadBE32(data.data() + head_off + 0x1C);
  const std::size_t d1 = static_cast<std::size_t>(head_off) + 8u + p1;
  const std::size_t d3 = static_cast<std::size_t>(head_off) + 8u + p3;
  if (d1 + 44 > file_size || d3 + 12 > file_size)
    return false;

  const std::uint8_t codec = data[d1 + 0];
  const std::uint8_t loop_flag = data[d1 + 1];
  const std::uint8_t channels = data[d1 + 2];
  const std::uint16_t sample_rate = ReadBE16(data.data() + d1 + 4);
  const std::uint32_t loop_start = ReadBE32(data.data() + d1 + 8);
  const std::uint32_t num_samples = ReadBE32(data.data() + d1 + 12);
  const std::uint32_t audio_off = ReadBE32(data.data() + d1 + 16);
  const std::uint32_t num_blocks = ReadBE32(data.data() + d1 + 20);
  const std::uint32_t block_size = ReadBE32(data.data() + d1 + 24);
  const std::uint32_t block_samples = ReadBE32(data.data() + d1 + 28);
  const std::uint32_t last_block_samples = ReadBE32(data.data() + d1 + 36);
  const std::uint32_t last_block_padded = ReadBE32(data.data() + d1 + 40);

  if ((codec != 1 && codec != 2) || channels == 0 || sample_rate == 0 || num_samples == 0 ||
      num_blocks == 0)
    return false;

  const int out_ch = channels >= 2 ? 2 : 1;
  std::array<std::array<std::int16_t, 16>, 2> coefs{};
  std::array<std::int32_t, 2> yn1{};
  std::array<std::int32_t, 2> yn2{};

  if (codec == 2)
  {
    for (int c = 0; c < out_ch; ++c)
    {
      const std::size_t ref_pos = d3 + 4u + static_cast<std::size_t>(c) * 8u + 4u;
      if (ref_pos + 4 > file_size)
        return false;
      const std::uint32_t ch_ref = ReadBE32(data.data() + ref_pos);
      const std::size_t ch_info = static_cast<std::size_t>(head_off) + 8u + ch_ref;
      if (ch_info + 8 > file_size)
        return false;
      const std::uint32_t coef_ref = ReadBE32(data.data() + ch_info + 4u);
      const std::size_t adpcm_off = static_cast<std::size_t>(head_off) + 8u + coef_ref;
      if (adpcm_off + 40 > file_size)
        return false;
      for (int k = 0; k < 16; ++k)
        coefs[c][k] = ReadBE16S(data.data() + adpcm_off + static_cast<std::size_t>(k) * 2u);
      yn1[c] = ReadBE16S(data.data() + adpcm_off + 36);
      yn2[c] = ReadBE16S(data.data() + adpcm_off + 38);
    }
  }

  std::vector<float> src_stereo(static_cast<std::size_t>(num_samples) * 2u, 0.0f);
  std::uint32_t written = 0;

  for (std::uint32_t blk = 0; blk < num_blocks && written < num_samples; ++blk)
  {
    const bool is_last = (blk + 1 == num_blocks);
    const std::uint32_t take =
        std::min(num_samples - written, is_last ? last_block_samples : block_samples);
    const std::uint32_t stride = is_last ? last_block_padded : block_size;
    const std::size_t blk_base =
        static_cast<std::size_t>(audio_off) +
        static_cast<std::size_t>(blk) * static_cast<std::size_t>(channels) * block_size;

    for (int c = 0; c < out_ch; ++c)
    {
      std::size_t pos = blk_base + static_cast<std::size_t>(c) * stride;
      if (pos >= file_size)
        break;
      std::uint32_t produced = 0;

      if (codec == 1)
      {
        while (produced < take && pos + 2 <= file_size)
        {
          const float sample = static_cast<float>(ReadBE16S(data.data() + pos)) / 32768.0f;
          src_stereo[static_cast<std::size_t>(written + produced) * 2u + c] = sample;
          pos += 2;
          ++produced;
        }
      }
      else
      {
        while (produced < take && pos + 8 <= file_size)
        {
          const std::uint8_t hdr = data[pos];
          const std::int32_t scale = 1 << (hdr & 0x0F);
          const int idx = (hdr >> 4) & 7;
          const std::int32_t c1 = coefs[c][idx * 2];
          const std::int32_t c2 = coefs[c][idx * 2 + 1];

          for (int i = 0; i < 14 && produced < take; ++i)
          {
            const std::uint8_t byte = data[pos + 1u + static_cast<std::size_t>(i >> 1)];
            std::int32_t nib = (i & 1) == 0 ? (byte >> 4) : (byte & 0x0F);
            if (nib >= 8)
              nib -= 16;
            std::int32_t s =
                (((nib * scale) << 11) + 1024 + c1 * yn1[c] + c2 * yn2[c]) >> 11;
            s = std::clamp<std::int32_t>(s, -32768, 32767);
            yn2[c] = yn1[c];
            yn1[c] = s;
            src_stereo[static_cast<std::size_t>(written + produced) * 2u + c] =
                static_cast<float>(s) / 32768.0f;
            ++produced;
          }
          pos += 8;
        }
      }
    }

    if (out_ch == 1)
    {
      for (std::uint32_t i = 0; i < take; ++i)
        src_stereo[static_cast<std::size_t>(written + i) * 2u + 1u] =
            src_stereo[static_cast<std::size_t>(written + i) * 2u];
    }

    written += take;
  }

  constexpr double kOutRate = 48000.0;
  const double ratio = static_cast<double>(sample_rate) / kOutRate;
  const std::uint32_t out_frames =
      std::max<std::uint32_t>(1u, static_cast<std::uint32_t>(std::llround(num_samples / ratio)));
  out->stereo_48k.resize(static_cast<std::size_t>(out_frames) * 2u);
  for (std::uint32_t i = 0; i < out_frames; ++i)
  {
    const double src_pos = static_cast<double>(i) * ratio;
    const std::uint32_t idx0 = std::min<std::uint32_t>(num_samples - 1u, static_cast<std::uint32_t>(src_pos));
    const std::uint32_t idx1 = std::min<std::uint32_t>(num_samples - 1u, idx0 + 1u);
    const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
    const float l0 = src_stereo[static_cast<std::size_t>(idx0) * 2u];
    const float r0 = src_stereo[static_cast<std::size_t>(idx0) * 2u + 1u];
    const float l1 = src_stereo[static_cast<std::size_t>(idx1) * 2u];
    const float r1 = src_stereo[static_cast<std::size_t>(idx1) * 2u + 1u];
    out->stereo_48k[static_cast<std::size_t>(i) * 2u] = l0 + (l1 - l0) * frac;
    out->stereo_48k[static_cast<std::size_t>(i) * 2u + 1u] = r0 + (r1 - r0) * frac;
  }

  out->total_frames = out_frames;
  out->loop_start_frame =
      loop_flag ? std::min<std::uint32_t>(
                      out_frames - 1u,
                      static_cast<std::uint32_t>(std::llround(loop_start / ratio)))
                : 0u;
  out->loops = true;
  out->is_real_brstm = true;
  return true;
}

DecodedTrack BuildAmbientWiiPadTrack()
{
  // Gentle Wii-style electric piano / ambient chord fallback if disc files are not extracted yet
  DecodedTrack track;
  constexpr int kRate = 48000;
  constexpr int kSeconds = 12;
  track.total_frames = kRate * kSeconds;
  track.loop_start_frame = 0;
  track.loops = true;
  track.is_real_brstm = false;
  track.stereo_48k.resize(static_cast<std::size_t>(track.total_frames) * 2u);

  static constexpr std::array<std::array<float, 4>, 4> kChords = {{
      {174.61f, 220.00f, 261.63f, 329.63f}, // Fmaj7
      {196.00f, 246.94f, 293.66f, 349.23f}, // G6
      {164.81f, 207.65f, 246.94f, 329.63f}, // Em7
      {146.83f, 174.61f, 220.00f, 261.63f}, // Dm7
  }};

  for (std::uint32_t i = 0; i < track.total_frames; ++i)
  {
    const float t = static_cast<float>(i) / static_cast<float>(kRate);
    const int chord_idx = static_cast<int>(t / 3.0f) % 4;
    const float local_t = std::fmod(t, 3.0f);
    const float env = std::sin(std::min(1.0f, local_t / 0.45f) * (kPi * 0.5f)) *
                      std::exp(-local_t * 0.42f);
    float l = 0.0f;
    float r = 0.0f;
    for (int n = 0; n < 4; ++n)
    {
      const float f = kChords[chord_idx][n];
      const float tone = std::sin(2.0f * kPi * f * t) + 0.18f * std::sin(4.0f * kPi * f * t);
      const float pan = 0.35f + 0.1f * static_cast<float>(n);
      l += tone * (1.0f - pan) * 0.16f;
      r += tone * pan * 0.16f;
    }
    track.stereo_48k[static_cast<std::size_t>(i) * 2u] = l * env;
    track.stereo_48k[static_cast<std::size_t>(i) * 2u + 1u] = r * env;
  }
  return track;
}

enum class WiiSfxKind
{
  Hover,
  Click,
  Launch,
};

struct WiiAudioEngine
{
  std::mutex mutex;
  std::array<DecodedTrack, 4> tracks{};
  std::array<bool, 4> attempted{};
  DecodedTrack fallback_pad;
  fs::path extracted_root;

  std::atomic<int> active_track{0};
  std::atomic<bool> muted{false};
  std::atomic<float> target_volume{0.36f};

  std::uint32_t play_cursor = 0;
  float smoothed_gain = 0.0f;

  // Lightweight lock-free-friendly SFX voice
  std::atomic<int> pending_sfx{-1};
  int active_sfx_kind = -1;
  std::uint32_t sfx_sample = 0;
  std::uint32_t sfx_total = 0;

  std::atomic<bool> audio_open{false};
  std::atomic<std::uint64_t> rendered_frames{0};
  std::atomic<std::uint32_t> last_mmresult{0};

#if defined(_WIN32)
  static constexpr int kBufCount = 4;
  static constexpr int kBufFrames = 1200; // 25 ms per buffer @ 48 kHz
  HWAVEOUT hwave = nullptr;
  HANDLE wake_event = nullptr;
  std::array<std::vector<std::int16_t>, kBufCount> pcm_bufs{};
  std::array<WAVEHDR, kBufCount> wave_hdrs{};
  std::jthread pump_thread;
#endif

  ~WiiAudioEngine()
  {
    Shutdown();
  }

  void EnsureTrackLoadedLocked(int idx)
  {
    idx = std::clamp(idx, 0, 3);
    if (attempted[idx])
      return;
    attempted[idx] = true;
    const fs::path p = extracted_root / BGM_TRACKS[idx].relative_path;
    if (!DecodeBrstmFile(p, &tracks[idx]))
      tracks[idx] = fallback_pad;
  }

  void MixFrames(std::int16_t* out_pcm, int frames)
  {
    if (!out_pcm || frames <= 0)
      return;

    std::vector<float> mix(static_cast<std::size_t>(frames) * 2u, 0.0f);
    const int sfx_req = pending_sfx.exchange(-1, std::memory_order_acq_rel);
    if (sfx_req >= 0)
    {
      active_sfx_kind = sfx_req;
      sfx_sample = 0;
      sfx_total = (sfx_req == 2) ? 18000u : (sfx_req == 1 ? 7200u : 2600u);
    }

    const int track_idx = std::clamp(active_track.load(std::memory_order_relaxed), 0, 3);
    const bool is_muted = muted.load(std::memory_order_relaxed);
    const float goal_gain = is_muted ? 0.0f : target_volume.load(std::memory_order_relaxed);

    {
      std::lock_guard lock(mutex);
      const DecodedTrack& tr =
          tracks[track_idx].total_frames > 0 ? tracks[track_idx] : fallback_pad;
      if (tr.total_frames > 0)
      {
        if (play_cursor >= tr.total_frames)
          play_cursor = tr.loop_start_frame;

        for (int i = 0; i < frames; ++i)
        {
          smoothed_gain += (goal_gain - smoothed_gain) * 0.0025f;
          const float l = tr.stereo_48k[static_cast<std::size_t>(play_cursor) * 2u];
          const float r = tr.stereo_48k[static_cast<std::size_t>(play_cursor) * 2u + 1u];
          mix[static_cast<std::size_t>(i) * 2u] = l * smoothed_gain;
          mix[static_cast<std::size_t>(i) * 2u + 1u] = r * smoothed_gain;
          ++play_cursor;
          if (play_cursor >= tr.total_frames)
            play_cursor = tr.loops ? tr.loop_start_frame : 0u;
        }
      }
    }

    // Mix crisp Wii crystal UI SFX when unmuted
    if (!is_muted && active_sfx_kind >= 0 && sfx_sample < sfx_total)
    {
      const float sfx_vol =
          std::clamp(target_volume.load(std::memory_order_relaxed) * 0.55f + 0.08f, 0.05f, 0.38f);
      for (int i = 0; i < frames && sfx_sample < sfx_total; ++i, ++sfx_sample)
      {
        const float t = static_cast<float>(sfx_sample) / 48000.0f;
        float sample = 0.0f;
        if (active_sfx_kind == 0) // Hover crystal tick
        {
          const float env = std::exp(-t * 85.0f);
          sample = std::sin(2.0f * kPi * 1567.98f * t) * env * 0.22f;
        }
        else if (active_sfx_kind == 1) // Click chime
        {
          const float f = (t < 0.045f) ? 1046.50f : 1567.98f;
          const float env = std::exp(-t * 28.0f);
          sample = std::sin(2.0f * kPi * f * t) * env * 0.30f;
        }
        else // Launch warm Wii chord
        {
          const float env = std::exp(-t * 9.5f);
          sample = (std::sin(2.0f * kPi * 523.25f * t) + 0.7f * std::sin(2.0f * kPi * 659.25f * t) +
                    0.6f * std::sin(2.0f * kPi * 783.99f * t) +
                    0.5f * std::sin(2.0f * kPi * 1046.50f * t)) *
                   0.16f * env;
        }
        mix[static_cast<std::size_t>(i) * 2u] += sample * sfx_vol;
        mix[static_cast<std::size_t>(i) * 2u + 1u] += sample * sfx_vol;
      }
      if (sfx_sample >= sfx_total)
        active_sfx_kind = -1;
    }

    const std::size_t total_samples = static_cast<std::size_t>(frames) * 2u;
    for (std::size_t i = 0; i < total_samples; ++i)
    {
      const float clamped = std::clamp(mix[i], -1.0f, 1.0f);
      out_pcm[i] = static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
    }
    rendered_frames.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
  }

  void Init(const fs::path& extracted_dir, const LauncherAudioSettings& cfg)
  {
    extracted_root = extracted_dir;
    fallback_pad = BuildAmbientWiiPadTrack();
    active_track = std::clamp(cfg.track_index, 0, 3);
    muted = cfg.muted;
    target_volume = std::clamp(cfg.volume, 0.0f, 1.0f);

    {
      std::lock_guard lock(mutex);
      EnsureTrackLoadedLocked(active_track.load());
    }

#if defined(_WIN32)
    wake_event = CreateEventW(nullptr, FALSE, TRUE, nullptr);
    if (!wake_event)
      return;

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 48000;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = static_cast<WORD>((wfx.nChannels * wfx.wBitsPerSample) / 8);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    const MMRESULT mm =
        waveOutOpen(&hwave, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(wake_event), 0,
                    CALLBACK_EVENT);
    last_mmresult.store(static_cast<std::uint32_t>(mm), std::memory_order_release);
    if (mm != MMSYSERR_NOERROR || !hwave)
    {
      CloseHandle(wake_event);
      wake_event = nullptr;
      hwave = nullptr;
      return;
    }

    for (int b = 0; b < kBufCount; ++b)
    {
      pcm_bufs[b].assign(static_cast<std::size_t>(kBufFrames) * 2u, 0);
      wave_hdrs[b] = {};
      wave_hdrs[b].lpData = reinterpret_cast<LPSTR>(pcm_bufs[b].data());
      wave_hdrs[b].dwBufferLength = static_cast<DWORD>(kBufFrames * 4);
      waveOutPrepareHeader(hwave, &wave_hdrs[b], sizeof(WAVEHDR));
    }

    audio_open.store(true, std::memory_order_release);
    pump_thread = std::jthread([this](std::stop_token st) {
      std::array<bool, kBufCount> queued{};
      while (!st.stop_requested())
      {
        for (int b = 0; b < kBufCount && !st.stop_requested(); ++b)
        {
          if (!queued[b] || (wave_hdrs[b].dwFlags & WHDR_DONE) != 0)
          {
            MixFrames(pcm_bufs[b].data(), kBufFrames);
            if (waveOutWrite(hwave, &wave_hdrs[b], sizeof(WAVEHDR)) == MMSYSERR_NOERROR)
              queued[b] = true;
          }
        }
        WaitForSingleObject(wake_event, 12);
      }
    });
#endif
  }

  void SelectTrack(int idx)
  {
    idx = std::clamp(idx, 0, 3);
    {
      std::lock_guard lock(mutex);
      EnsureTrackLoadedLocked(idx);
      play_cursor = 0;
      smoothed_gain = 0.0f;
    }
    active_track.store(idx, std::memory_order_release);
  }

  void ReloadAfterExtraction()
  {
    std::lock_guard lock(mutex);
    attempted.fill(false);
    play_cursor = 0;
    EnsureTrackLoadedLocked(active_track.load(std::memory_order_relaxed));
  }

  void PlaySfx(WiiSfxKind kind)
  {
    if (!audio_open.load(std::memory_order_relaxed) || muted.load(std::memory_order_relaxed))
      return;
    pending_sfx.store(static_cast<int>(kind), std::memory_order_release);
  }

  void Shutdown()
  {
#if defined(_WIN32)
    audio_open.store(false, std::memory_order_release);
    if (pump_thread.joinable())
    {
      pump_thread.request_stop();
      if (wake_event)
        SetEvent(wake_event);
      pump_thread.join();
    }
    if (hwave)
    {
      waveOutReset(hwave);
      for (int b = 0; b < kBufCount; ++b)
      {
        if (wave_hdrs[b].dwFlags & WHDR_PREPARED)
          waveOutUnprepareHeader(hwave, &wave_hdrs[b], sizeof(WAVEHDR));
      }
      waveOutClose(hwave);
      hwave = nullptr;
    }
    if (wake_event)
    {
      CloseHandle(wake_event);
      wake_event = nullptr;
    }
#endif
  }
};

// ============================================================================
// Official Wii Art Extractor from extracted/sp2e01/files/US/Layout/launcher/launcher.arc
// ============================================================================
struct WiiLauncherTextures
{
  SDL_Texture* btn_sports = nullptr;
  SDL_Texture* btn_resort = nullptr;
  SDL_Texture* logo_sports = nullptr;
  SDL_Texture* logo_resort = nullptr;
  SDL_Texture* logo_mark = nullptr;
  int logo_sports_w = 232;
  int logo_sports_h = 56;
  int logo_resort_w = 216;
  int logo_resort_h = 64;

  void Destroy()
  {
    auto drop = [](SDL_Texture*& t) {
      if (t)
      {
        SDL_DestroyTexture(t);
        t = nullptr;
      }
    };
    drop(btn_sports);
    drop(btn_resort);
    drop(logo_sports);
    drop(logo_resort);
    drop(logo_mark);
  }
};

SDL_Texture* DecodeRgba8TplToTexture(SDL_Renderer* renderer, const std::uint8_t* tpl,
                                     std::size_t tpl_size, int* out_w = nullptr,
                                     int* out_h = nullptr)
{
  if (tpl_size < 0x40 || ReadBE32(tpl) != 0x0020AF30u)
    return nullptr;
  const std::uint32_t tab_off = ReadBE32(tpl + 8);
  if (tab_off + 8 > tpl_size)
    return nullptr;
  const std::uint32_t hdr_off = ReadBE32(tpl + tab_off);
  if (hdr_off + 12 > tpl_size)
    return nullptr;
  const int h = ReadBE16(tpl + hdr_off);
  const int w = ReadBE16(tpl + hdr_off + 2);
  const std::uint32_t fmt = ReadBE32(tpl + hdr_off + 4);
  const std::uint32_t data_off = ReadBE32(tpl + hdr_off + 8);
  if (fmt != 6 || w <= 0 || h <= 0 || data_off >= tpl_size)
    return nullptr;

  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0);
  std::size_t pos = data_off;
  for (int by = 0; by < h; by += 4)
  {
    for (int bx = 0; bx < w; bx += 4)
    {
      if (pos + 64 > tpl_size)
        break;
      const std::uint8_t* ar = tpl + pos;
      const std::uint8_t* gb = tpl + pos + 32;
      pos += 64;
      for (int ty = 0; ty < 4; ++ty)
      {
        for (int tx = 0; tx < 4; ++tx)
        {
          if (by + ty >= h || bx + tx >= w)
            continue;
          const int i = (ty * 4 + tx) * 2;
          const std::size_t dst =
              (static_cast<std::size_t>(by + ty) * static_cast<std::size_t>(w) +
               static_cast<std::size_t>(bx + tx)) *
              4u;
          rgba[dst + 0] = ar[i + 1]; // R
          rgba[dst + 1] = gb[i + 0]; // G
          rgba[dst + 2] = gb[i + 1]; // B
          rgba[dst + 3] = ar[i + 0]; // A
        }
      }
    }
  }

  SDL_Surface* surf =
      SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, rgba.data(), w * 4);
  if (!surf)
    return nullptr;
  SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, surf);
  SDL_DestroySurface(surf);
  if (tex)
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
  if (out_w)
    *out_w = w;
  if (out_h)
    *out_h = h;
  return tex;
}

void LoadOfficialWiiArt(SDL_Renderer* renderer, const fs::path& extracted_root,
                        WiiLauncherTextures* out)
{
  const fs::path arc_path =
      extracted_root / "sp2e01" / "files" / "US" / "Layout" / "launcher" / "launcher.arc";
  std::ifstream in(arc_path, std::ios::binary | std::ios::ate);
  if (!in)
    return;
  const std::streamsize sz_ss = in.tellg();
  if (sz_ss < 0x20)
    return;
  std::vector<std::uint8_t> arc(static_cast<std::size_t>(sz_ss));
  in.seekg(0);
  if (!in.read(reinterpret_cast<char*>(arc.data()), sz_ss))
    return;

  if (ReadBE32(arc.data()) != 0x55AA382Du)
    return;
  const std::uint32_t root_off = ReadBE32(arc.data() + 4);
  if (root_off + 12 > arc.size())
    return;
  const std::uint32_t num_nodes = ReadBE32(arc.data() + root_off + 8);
  const std::size_t str_base = static_cast<std::size_t>(root_off) + num_nodes * 12u;
  if (str_base >= arc.size())
    return;

  for (std::uint32_t i = 1; i < num_nodes; ++i)
  {
    const std::size_t node_pos = static_cast<std::size_t>(root_off) + i * 12u;
    if (node_pos + 12 > arc.size())
      break;
    const std::uint32_t t_noff = ReadBE32(arc.data() + node_pos);
    const std::uint8_t tp = static_cast<std::uint8_t>(t_noff >> 24);
    const std::uint32_t noff = t_noff & 0xFFFFFFu;
    const std::uint32_t d_off = ReadBE32(arc.data() + node_pos + 4);
    const std::uint32_t d_sz = ReadBE32(arc.data() + node_pos + 8);
    if (tp != 0 || str_base + noff >= arc.size() ||
        static_cast<std::size_t>(d_off) + d_sz > arc.size())
      continue;

    const char* name_ptr = reinterpret_cast<const char*>(arc.data() + str_base + noff);
    const std::string_view name(name_ptr);
    if (name == "launcher_btn_spo.tpl")
      out->btn_sports = DecodeRgba8TplToTexture(renderer, arc.data() + d_off, d_sz);
    else if (name == "launcher_btn_res.tpl")
      out->btn_resort = DecodeRgba8TplToTexture(renderer, arc.data() + d_off, d_sz);
    else if (name == "launcher_logo_s_NOA.tpl")
      out->logo_sports = DecodeRgba8TplToTexture(renderer, arc.data() + d_off, d_sz,
                                                 &out->logo_sports_w, &out->logo_sports_h);
    else if (name == "launcher_logo_r_NOA.tpl")
      out->logo_resort = DecodeRgba8TplToTexture(renderer, arc.data() + d_off, d_sz,
                                                 &out->logo_resort_w, &out->logo_resort_h);
  }
}

// ============================================================================
// Existing Backend / Wii Config Helpers (Preserved 100%)
// ============================================================================
std::uint8_t ReadWiiSystemLanguage(const fs::path& user_directory)
{
  const fs::path sysconf_path = user_directory / "Wii" / "shared2" / "sys" / "SYSCONF";
  std::ifstream in(sysconf_path, std::ios::binary);
  if (!in)
    return 4;
  std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const std::string_view needle = "IPL.LNG";
  for (std::size_t i = 0; i + needle.size() < bytes.size(); ++i)
  {
    if (std::string_view(bytes.data() + i, needle.size()) == needle)
      return static_cast<std::uint8_t>(bytes[i + needle.size()]);
  }
  return 4;
}

bool WriteWiiSystemLanguage(const fs::path& user_directory, std::uint8_t lang_id)
{
  const fs::path sysconf_path = user_directory / "Wii" / "shared2" / "sys" / "SYSCONF";
  std::ifstream in(sysconf_path, std::ios::binary);
  if (!in)
    return false;
  std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();

  const std::string_view needle = "IPL.LNG";
  bool found = false;
  for (std::size_t i = 0; i + needle.size() < bytes.size(); ++i)
  {
    if (std::string_view(bytes.data() + i, needle.size()) == needle)
    {
      bytes[i + needle.size()] = static_cast<char>(lang_id);
      found = true;
      break;
    }
  }
  if (!found)
    return false;

  std::ofstream out(sysconf_path, std::ios::binary | std::ios::trunc);
  if (!out)
    return false;
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

void WritePepoMoteDsuConfig(const fs::path& user_directory)
{
  std::error_code ec;
  fs::create_directories(user_directory / "Config", ec);
  std::ofstream out(user_directory / "Config" / "DSUClient.ini", std::ios::trunc);
  if (!out)
    return;
  out << "[Server]\n"
      << "Enabled = True\n"
      << "Entries = PepoMote:127.0.0.1:26760;\n";
}

std::optional<fs::path> FindPepoMoteExecutable(const fs::path& release_directory)
{
  std::error_code ec;
  std::vector<fs::path> candidates;
  candidates.push_back(release_directory / "PepoMote.exe");
  candidates.push_back(release_directory.parent_path() / "PepoMote.exe");
  if (const char* user_profile = std::getenv("USERPROFILE"))
  {
    candidates.push_back(fs::path(user_profile) / "Desktop" / "PepoMote.exe");
    candidates.push_back(fs::path(user_profile) / "OneDrive" / "Desktop" / "PepoMote.exe");
    candidates.push_back(fs::path(user_profile) / "Downloads" / "PepoMote.exe");
    candidates.push_back(fs::path(user_profile) / "Desktop" / "04_Herramientas_y_Utilidades" /
                         "PepoMote.exe");
  }
  candidates.push_back("C:\\Users\\Frank\\Desktop\\PepoMote.exe");
  candidates.push_back("C:\\Users\\Frank\\Desktop\\04_Herramientas_y_Utilidades\\PepoMote.exe");

  for (const fs::path& p : candidates)
  {
    if (fs::is_regular_file(p, ec))
      return p;
  }
  return std::nullopt;
}

bool IsPepoMoteProcessRunning()
{
#if defined(_WIN32)
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return false;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  bool found = false;
  if (Process32FirstW(snap, &pe))
  {
    do
    {
      if (_wcsicmp(pe.szExeFile, L"PepoMote.exe") == 0)
      {
        found = true;
        break;
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return found;
#else
  return false;
#endif
}

bool LaunchPepoMoteProcess(const fs::path& pepomote_exe, const fs::path& user_directory)
{
#if defined(_WIN32)
  const fs::path config_dir = user_directory / "Config";
  SetEnvironmentVariableW(L"PEPOMOTE_DOLPHIN_DIR", config_dir.wstring().c_str());
  std::wstring cmd = L"\"" + pepomote_exe.wstring() + L"\"";
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const std::wstring cwd = pepomote_exe.parent_path().wstring();
  if (CreateProcessW(pepomote_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE, 0, nullptr,
                     cwd.c_str(), &si, &pi))
  {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
  }
#endif
  return false;
}

constexpr const char* WUHU_APP_VERSION = "v1.0.1";
constexpr const char* WUHU_LOCAL_CHANGELOG =
    "v1.0.1\n"
    "- Rendimiento CPU: ráfagas internas de hasta 2048 ciclos con ventana limpia en las 3 DLLs,\n"
    "  firma rápida de registros y loteo de vectores de excepción (<0x3000) para clavar el 100%.\n"
    "- Interpolación sin ghosting: bloqueo de UI/texto estático y muestreo puntual de vectores\n"
    "  de movimiento, eliminando el efecto fantasma en el puntero y letras del menú.\n"
    "- Resoluciones y Menú ESC/F2: escalas Auto, 900p (1600x900) y 1800p + Silenciar/Volumen\n"
    "  reparados + pestaña Actualiz. e instalador automático de PepoMote en 1 clic.\n\n"
    "v1.0.0\n"
    "- Lanzamiento inicial: recompilación estática de Wii Sports (RSPE01), Wii Sports Resort\n"
    "  (RZTE01) y Selector 2-en-1 (SP2E01) con interpolación Vulkan >60 FPS, caché sombra EFB\n"
    "  lock-free y extractor 3-en-1 autónomo.";

std::array<int, 3> ParseSemverParts(std::string_view ver)
{
  while (!ver.empty() && (ver.front() == 'v' || ver.front() == 'V' || ver.front() == ' '))
    ver.remove_prefix(1);
  std::array<int, 3> out{0, 0, 0};
  int part = 0;
  int val = 0;
  bool has_digit = false;
  for (char c : ver)
  {
    if (c >= '0' && c <= '9')
    {
      val = val * 10 + (c - '0');
      has_digit = true;
    }
    else if (c == '.' && part < 2)
    {
      out[part++] = has_digit ? val : 0;
      val = 0;
      has_digit = false;
    }
    else
    {
      break;
    }
  }
  if (part < 3 && has_digit)
    out[part] = val;
  return out;
}

int CompareSemver(std::string_view a, std::string_view b)
{
  const auto pa = ParseSemverParts(a);
  const auto pb = ParseSemverParts(b);
  for (int i = 0; i < 3; ++i)
  {
    if (pa[i] != pb[i])
      return pa[i] < pb[i] ? -1 : 1;
  }
  return 0;
}

std::string ExtractJsonStringField(std::string_view json, std::string_view key, size_t start_pos = 0)
{
  const std::string needle = "\"" + std::string(key) + "\"";
  size_t pos = json.find(needle, start_pos);
  if (pos == std::string_view::npos)
    return {};
  pos = json.find(':', pos + needle.size());
  if (pos == std::string_view::npos)
    return {};
  pos++;
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n'))
    pos++;
  if (pos >= json.size() || json[pos] != '"')
    return {};
  pos++;

  std::string result;
  for (; pos < json.size(); ++pos)
  {
    const char c = json[pos];
    if (c == '"')
      break;
    if (c == '\\' && pos + 1 < json.size())
    {
      const char esc = json[++pos];
      switch (esc)
      {
      case '"': result.push_back('"'); break;
      case '\\': result.push_back('\\'); break;
      case '/': result.push_back('/'); break;
      case 'n': result.push_back('\n'); break;
      case 'r': break;
      case 't': result.push_back('\t'); break;
      default: result.push_back(esc); break;
      }
    }
    else
    {
      result.push_back(c);
    }
  }
  return result;
}

std::string FindReleaseAssetUrl(std::string_view json, std::string_view match_suffix)
{
  size_t search = 0;
  const std::string needle = "\"browser_download_url\"";
  while (true)
  {
    const size_t pos = json.find(needle, search);
    if (pos == std::string_view::npos)
      break;
    const std::string url = ExtractJsonStringField(json, "browser_download_url", pos);
    if (!url.empty() && url.size() >= match_suffix.size() &&
        url.compare(url.size() - match_suffix.size(), match_suffix.size(), match_suffix) == 0)
    {
      return url;
    }
    search = pos + needle.size();
  }
  return {};
}

struct UpdateState
{
  std::mutex mutex;
  std::atomic<bool> checking{false};
  std::atomic<bool> downloading{false};
  std::atomic<bool> checked_once{false};
  std::atomic<bool> update_available{false};
  std::atomic<bool> restart_requested{false};
  std::atomic<float> progress{0.0f};
  std::string latest_tag;
  std::string release_title;
  std::string release_notes;
  std::string download_url;
  std::string status = "Listo para comprobar actualizaciones en GitHub.";
  std::string error;
};

void CheckForUpdatesWorker(UpdateState* st)
{
  st->checking = true;
  {
    std::lock_guard lock(st->mutex);
    st->error.clear();
    st->status = "Consultando ultima version en GitHub (franalepe/WuhuCompiled)...";
  }

  Common::HttpRequest req(std::chrono::milliseconds{8000});
  req.FollowRedirects(8);
  const auto resp = req.Get(
      "https://api.github.com/repos/franalepe/WuhuCompiled/releases/latest",
      {{"User-Agent", "WuhuCompiled-Launcher"}, {"Accept", "application/vnd.github+json"}});

  if (!resp || resp->empty())
  {
    std::lock_guard lock(st->mutex);
    st->error = "No se pudo consultar GitHub Releases (sin conexion o limite de API).";
    st->status = "Modo sin conexion — mostrando registro local.";
    st->checking = false;
    st->checked_once = true;
    return;
  }

  const std::string json(reinterpret_cast<const char*>(resp->data()), resp->size());
  const std::string tag = ExtractJsonStringField(json, "tag_name");
  const std::string name = ExtractJsonStringField(json, "name");
  const std::string body = ExtractJsonStringField(json, "body");
  const std::string zip_url = FindReleaseAssetUrl(json, ".zip");

  std::lock_guard lock(st->mutex);
  if (tag.empty())
  {
    st->error = "Respuesta invalida de GitHub Releases.";
    st->checking = false;
    st->checked_once = true;
    return;
  }

  st->latest_tag = tag;
  st->release_title = name;
  st->release_notes = body;
  st->download_url = zip_url;
  const bool newer = CompareSemver(tag, WUHU_APP_VERSION) > 0;
  st->update_available = newer;
  st->status = newer ? ("Nueva version disponible: " + tag)
                     : ("Tu instalacion esta al dia (" + std::string(WUHU_APP_VERSION) + ")");
  st->checked_once = true;
  st->checking = false;
}

void ApplyAppUpdateWorker(UpdateState* st, fs::path project_root)
{
  std::string zip_url;
  std::string tag;
  {
    std::lock_guard lock(st->mutex);
    zip_url = st->download_url;
    tag = st->latest_tag;
  }
  if (zip_url.empty())
    return;

  st->downloading = true;
  st->progress = 0.0f;
  {
    std::lock_guard lock(st->mutex);
    st->error.clear();
    st->status = "Descargando WuhuCompiled " + tag + "...";
  }

  Common::HttpRequest req(std::chrono::milliseconds{20000},
                          [st](s64 dltotal, s64 dlnow, s64, s64)
                          {
                            if (dltotal > 0)
                              st->progress = std::clamp(static_cast<float>(dlnow) / static_cast<float>(dltotal), 0.0f, 1.0f);
                            return true;
                          });
  req.FollowRedirects(8);
  const auto zip_data = req.Get(zip_url, {{"User-Agent", "WuhuCompiled-Launcher"}});
  if (!zip_data || zip_data->empty())
  {
    std::lock_guard lock(st->mutex);
    st->error = "Error descargando el paquete desde GitHub Releases.";
    st->downloading = false;
    return;
  }

  const fs::path zip_path = project_root / "_wuhu_update.zip";
  {
    std::ofstream out(zip_path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
      std::lock_guard lock(st->mutex);
      st->error = "No se pudo escribir el archivo temporal de actualizacion.";
      st->downloading = false;
      return;
    }
    out.write(reinterpret_cast<const char*>(zip_data->data()),
              static_cast<std::streamsize>(zip_data->size()));
  }

#if defined(_WIN32)
  wchar_t exe_buf[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
  const fs::path exe_path(exe_buf);
  const fs::path ps_path = project_root / "_apply_update.ps1";
  {
    std::ofstream ps(ps_path, std::ios::binary | std::ios::trunc);
    ps << "param([int]$TargetPid, [string]$ZipPath, [string]$RootDir, [string]$ExePath)\n"
       << "Wait-Process -Id $TargetPid -Timeout 30 -ErrorAction SilentlyContinue\n"
       << "Start-Sleep -Milliseconds 350\n"
       << "$tmp = Join-Path $RootDir '_wuhu_update_tmp'\n"
       << "if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }\n"
       << "Expand-Archive -Path $ZipPath -DestinationPath $tmp -Force\n"
       << "$src = $tmp\n"
       << "$nested = Get-ChildItem $tmp -Directory | Select-Object -First 1\n"
       << "if ($nested -and (Test-Path (Join-Path $nested.FullName 'WuhuCompiled.exe'))) { $src = $nested.FullName }\n"
       << "Get-ChildItem $src | ForEach-Object {\n"
       << "  if ($_.Name -eq 'port_pc') {\n"
       << "    $dstPort = Join-Path $RootDir 'port_pc'\n"
       << "    New-Item -ItemType Directory -Path $dstPort -Force | Out-Null\n"
       << "    Get-ChildItem $_.FullName | ForEach-Object {\n"
       << "      if ($_.Name -ne 'user') { Copy-Item $_.FullName -Destination $dstPort -Recurse -Force }\n"
       << "    }\n"
       << "  } else {\n"
       << "    Copy-Item $_.FullName -Destination $RootDir -Recurse -Force\n"
       << "  }\n"
       << "}\n"
       << "Remove-Item $ZipPath -Force -ErrorAction SilentlyContinue\n"
       << "Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue\n"
       << "Remove-Item $PSCommandPath -Force -ErrorAction SilentlyContinue\n"
       << "Start-Process -FilePath $ExePath -WorkingDirectory $RootDir\n";
  }

  std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                     ps_path.wstring() + L"\" -TargetPid " + std::to_wstring(GetCurrentProcessId()) +
                     L" -ZipPath \"" + zip_path.wstring() + L"\" -RootDir \"" + project_root.wstring() +
                     L"\" -ExePath \"" + exe_path.wstring() + L"\"";
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                     project_root.c_str(), &si, &pi))
  {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    st->downloading = false;
    st->restart_requested = true;
    return;
  }
#endif

  {
    std::lock_guard lock(st->mutex);
    st->error = "No se pudo lanzar el aplicador de actualizacion.";
  }
  st->downloading = false;
}

struct PepoDownloadState
{
  std::mutex mutex;
  std::atomic<bool> downloading{false};
  std::atomic<bool> finished{false};
  std::atomic<float> progress{0.0f};
  std::optional<fs::path> installed_path;
  std::string status;
  std::string error;
};

void DownloadPepoMoteWorker(PepoDownloadState* st, fs::path release_directory)
{
  st->downloading = true;
  st->finished = false;
  st->progress = 0.0f;
  {
    std::lock_guard lock(st->mutex);
    st->error.clear();
    st->status = "Consultando PepoMote oficial en GitHub (PepoTechYT/PepoMote)...";
  }

  Common::HttpRequest api_req(std::chrono::milliseconds{10000});
  api_req.FollowRedirects(8);
  const auto meta = api_req.Get(
      "https://api.github.com/repos/PepoTechYT/PepoMote/releases/latest",
      {{"User-Agent", "WuhuCompiled-Launcher"}, {"Accept", "application/vnd.github+json"}});

  std::string exe_url = "https://github.com/PepoTechYT/PepoMote/releases/latest/download/PepoMote.exe";
  std::string tag = "latest";
  if (meta && !meta->empty())
  {
    const std::string json(reinterpret_cast<const char*>(meta->data()), meta->size());
    const std::string parsed_tag = ExtractJsonStringField(json, "tag_name");
    const std::string parsed_url = FindReleaseAssetUrl(json, "/PepoMote.exe");
    if (!parsed_tag.empty())
      tag = parsed_tag;
    if (!parsed_url.empty())
      exe_url = parsed_url;
  }

  {
    std::lock_guard lock(st->mutex);
    st->status = "Descargando PepoMote.exe (" + tag + ")...";
  }

  Common::HttpRequest dl_req(std::chrono::milliseconds{20000},
                             [st](s64 dltotal, s64 dlnow, s64, s64)
                             {
                               if (dltotal > 0)
                                 st->progress = std::clamp(static_cast<float>(dlnow) / static_cast<float>(dltotal), 0.0f, 1.0f);
                               return true;
                             });
  dl_req.FollowRedirects(8);
  const auto bin = dl_req.Get(exe_url, {{"User-Agent", "WuhuCompiled-Launcher"}});
  if (!bin || bin->size() < 1024 * 1024)
  {
    std::lock_guard lock(st->mutex);
    st->error = "No se pudo descargar PepoMote.exe desde GitHub.";
    st->downloading = false;
    return;
  }

  std::error_code ec;
  fs::create_directories(release_directory, ec);
  const fs::path part_path = release_directory / "PepoMote.exe.part";
  const fs::path final_path = release_directory / "PepoMote.exe";
  {
    std::ofstream out(part_path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
      std::lock_guard lock(st->mutex);
      st->error = "No se pudo guardar PepoMote.exe en " + release_directory.string();
      st->downloading = false;
      return;
    }
    out.write(reinterpret_cast<const char*>(bin->data()), static_cast<std::streamsize>(bin->size()));
  }
  fs::remove(final_path, ec);
  fs::rename(part_path, final_path, ec);
  if (ec)
  {
    std::lock_guard lock(st->mutex);
    st->error = "Error moviendo PepoMote.exe final: " + ec.message();
    st->downloading = false;
    return;
  }

  {
    std::lock_guard lock(st->mutex);
    st->installed_path = final_path;
    st->status = "PepoMote (" + tag + ") instalado correctamente en " + final_path.string();
  }
  st->downloading = false;
  st->finished = true;
}

void ReadWiimoteMode(const fs::path& user_directory, int* out_source_mode, int* out_real_count)
{
  *out_source_mode = 1;
  *out_real_count = 1;
  const fs::path ini_path = user_directory / "Config" / "WiimoteNew.ini";
  std::ifstream in(ini_path);
  if (!in)
    return;

  std::string line;
  int current_slot = 0;
  int real_slots = 0;
  bool is_pepomote_device = false;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line == "[Wiimote1]")
      current_slot = 1;
    else if (line == "[Wiimote2]")
      current_slot = 2;
    else if (line == "[Wiimote3]")
      current_slot = 3;
    else if (line == "[Wiimote4]")
      current_slot = 4;
    else if (!line.empty() && line.front() == '[')
      current_slot = 0;
    else if (current_slot == 1 && line.find("DSUClient/0/PepoMote") != std::string::npos)
      is_pepomote_device = true;
    else if (current_slot >= 1 && current_slot <= 4 && line.starts_with("Source"))
    {
      const auto pos = line.find('=');
      if (pos != std::string::npos)
      {
        const int val = std::atoi(line.c_str() + pos + 1);
        if (current_slot == 1 && (val == 1 || val == 2))
          *out_source_mode = val;
        if (val == 2)
          ++real_slots;
      }
    }
  }
  if (real_slots > 0)
    *out_real_count = real_slots;
  if (*out_source_mode == 1 && is_pepomote_device)
    *out_source_mode = 3;
}

AdvancedGfxSettings LoadAdvancedGfxSettings(const fs::path& user_directory)
{
  AdvancedGfxSettings s;
  std::ifstream in(user_directory / "Config" / "GFX.ini");
  std::string line;
  int msaa = 4;
  bool ssaa = false;
  int aniso = 4;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.starts_with("VSync ="))
      s.vsync = (line.find("True") != std::string::npos);
    else if (line.starts_with("WaitForShadersBeforeStarting ="))
      s.preload_shaders = (line.find("True") != std::string::npos);
    else if (line.starts_with("MSAA ="))
      msaa = std::atoi(line.c_str() + 6);
    else if (line.starts_with("SSAA ="))
      ssaa = (line.find("True") != std::string::npos);
    else if (line.starts_with("MaxAnisotropy ="))
      aniso = std::atoi(line.c_str() + 15);
    else if (line.starts_with("FrameInterpolationTarget ="))
    {
      const int target_hz = std::atoi(line.c_str() + 26);
      if (target_hz == -1)
        s.fps_mode_index = 1;
      else if (target_hz >= 999)
        s.fps_mode_index = 5;
      else if (target_hz >= 144)
        s.fps_mode_index = 4;
      else if (target_hz >= 120)
        s.fps_mode_index = 3;
      else if (target_hz >= 90)
        s.fps_mode_index = 2;
      else
        s.fps_mode_index = 0;
    }
  }
  if (ssaa)
    s.aa_index = 4;
  else if (msaa >= 8)
    s.aa_index = 3;
  else if (msaa >= 4)
    s.aa_index = 2;
  else if (msaa >= 2)
    s.aa_index = 1;
  else
    s.aa_index = 0;
  s.aniso_index = std::clamp(aniso, 0, 4);
  return s;
}

void SaveAdvancedGfxSettings(const fs::path& user_directory, const AdvancedGfxSettings& s,
                             int efb_scale, std::string_view gfx_backend, bool fullscreen,
                             bool enable_real_wiimote_scanning, bool show_fps = true)
{
  std::error_code ec;
  fs::create_directories(user_directory / "Config", ec);
  WritePepoMoteDsuConfig(user_directory);

  const auto& aa = AA_OPTIONS[std::clamp(s.aa_index, 0, static_cast<int>(AA_OPTIONS.size()) - 1)];
  const auto& aniso =
      ANISO_OPTIONS[std::clamp(s.aniso_index, 0, static_cast<int>(ANISO_OPTIONS.size()) - 1)];
  const auto& fps =
      FPS_OPTIONS[std::clamp(s.fps_mode_index, 0, static_cast<int>(FPS_OPTIONS.size()) - 1)];

  {
    std::ofstream out(user_directory / "Config" / "GFX.ini", std::ios::trunc);
    out << "[Hardware]\n"
        << "VSync = " << (s.vsync ? "True" : "False") << '\n'
        << "[Settings]\n"
        << "AspectRatio = 0\n"
        << "BackendMultithreading = True\n"
        << "DumpTextures = False\n"
        << "FastDepthCalc = True\n"
        << "InternalResolution = " << efb_scale << '\n'
        << "MSAA = " << aa.msaa << '\n'
        << "SSAA = " << (aa.ssaa ? "True" : "False") << '\n'
        << "ShowFPS = " << (show_fps ? "True" : "False") << '\n'
        << "ShowSpeedColors = True\n"
        << "ShaderCache = True\n"
        << "ShaderCompilationMode = 2\n"
        << "ShaderCompilerThreads = 4\n"
        << "ShaderPrecompilerThreads = 4\n"
        << "WaitForShadersBeforeStarting = " << (s.preload_shaders ? "True" : "False") << '\n'
        << "[Enhancements]\n"
        << "DisableCopyFilter = True\n"
        << "ForceTrueColor = True\n"
        << "MaxAnisotropy = " << aniso.shift_val << '\n'
        << "FrameInterpolationTarget = " << fps.interp_target_hz << '\n'
        << "[Hacks]\n"
        << "EFBToTextureEnable = True\n"
        << "XFBToTextureEnable = True\n"
        << "DeferEFBCopies = True\n"
        << "EFBScaledCopy = True\n"
        << "ImmediateXFBEnable = False\n"
        << "SkipDuplicateXFBs = True\n"
        << "FastTextureSampling = True\n"
        << "EFBAccessDeferInvalidation = True\n"
        << "EFBAccessTileSize = 0\n";
  }

  {
    std::ofstream out(user_directory / "Config" / "Dolphin.ini", std::ios::trunc);
    out << "[Core]\n"
        << "CPUCore = 6\n"
        << "GFXBackend = " << gfx_backend << '\n'
        << "CPUThread = True\n"
        << "SyncOnSkipIdle = False\n"
        << "FastDiscSpeed = True\n"
        << "PrecisionFrameTiming = False\n"
        << "AudioStretch = True\n"
        << "AudioPreservePitch = True\n"
        << "AudioBufferSize = 80\n"
        << "AudioLatency = 20\n"
        << "AudioFillGaps = True\n"
        << "OverclockEnable = False\n"
        << "Overclock = 1\n"
        << "VIOverclockEnable = False\n"
        << "VIOverclock = 1\n"
        << "EmulationSpeed = 1\n"
        << "WiimoteContinuousScanning = " << (enable_real_wiimote_scanning ? "True" : "False")
        << '\n'
        << "WiimoteEnableSpeaker = True\n"
        << "[Display]\n"
        << "Fullscreen = " << (fullscreen ? "True" : "False") << '\n'
        << "DisableScreenSaver = True\n"
        << "[DSP]\n"
        << "Backend = Cubeb\n"
        << "DSPThread = True\n"
        << "Volume = 100\n"
        << "[General]\n"
        << "WirelessMac = 00:17:ab:70:8a:99\n"
        << "[Input]\n"
        << "BackgroundInput = True\n"
        << "[BluetoothPassthrough]\n"
        << "Enabled = False\n"
        << "[SDL_Hints]\n"
        << "SDL_JOYSTICK_DIRECTINPUT = 1\n"
        << "SDL_JOYSTICK_ENHANCED_REPORTS = 1\n"
        << "SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS = 1\n"
        << "SDL_JOYSTICK_HIDAPI_PS5_PLAYER_LED = 0\n"
        << "SDL_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS = 0\n"
        << "SDL_JOYSTICK_WGI = 0\n"
        << "[NetPlay]\n"
        << "NetworkMode = fixeddelay\n"
        << "StrictSettingsSync = True\n"
        << "SyncAllWiiSaves = False\n"
        << "SyncCodes = False\n"
        << "SyncSaves = True\n"
        << "UseIndex = False\n"
        << "WriteSaveData = True\n";
  }
}

bool DetectWiimoteNunchukAttached(const fs::path& user_directory)
{
  std::ifstream in(user_directory / "Config" / "WiimoteNew.ini");
  if (!in)
    return false;
  std::string line;
  int slot = 0;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line == "[Wiimote1]")
      slot = 1;
    else if (!line.empty() && line.front() == '[')
      slot = 0;
    else if (slot == 1 && line.starts_with("Extension ="))
      return line.find("Nunchuk") != std::string::npos;
  }
  return false;
}

bool ApplyPepoMoteWiimoteProfile(const fs::path& user_directory, bool attach_nunchuk = false)
{
  WritePepoMoteDsuConfig(user_directory);
  const fs::path ini_path = user_directory / "Config" / "WiimoteNew.ini";
  std::ofstream out(ini_path, std::ios::trunc);
  if (!out)
    return false;

  out << "[Wiimote1]\n"
      << "Device = DSUClient/0/PepoMote\n"
      << "Source = 1\n"
      << "Buttons/A = Cross | `DInput/0/Keyboard Mouse:Click 0` | `DInput/0/Keyboard Mouse:RETURN`\n"
      << "Buttons/B = Circle | `DInput/0/Keyboard Mouse:Click 1` | `DInput/0/Keyboard Mouse:LSHIFT`\n"
      << "Buttons/1 = Square | `DInput/0/Keyboard Mouse:1`\n"
      << "Buttons/2 = Triangle | `DInput/0/Keyboard Mouse:2`\n"
      << "Buttons/- = Share | `DInput/0/Keyboard Mouse:BACK`\n"
      << "Buttons/+ = Options | `DInput/0/Keyboard Mouse:EQUALS`\n"
      << "Buttons/Home = PS | `DInput/0/Keyboard Mouse:TAB`\n"
      << "D-Pad/Up = `Pad N` | `DInput/0/Keyboard Mouse:UP`\n"
      << "D-Pad/Down = `Pad S` | `DInput/0/Keyboard Mouse:DOWN`\n"
      << "D-Pad/Left = `Pad W` | `DInput/0/Keyboard Mouse:LEFT`\n"
      << "D-Pad/Right = `Pad E` | `DInput/0/Keyboard Mouse:RIGHT`\n"
      << "IMUAccelerometer/Up = `Accel Up`\n"
      << "IMUAccelerometer/Down = `Accel Down`\n"
      << "IMUAccelerometer/Left = `Accel Left`\n"
      << "IMUAccelerometer/Right = `Accel Right`\n"
      << "IMUAccelerometer/Forward = `Accel Forward`\n"
      << "IMUAccelerometer/Backward = `Accel Backward`\n"
      << "IMUGyroscope/Pitch Up = `Gyro Pitch Up`\n"
      << "IMUGyroscope/Pitch Down = `Gyro Pitch Down`\n"
      << "IMUGyroscope/Roll Left = `Gyro Roll Left`\n"
      << "IMUGyroscope/Roll Right = `Gyro Roll Right`\n"
      << "IMUGyroscope/Yaw Left = `Gyro Yaw Left`\n"
      << "IMUGyroscope/Yaw Right = `Gyro Yaw Right`\n"
      << "IMUGyroscope/Dead Zone = 3.\n"
      << "IMUGyroscope/Calibration Period = 0.\n"
      << "IMUIR/Recenter = `Touch Button`\n"
      << "Options/Battery = `Battery`\n"
      << "Extension = " << (attach_nunchuk ? "Nunchuk" : "None") << "\n"
      << "Extension/Attach MotionPlus = True\n"
      << "Nunchuk/Buttons/C = `DInput/0/Keyboard Mouse:LCONTROL`\n"
      << "Nunchuk/Buttons/Z = `DInput/0/Keyboard Mouse:LSHIFT`\n"
      << "Nunchuk/Stick/Up = `DInput/0/Keyboard Mouse:W`\n"
      << "Nunchuk/Stick/Down = `DInput/0/Keyboard Mouse:S`\n"
      << "Nunchuk/Stick/Left = `DInput/0/Keyboard Mouse:A`\n"
      << "Nunchuk/Stick/Right = `DInput/0/Keyboard Mouse:D`\n"
      << "IRPassthrough/Enabled = True\n"
      << "IRPassthrough/Object 1 X = (`Right X+`*32512 + `L2`*255)/32767 - (0.13 + `L3`*0.07 + `R3`*0.18 + `L3`*`R3`*0.09)/2*cos(((`Left X+` - 0.5)*3.14159))\n"
      << "IRPassthrough/Object 1 Y = (`Right Y+`*32512 + `R2`*255)/32767 - (0.13 + `L3`*0.07 + `R3`*0.18 + `L3`*`R3`*0.09)/2*sin(((`Left X+` - 0.5)*3.14159))*1.3333\n"
      << "IRPassthrough/Object 1 Size = if(`Right X-` > 0.999, 0, (1 + `L3` + `R3`*2)/15)\n"
      << "IRPassthrough/Object 2 X = (`Right X+`*32512 + `L2`*255)/32767 + (0.13 + `L3`*0.07 + `R3`*0.18 + `L3`*`R3`*0.09)/2*cos(((`Left X+` - 0.5)*3.14159))\n"
      << "IRPassthrough/Object 2 Y = (`Right Y+`*32512 + `R2`*255)/32767 + (0.13 + `L3`*0.07 + `R3`*0.18 + `L3`*`R3`*0.09)/2*sin(((`Left X+` - 0.5)*3.14159))*1.3333\n"
      << "IRPassthrough/Object 2 Size = if(`Right X-` > 0.999, 0, (1 + `L3` + `R3`*2)/15)\n"
      << "Rumble/Motor = `XInput/0/Gamepad:Motor L`|`XInput/0/Gamepad:Motor R`\n"
      << "[Wiimote2]\n"
      << "Device = DInput/0/Keyboard Mouse\n"
      << "Source = 0\n"
      << "[Wiimote3]\n"
      << "Device = DInput/0/Keyboard Mouse\n"
      << "Source = 0\n"
      << "[Wiimote4]\n"
      << "Device = DInput/0/Keyboard Mouse\n"
      << "Source = 0\n"
      << "[BalanceBoard]\n"
      << "Device = DInput/0/Keyboard Mouse\n"
      << "Source = 0\n";
  return static_cast<bool>(out);
}

bool ApplyWiimoteMode(const fs::path& user_directory, int source_mode, int real_wiimote_count,
                      std::string_view emulated_device, bool attach_nunchuk = false)
{
  WritePepoMoteDsuConfig(user_directory);
  if (source_mode == 3)
    return ApplyPepoMoteWiimoteProfile(user_directory, attach_nunchuk);

  {
    std::string msg;
    moderngekko::frontend::GenerateControllerConfig(user_directory, emulated_device, &msg);
  }

  const fs::path ini_path = user_directory / "Config" / "WiimoteNew.ini";
  std::ifstream in(ini_path);
  if (!in)
    return false;

  std::vector<std::string> lines;
  std::string line;
  int current_slot = 0;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line == "[Wiimote1]")
      current_slot = 1;
    else if (line == "[Wiimote2]")
      current_slot = 2;
    else if (line == "[Wiimote3]")
      current_slot = 3;
    else if (line == "[Wiimote4]")
      current_slot = 4;
    else if (!line.empty() && line.front() == '[')
      current_slot = 0;

    if (current_slot >= 1 && current_slot <= 4 && line.starts_with("Source"))
    {
      int slot_source = 0;
      if (source_mode == 2)
        slot_source = (current_slot <= real_wiimote_count) ? 2 : 0;
      else
        slot_source = (current_slot == 1) ? 1 : 0;
      lines.push_back("Source = " + std::to_string(slot_source));
    }
    else if (current_slot == 1 && line.starts_with("Extension ="))
    {
      lines.push_back(std::string("Extension = ") + (attach_nunchuk ? "Nunchuk" : "None"));
    }
    else
    {
      lines.push_back(line);
    }
  }
  in.close();

  std::ofstream out(ini_path, std::ios::trunc);
  if (!out)
    return false;
  for (const std::string& l : lines)
    out << l << '\n';
  out.close();
  return true;
}

std::vector<ControllerOption> EnumerateControllers()
{
  std::vector<ControllerOption> result;
  std::unordered_map<std::string, int> device_ids;
  int count = 0;
  SDL_JoystickID* joystick_ids = SDL_GetJoysticks(&count);
  for (int i = 0; i < count; ++i)
  {
    const SDL_JoystickID joystick_id = joystick_ids[i];
    const bool gamepad = SDL_IsGamepad(joystick_id);
    const char* name_value =
        gamepad ? SDL_GetGamepadNameForID(joystick_id) : SDL_GetJoystickNameForID(joystick_id);
    const std::string name = name_value && *name_value ? name_value : "Control Desconocido";
    const int device_id = device_ids[name]++;
    if (!gamepad)
      continue;
    ControllerOption option;
    option.label = device_id == 0 ? name : name + " (" + std::to_string(device_id + 1) + ")";
    option.device = "SDL/" + std::to_string(device_id) + "/" + name;
    result.emplace_back(std::move(option));
  }
  SDL_free(joystick_ids);
  return result;
}

int FindController(const std::vector<ControllerOption>& controllers, std::string_view device)
{
  const auto found = std::ranges::find(controllers, device, &ControllerOption::device);
  return found == controllers.end() ? -1 : static_cast<int>(found - controllers.begin());
}

fs::path DefaultUserDirectory()
{
#if defined(_WIN32)
  if (const char* local_app_data = std::getenv("LOCALAPPDATA"))
    return fs::path(local_app_data) / MODERNGEKKO_USER_DIRECTORY_NAME;
#endif
  if (const char* xdg = std::getenv("XDG_DATA_HOME"))
    return fs::path(xdg) / MODERNGEKKO_USER_DIRECTORY_NAME;
  if (const char* home = std::getenv("HOME"))
    return fs::path(home) / ".local/share" / MODERNGEKKO_USER_DIRECTORY_NAME;
  return std::string(MODERNGEKKO_USER_DIRECTORY_NAME) + "-user";
}

fs::path DocumentsDirectory()
{
#if defined(_WIN32)
  if (const char* user_profile = std::getenv("USERPROFILE"))
    return fs::path(user_profile) / "Documents";
#endif
  if (const char* home = std::getenv("HOME"))
    return fs::path(home) / "Documents";
  return fs::current_path();
}

fs::path ExecutableDirectory(const char* argv0)
{
  std::error_code ec;
#if defined(_WIN32)
  wchar_t buf[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, buf, MAX_PATH))
    return fs::path(buf).parent_path();
#endif
  const fs::path executable = fs::weakly_canonical(argv0, ec);
  return ec ? fs::current_path() : executable.parent_path();
}

fs::path DefaultGameFile(const fs::path& user_directory)
{
  return user_directory / "default-game.txt";
}

bool WriteDefaultGame(const fs::path& user_directory, const fs::path& game, std::string* error)
{
  const fs::path destination = DefaultGameFile(user_directory);
  std::error_code ec;
  fs::create_directories(destination.parent_path(), ec);
  std::ofstream file(destination, std::ios::trunc);
  if (!file)
  {
    if (error)
      *error = "No se pudo guardar default-game.txt";
    return false;
  }
  file << game.string() << '\n';
  return true;
}

void ScanDirectoryForDiscs(const fs::path& dir, int max_depth, std::vector<fs::path>& out)
{
  std::error_code ec;
  if (!fs::is_directory(dir, ec))
    return;
  fs::recursive_directory_iterator iterator(dir, fs::directory_options::skip_permission_denied, ec);
  const fs::recursive_directory_iterator end;
  while (iterator != end)
  {
    if (iterator.depth() > max_depth)
      iterator.disable_recursion_pending();
    if (iterator->is_regular_file(ec))
    {
      std::string extension = iterator->path().extension().string();
      std::ranges::transform(extension, extension.begin(),
                             [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (extension == ".wbfs" || extension == ".iso" || extension == ".rvz")
      {
        const fs::path canonical = fs::weakly_canonical(iterator->path(), ec);
        const fs::path candidate = ec ? iterator->path() : canonical;
        if (std::ranges::find(out, candidate) == out.end())
          out.push_back(candidate);
      }
    }
    iterator.increment(ec);
    if (ec)
      ec.clear();
  }
}

std::vector<fs::path> FindDiscImages(const fs::path& release_directory)
{
  std::vector<fs::path> images;
  ScanDirectoryForDiscs(release_directory.parent_path(), 1, images);
  ScanDirectoryForDiscs(release_directory, 1, images);
  ScanDirectoryForDiscs(DocumentsDirectory(), 3, images);
  std::ranges::sort(images, [](const fs::path& a, const fs::path& b) {
    const std::string name_a = a.filename().string();
    const std::string name_b = b.filename().string();
    const bool a_sports = name_a.find("Sports") != std::string::npos || name_a.find("Resort") != std::string::npos;
    const bool b_sports = name_b.find("Sports") != std::string::npos || name_b.find("Resort") != std::string::npos;
    if (a_sports != b_sports)
      return a_sports > b_sports;
    return name_a < name_b;
  });
  return images;
}

bool LinkOrCopyFile(const fs::path& src, const fs::path& dst)
{
  std::error_code ec;
  if (!fs::is_regular_file(src, ec))
    return false;
  fs::create_directories(dst.parent_path(), ec);
  fs::remove(dst, ec);
  ec.clear();
#if defined(_WIN32)
  if (CreateHardLinkW(dst.wstring().c_str(), src.wstring().c_str(), nullptr))
    return true;
#endif
  return fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
}

bool LinkOrCopyTree(const fs::path& src, const fs::path& dst)
{
  std::error_code ec;
  if (fs::is_regular_file(src, ec))
    return LinkOrCopyFile(src, dst);
  if (!fs::is_directory(src, ec))
    return false;

  fs::create_directories(dst, ec);
  fs::recursive_directory_iterator it(src, fs::directory_options::skip_permission_denied, ec);
  const fs::recursive_directory_iterator end;
  while (it != end)
  {
    const fs::path rel = fs::relative(it->path(), src, ec);
    if (!ec && !rel.empty())
    {
      const fs::path target = dst / rel;
      if (it->is_directory(ec))
      {
        fs::create_directories(target, ec);
      }
      else if (it->is_regular_file(ec))
      {
        if (!LinkOrCopyFile(it->path(), target))
          return false;
      }
    }
    ec.clear();
    it.increment(ec);
    if (ec)
      ec.clear();
  }
  return true;
}

bool WritePatchedHeaderFile(const fs::path& src, const fs::path& dst, const char game_id[6],
                            std::string_view title_str, bool disable_disc_verify)
{
  std::ifstream in(src, std::ios::binary);
  if (!in)
    return false;
  std::vector<std::uint8_t> buf((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  if (buf.size() < 0x64)
    return false;

  std::copy_n(game_id, 6, reinterpret_cast<char*>(buf.data()));
  std::fill(buf.begin() + 0x20, buf.begin() + 0x60, 0);
  const std::size_t copy_len = std::min<std::size_t>(title_str.size(), 63);
  std::copy_n(title_str.data(), copy_len, reinterpret_cast<char*>(buf.data() + 0x20));
  if (disable_disc_verify)
  {
    buf[0x60] = 1;
    buf[0x61] = 1;
  }

  std::error_code ec;
  fs::create_directories(dst.parent_path(), ec);
  std::ofstream out(dst, std::ios::binary | std::ios::trunc);
  if (!out)
    return false;
  out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
  return static_cast<bool>(out);
}

bool SynthesizeSubGameFromSp2(const fs::path& sp2_dir, const fs::path& target_dir,
                              std::string_view sub_folder, std::string_view dol_name,
                              const char game_id[6], std::string_view title_str,
                              ExtractionState* state)
{
  std::error_code ec;
  const fs::path sub_dir = sp2_dir / "files" / "US" / "sys" / sub_folder;
  const fs::path src_dol = sub_dir / dol_name;
  if (!fs::is_regular_file(src_dol, ec))
    return false;
  if (fs::is_regular_file(target_dir / "sys" / "main.dol", ec))
    return true;

  if (state)
  {
    std::lock_guard lock(state->mutex);
    state->status = std::string("Preparando ") + std::string(title_str) + " desde el disco 2-en-1...";
  }

  const fs::path staging = target_dir.parent_path() / (std::string(game_id, 6) + ".synthesizing");
  fs::remove_all(staging, ec);
  ec.clear();
  fs::create_directories(staging / "sys", ec);
  fs::create_directories(staging / "disc", ec);
  fs::create_directories(staging / "files", ec);

  for (const char* rel : {"cert.bin", "ticket.bin", "tmd.bin", "disc/region.bin",
                          "sys/apploader.img", "sys/bi2.bin", "sys/fst.bin"})
  {
    if (!LinkOrCopyFile(sp2_dir / rel, staging / rel))
    {
      fs::remove_all(staging, ec);
      return false;
    }
  }
  if (fs::is_regular_file(sp2_dir / "h3.bin", ec))
    LinkOrCopyFile(sp2_dir / "h3.bin", staging / "h3.bin");

  if (!WritePatchedHeaderFile(sp2_dir / "sys" / "boot.bin", staging / "sys" / "boot.bin",
                              game_id, title_str, false) ||
      !WritePatchedHeaderFile(sp2_dir / "disc" / "header.bin", staging / "disc" / "header.bin",
                              game_id, title_str, true))
  {
    fs::remove_all(staging, ec);
    return false;
  }

  if (!LinkOrCopyFile(src_dol, staging / "sys" / "main.dol"))
  {
    fs::remove_all(staging, ec);
    return false;
  }

  for (const char* root_asset : {"banner.tpl", "opening.bnr"})
  {
    const fs::path p = sp2_dir / "files" / root_asset;
    if (fs::is_regular_file(p, ec))
      LinkOrCopyFile(p, staging / "files" / root_asset);
  }
  for (const char* shared_dir : {"HomeButton2", "sys"})
  {
    const fs::path p = sp2_dir / "files" / shared_dir;
    if (fs::is_directory(p, ec))
    {
      if (!LinkOrCopyTree(p, staging / "files" / shared_dir))
      {
        fs::remove_all(staging, ec);
        return false;
      }
    }
  }

  for (const auto& entry : fs::directory_iterator(sub_dir, ec))
  {
    const fs::path fname = entry.path().filename();
    std::string ext = entry.path().extension().string();
    std::ranges::transform(ext, ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (fname == dol_name || ext == ".dol")
      continue;
    if (!LinkOrCopyTree(entry.path(), staging / "files" / fname))
    {
      fs::remove_all(staging, ec);
      return false;
    }
  }

  fs::remove_all(target_dir, ec);
  ec.clear();
  fs::rename(staging, target_dir, ec);
  if (ec)
  {
    fs::remove_all(staging, ec);
    return false;
  }
  return true;
}

bool ExtractDisc(const fs::path& image, const fs::path& project_root, ExtractionState* state)
{
  auto fail = [&](std::string message)
  {
    std::lock_guard lock(state->mutex);
    state->error = std::move(message);
    state->running = false;
    return false;
  };

  {
    std::lock_guard lock(state->mutex);
    state->status = "Abriendo imagen de disco: " + image.filename().string() + "...";
  }

  std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(image.string());
  if (!volume)
    return fail("No se pudo abrir el archivo de disco. Verifica que sea un ISO, RVZ o WBFS válido.");

  std::vector<DiscIO::Partition> partitions = volume->GetPartitions();
  if (partitions.empty())
    partitions.push_back(volume->GetGamePartition());

  const fs::path base_extracted = project_root / "extracted";
  std::error_code ec;
  fs::create_directories(base_extracted, ec);

  unsigned total_files = 0;
  struct PartitionTask
  {
    DiscIO::Partition partition;
    std::string disc_id;
    fs::path output_dir;
  };
  std::vector<PartitionTask> tasks;

  for (const DiscIO::Partition& part : partitions)
  {
    const DiscIO::FileSystem* fs_ptr = volume->GetFileSystem(part);
    if (!fs_ptr || !fs_ptr->IsValid())
      continue;
    std::string id = volume->GetGameID(part);
    fs::path out_dir;
    if (id == "SP2E01")
      out_dir = base_extracted / "sp2e01";
    else if (id == "RSPE01")
      out_dir = base_extracted / "wii_sports";
    else if (id == "RZTE01")
      out_dir = base_extracted / "wii_sports_resort";
    else
      continue;

    total_files += std::max(1u, fs_ptr->GetRoot().GetTotalChildren());
    tasks.push_back({part, id, out_dir});
  }

  if (tasks.empty())
  {
    return fail("El disco seleccionado no contiene Wii Sports (RSPE01), Wii Sports Resort (RZTE01) ni el Menú 2-en-1 (SP2E01).");
  }

  state->total = std::max(1u, total_files);
  state->completed = 0;

  for (const auto& task : tasks)
  {
    if (fs::is_regular_file(task.output_dir / "sys" / "main.dol", ec))
    {
      const DiscIO::FileSystem* fs_ptr = volume->GetFileSystem(task.partition);
      if (fs_ptr)
        state->completed += std::max(1u, fs_ptr->GetRoot().GetTotalChildren());
      std::lock_guard lock(state->mutex);
      state->status = "Partición " + task.disc_id + " ya extraída y verificada.";
      continue;
    }

    const fs::path staging = task.output_dir.parent_path() / (task.disc_id + ".extracting");
    fs::remove_all(staging, ec);
    fs::create_directories(staging / "files", ec);
    {
      std::lock_guard lock(state->mutex);
      state->status = "Extrayendo datos de sistema de " + task.disc_id + "...";
    }
    if (!DiscIO::ExportSystemData(*volume, task.partition, staging.string()))
    {
      fs::remove_all(staging, ec);
      return fail("Error extrayendo el sistema de la partición " + task.disc_id);
    }
    const DiscIO::FileSystem* fs_ptr = volume->GetFileSystem(task.partition);
    DiscIO::ExportDirectory(*volume, task.partition, fs_ptr->GetRoot(), true, "",
                            (staging / "files").string(),
                            [state, &task](const std::string& path)
                            {
                              ++state->completed;
                              std::lock_guard lock(state->mutex);
                              state->status = "[" + task.disc_id + "] Extrayendo " + path;
                              return false;
                            });
    fs::remove_all(task.output_dir, ec);
    ec.clear();
    fs::rename(staging, task.output_dir, ec);
    if (ec)
      return fail("No se pudo mover la partición extraída " + task.disc_id + ": " + ec.message());
  }

  const fs::path sp2_dir = base_extracted / "sp2e01";
  if (fs::is_regular_file(sp2_dir / "sys" / "main.dol", ec))
  {
    SynthesizeSubGameFromSp2(sp2_dir, base_extracted / "wii_sports", "sports", "SportsPackUP.dol",
                             "RSPE01", "Wii Sports (PC Port)", state);
    SynthesizeSubGameFromSp2(sp2_dir, base_extracted / "wii_sports_resort", "resort",
                             "WiiSports2P.dol", "RZTE01", "Wii Sports Resort (PC Port)", state);
  }

  const bool all_three_ready =
      fs::is_regular_file(base_extracted / "wii_sports" / "sys" / "main.dol", ec) &&
      fs::is_regular_file(base_extracted / "wii_sports_resort" / "sys" / "main.dol", ec) &&
      fs::is_regular_file(base_extracted / "sp2e01" / "sys" / "main.dol", ec);

  {
    std::lock_guard lock(state->mutex);
    state->finished_game = tasks.front().output_dir;
    if (all_three_ready)
    {
      state->status =
          "Verificación completada: Wii Sports, Wii Sports Resort y el Canal 2-en-1 están listos para jugar.";
    }
    else
    {
      state->status = "Verificación completada: Las " + std::to_string(tasks.size()) +
                      " particiones del disco están listas para jugar.";
    }
  }
  state->running = false;
  return true;
}

void SDLCALL FileDialogCallback(void* userdata, const char* const* filelist, int)
{
  auto* state = static_cast<DialogState*>(userdata);
  std::lock_guard lock(state->mutex);
  if (!filelist)
    state->error = SDL_GetError();
  else if (filelist[0])
    state->selected = filelist[0];
}

fs::path SiblingRunner(const fs::path& release_directory)
{
  fs::path runner = MODERNGEKKO_RUNNER_FILENAME;
#if defined(_WIN32)
  runner += ".exe";
#endif
  const fs::path sibling = release_directory / runner;
  return fs::is_regular_file(sibling) ? sibling : runner;
}

const char* FriendlyResolutionLabel(std::string_view res)
{
  if (res == "auto")
    return "Auto (Ajustar a tu monitor)";
  if (res == "640x528")
    return "480p Nativo Wii (640x528 — 1x)";
  if (res == "1280x720")
    return "720p HD (1280x720 — 2x)";
  if (res == "1366x768")
    return "768p Laptop HD (1366x768 — 2x)";
  if (res == "1600x900")
    return "900p HD+ (1600x900 — 2x)";
  if (res == "1680x1050")
    return "1050p 16:10 (1680x1050 — 3x)";
  if (res == "1920x1080")
    return "1080p Full HD (1920x1080 — 3x)";
  if (res == "1920x1200")
    return "1200p 16:10 (1920x1200 — 3x)";
  if (res == "2560x1080")
    return "1080p Ultrawide 21:9 (2560x1080 — 3x)";
  if (res == "2560x1440")
    return "1440p Quad HD / 2K (2560x1440 — 4x)";
  if (res == "3440x1440")
    return "1440p Ultrawide 21:9 (3440x1440 — 4x)";
  if (res == "3200x1800")
    return "1800p QHD+ (3200x1800 — 5x)";
  if (res == "3840x2160")
    return "2160p Ultra HD / 4K (3840x2160 — 6x)";
  if (res == "5120x2880")
    return "2880p 5K (5120x2880 — 8x)";
  if (res == "7680x4320")
    return "4320p 8K (7680x4320 — 12x)";
  return res.data();
}

const char* ShortResolutionTag(std::string_view res)
{
  if (res == "auto")
    return "Auto";
  if (res == "640x528")
    return "480p";
  if (res == "1280x720")
    return "720p";
  if (res == "1366x768")
    return "768p";
  if (res == "1600x900")
    return "900p";
  if (res == "1680x1050")
    return "1050p";
  if (res == "1920x1080")
    return "1080p";
  if (res == "1920x1200")
    return "1200p";
  if (res == "2560x1080")
    return "UW1080";
  if (res == "2560x1440")
    return "1440p";
  if (res == "3440x1440")
    return "UW1440";
  if (res == "3200x1800")
    return "1800p";
  if (res == "3840x2160")
    return "4K";
  if (res == "5120x2880")
    return "5K";
  if (res == "7680x4320")
    return "8K";
  return res.data();
}

// ============================================================================
// Wii Console Light Porcelain Theme & Vector Iconography
// ============================================================================
void ApplyWiiConsoleStyle(float scale)
{
  ImGuiStyle& style = ImGui::GetStyle();
  style = ImGuiStyle();
  ImGui::StyleColorsLight(&style);

  style.WindowPadding = ImVec2(0.0f, 0.0f);
  style.FramePadding = ImVec2(12.0f, 8.0f);
  style.CellPadding = ImVec2(12.0f, 8.0f);
  style.ItemSpacing = ImVec2(14.0f, 10.0f);
  style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
  style.ScrollbarSize = 11.0f;
  style.GrabMinSize = 14.0f;

  style.WindowBorderSize = 0.0f;
  style.ChildBorderSize = 1.0f;
  style.PopupBorderSize = 1.0f;
  style.FrameBorderSize = 1.0f;

  style.WindowRounding = 0.0f;
  style.ChildRounding = 16.0f;
  style.FrameRounding = 10.0f;
  style.PopupRounding = 12.0f;
  style.ScrollbarRounding = 8.0f;
  style.GrabRounding = 10.0f;

  ImVec4* c = style.Colors;
  c[ImGuiCol_Text] = ImVec4(0.16f, 0.21f, 0.27f, 1.00f);
  c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.52f, 0.60f, 1.00f);
  c[ImGuiCol_WindowBg] = ImVec4(0.94f, 0.96f, 0.98f, 1.00f);
  c[ImGuiCol_ChildBg] = ImVec4(0.99f, 0.995f, 1.00f, 0.94f);
  c[ImGuiCol_PopupBg] = ImVec4(0.99f, 0.995f, 1.00f, 0.99f);
  c[ImGuiCol_Border] = ImVec4(0.78f, 0.84f, 0.90f, 0.90f);
  c[ImGuiCol_FrameBg] = ImVec4(0.93f, 0.955f, 0.98f, 1.00f);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.87f, 0.93f, 0.98f, 1.00f);
  c[ImGuiCol_FrameBgActive] = ImVec4(0.82f, 0.90f, 0.97f, 1.00f);
  c[ImGuiCol_CheckMark] = ImVec4(0.00f, 0.60f, 0.80f, 1.00f);
  c[ImGuiCol_SliderGrab] = ImVec4(0.12f, 0.68f, 0.88f, 1.00f);
  c[ImGuiCol_SliderGrabActive] = ImVec4(0.00f, 0.55f, 0.78f, 1.00f);
  c[ImGuiCol_Button] = ImVec4(0.92f, 0.95f, 0.98f, 1.00f);
  c[ImGuiCol_ButtonHovered] = ImVec4(0.84f, 0.92f, 0.98f, 1.00f);
  c[ImGuiCol_ButtonActive] = ImVec4(0.75f, 0.88f, 0.96f, 1.00f);
  c[ImGuiCol_Header] = ImVec4(0.16f, 0.68f, 0.89f, 0.20f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.16f, 0.68f, 0.89f, 0.30f);
  c[ImGuiCol_HeaderActive] = ImVec4(0.16f, 0.68f, 0.89f, 0.42f);
  c[ImGuiCol_Separator] = ImVec4(0.82f, 0.87f, 0.92f, 0.90f);
  c[ImGuiCol_PlotHistogram] = ImVec4(0.08f, 0.68f, 0.88f, 1.00f);
  c[ImGuiCol_TableHeaderBg] = ImVec4(0.91f, 0.94f, 0.97f, 1.00f);
  c[ImGuiCol_TableRowBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.50f);
  c[ImGuiCol_TableRowBgAlt] = ImVec4(0.95f, 0.97f, 0.99f, 0.80f);

  style.ScaleAllSizes(scale);
}

void DrawWiiBackground(ImDrawList* dl, ImVec2 origin, ImVec2 size, float scale)
{
  const ImVec2 br(origin.x + size.x, origin.y + size.y);
  dl->AddRectFilledMultiColor(origin, br, kColBgTop, kColBgTop, kColBgBot, kColBgBot);

  // Subtle horizontal Wii System Menu pinstripes
  const float step = std::max(3.0f, std::round(4.0f * scale));
  for (float y = origin.y; y < br.y; y += step * 2.0f)
  {
    dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(br.x, std::min(br.y, y + step * 0.5f)),
                      kColStripe);
  }
}

void DrawWiiConsoleLogoMark(ImDrawList* dl, ImVec2 center, float radius, float scale, float time_sec)
{
  // Clean Wii Optical Disc + glowing cyan disc-slot slit
  const float pulse = 0.72f + 0.28f * std::sin(time_sec * 2.1f);
  dl->AddCircleFilled(center, radius + 3.0f * scale,
                      IM_COL32(38, 184, 236, static_cast<int>(26 * pulse)), 40);
  dl->AddCircleFilled(center, radius, IM_COL32(252, 254, 255, 255), 40);
  dl->AddCircle(center, radius, IM_COL32(182, 198, 214, 255), 40, 1.6f * scale);
  dl->AddCircle(center, radius * 0.42f, IM_COL32(170, 212, 232, 220), 28, 1.3f * scale);
  dl->AddCircleFilled(center, radius * 0.22f, IM_COL32(226, 234, 243, 255), 24);
  dl->AddCircle(center, radius * 0.22f, IM_COL32(150, 175, 198, 255), 24, 1.1f * scale);

  // Iconic illuminated Wii blue disc-slot bar underneath/right
  const float bar_w = radius * 1.45f;
  const float bar_h = 3.2f * scale;
  dl->AddRectFilled(
      ImVec2(center.x - bar_w * 0.5f, center.y + radius + 3.0f * scale),
      ImVec2(center.x + bar_w * 0.5f, center.y + radius + 3.0f * scale + bar_h),
      IM_COL32(32, 186, 238, static_cast<int>(190 + 65 * pulse)), bar_h * 0.5f);
}

void DrawSpeakerIcon(ImDrawList* dl, ImVec2 center, float size, bool muted, float time_sec)
{
  const ImU32 col = muted ? IM_COL32(138, 150, 166, 255) : kColCyan;
  const float r = size * 0.42f;
  // Speaker body
  dl->AddRectFilled(ImVec2(center.x - r * 0.85f, center.y - r * 0.34f),
                    ImVec2(center.x - r * 0.35f, center.y + r * 0.34f), col, 1.5f);
  const ImVec2 cone[4] = {
      ImVec2(center.x - r * 0.42f, center.y - r * 0.34f),
      ImVec2(center.x + r * 0.14f, center.y - r * 0.72f),
      ImVec2(center.x + r * 0.14f, center.y + r * 0.72f),
      ImVec2(center.x - r * 0.42f, center.y + r * 0.34f),
  };
  dl->AddConvexPolyFilled(cone, 4, col);

  if (muted)
  {
    dl->AddLine(ImVec2(center.x - r * 0.85f, center.y - r * 0.85f),
                ImVec2(center.x + r * 0.88f, center.y + r * 0.85f),
                IM_COL32(210, 74, 74, 245), std::max(2.0f, size * 0.11f));
  }
  else
  {
    const int a1 = 165 + static_cast<int>(70 * std::sin(time_sec * 3.5f));
    const int a2 = 135 + static_cast<int>(70 * std::sin(time_sec * 3.5f - 1.1f));
    dl->PathClear();
    dl->PathArcTo(ImVec2(center.x + r * 0.10f, center.y), r * 0.48f, -0.78f, 0.78f, 12);
    dl->PathStroke(IM_COL32(0, 168, 220, a1), 0, std::max(1.7f, size * 0.085f));
    dl->PathClear();
    dl->PathArcTo(ImVec2(center.x + r * 0.10f, center.y), r * 0.86f, -0.78f, 0.78f, 14);
    dl->PathStroke(IM_COL32(43, 186, 236, a2), 0, std::max(1.7f, size * 0.085f));
  }
}

void DrawSpinningWiiDisc(ImDrawList* dl, ImVec2 c, float radius, float scale, float angle)
{
  dl->AddCircleFilled(ImVec2(c.x, c.y + 4.0f * scale), radius * 1.03f, IM_COL32(24, 58, 92, 28), 56);
  dl->AddCircleFilled(c, radius, IM_COL32(245, 249, 253, 255), 56);
  dl->AddCircle(c, radius, IM_COL32(168, 192, 214, 255), 56, 2.0f * scale);

  // Subtle rotating iridescent highlight wedge
  for (int w = 0; w < 2; ++w)
  {
    const float a0 = angle + static_cast<float>(w) * kPi;
    const float a1 = a0 + 0.55f;
    dl->PathClear();
    dl->PathLineTo(c);
    dl->PathArcTo(c, radius * 0.96f, a0, a1, 16);
    dl->PathFillConvex(IM_COL32(150, 222, 250, 58));
  }

  dl->AddCircle(c, radius * 0.42f, IM_COL32(170, 206, 230, 220), 40, 1.5f * scale);
  dl->AddCircleFilled(c, radius * 0.25f, IM_COL32(38, 184, 236, 55), 32);
  dl->AddCircleFilled(c, radius * 0.16f, IM_COL32(236, 243, 250, 255), 28);
  dl->AddCircle(c, radius * 0.16f, IM_COL32(138, 174, 204, 255), 28, 1.4f * scale);
}

void DrawChannelStageArt(ImDrawList* dl, ImVec2 p0, ImVec2 p1, std::size_t idx,
                         const WiiLauncherTextures& tex, float scale, float time_sec)
{
  const float w = p1.x - p0.x;
  const float h = p1.y - p0.y;
  const float round = 18.0f * scale;

  dl->PushClipRect(p0, p1, true);

  if (idx == 0)
  {
    // Wii Sports
    if (tex.btn_sports)
    {
      dl->AddImageRounded(reinterpret_cast<ImTextureID>(tex.btn_sports), p0, p1,
                          ImVec2(0.03f, 0.03f), ImVec2(0.97f, 0.97f),
                          IM_COL32(255, 255, 255, 255), round);
    }
    else
    {
      dl->AddRectFilledMultiColor(p0, p1, IM_COL32(236, 244, 251, 255), IM_COL32(248, 251, 255, 255),
                                  IM_COL32(226, 237, 248, 255), IM_COL32(238, 245, 252, 255));
    }

    if (tex.logo_sports)
    {
      const float target_w = w * 0.78f;
      const float aspect = static_cast<float>(tex.logo_sports_h) /
                           static_cast<float>(std::max(1, tex.logo_sports_w));
      const float target_h = target_w * aspect;
      const ImVec2 l0(p0.x + (w - target_w) * 0.5f, p0.y + (h - target_h) * 0.5f);
      const ImVec2 l1(l0.x + target_w, l0.y + target_h);
      dl->AddImage(reinterpret_cast<ImTextureID>(tex.logo_sports), l0, l1);
    }
  }
  else if (idx == 1)
  {
    // Wii Sports Resort
    if (tex.btn_resort)
    {
      dl->AddImageRounded(reinterpret_cast<ImTextureID>(tex.btn_resort), p0, p1,
                          ImVec2(0.03f, 0.03f), ImVec2(0.97f, 0.97f),
                          IM_COL32(255, 255, 255, 255), round);
    }
    else
    {
      dl->AddRectFilledMultiColor(p0, p1, IM_COL32(26, 108, 198, 255), IM_COL32(60, 152, 228, 255),
                                  IM_COL32(142, 224, 246, 255), IM_COL32(106, 206, 238, 255));
    }

    // Feathered soft white mist behind Resort logo so sky & ocean blend naturally
    dl->AddRectFilledMultiColor(
        ImVec2(p0.x, p0.y + h * 0.22f), ImVec2(p1.x, p0.y + h * 0.42f),
        IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0),
        IM_COL32(255, 255, 255, 175), IM_COL32(255, 255, 255, 175));
    dl->AddRectFilled(
        ImVec2(p0.x, p0.y + h * 0.42f), ImVec2(p1.x, p0.y + h * 0.62f),
        IM_COL32(255, 255, 255, 175));
    dl->AddRectFilledMultiColor(
        ImVec2(p0.x, p0.y + h * 0.62f), ImVec2(p1.x, p0.y + h * 0.80f),
        IM_COL32(255, 255, 255, 175), IM_COL32(255, 255, 255, 175),
        IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));

    if (tex.logo_resort)
    {
      const float target_w = w * 0.72f;
      const float aspect = static_cast<float>(tex.logo_resort_h) /
                           static_cast<float>(std::max(1, tex.logo_resort_w));
      const float target_h = target_w * aspect;
      const ImVec2 l0(p0.x + (w - target_w) * 0.5f, p0.y + (h - target_h) * 0.5f);
      const ImVec2 l1(l0.x + target_w, l0.y + target_h);
      dl->AddImage(reinterpret_cast<ImTextureID>(tex.logo_resort), l0, l1);
    }
  }
  else
  {
    // Disc Channel 2-en-1 (SP2E01)
    dl->AddRectFilledMultiColor(
        p0, p1,
        IM_COL32(226, 238, 250, 255), IM_COL32(246, 250, 255, 255),
        IM_COL32(218, 234, 248, 255), IM_COL32(236, 245, 254, 255));

    const ImVec2 disc_c(p0.x + w * 0.50f, p0.y + h * 0.44f);
    DrawSpinningWiiDisc(dl, disc_c, h * 0.34f, scale, time_sec * 0.45f);

    if (tex.logo_sports && tex.logo_resort)
    {
      const float mw = w * 0.35f;
      const float sh = mw * (static_cast<float>(tex.logo_sports_h) /
                             static_cast<float>(std::max(1, tex.logo_sports_w)));
      const float rh = mw * (static_cast<float>(tex.logo_resort_h) /
                             static_cast<float>(std::max(1, tex.logo_resort_w)));
      const float pill_y = p1.y - std::max(sh, rh) - 18.0f * scale;
      dl->AddRectFilled(ImVec2(p0.x + 12.0f * scale, pill_y - 7.0f * scale),
                        ImVec2(p1.x - 12.0f * scale, p1.y - 9.0f * scale),
                        IM_COL32(255, 255, 255, 224), 11.0f * scale);
      dl->AddImage(reinterpret_cast<ImTextureID>(tex.logo_sports),
                   ImVec2(p0.x + 22.0f * scale, pill_y + (rh - sh) * 0.5f),
                   ImVec2(p0.x + 22.0f * scale + mw, pill_y + (rh + sh) * 0.5f));
      dl->AddLine(ImVec2(p0.x + w * 0.5f, pill_y + 2.0f * scale),
                  ImVec2(p0.x + w * 0.5f, pill_y + rh - 2.0f * scale),
                  IM_COL32(180, 198, 218, 200), 1.3f * scale);
      dl->AddImage(reinterpret_cast<ImTextureID>(tex.logo_resort),
                   ImVec2(p1.x - 22.0f * scale - mw, pill_y),
                   ImVec2(p1.x - 22.0f * scale, pill_y + rh));
    }
  }

  // Glossy top glass highlight
  dl->AddRectFilledMultiColor(
      p0, ImVec2(p1.x, p0.y + h * 0.24f),
      IM_COL32(255, 255, 255, 58), IM_COL32(255, 255, 255, 58),
      IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));

  dl->PopClipRect();
  dl->AddRect(p0, p1, IM_COL32(196, 210, 224, 210), round, 0, 1.2f * scale);
}

void DrawWiiBottomTray(ImDrawList* dl, ImVec2 win_pos, ImVec2 win_size, float tray_h, float scale)
{
  const float x0 = win_pos.x;
  const float x1 = win_pos.x + win_size.x;
  const float y_bot = win_pos.y + win_size.y;
  const float y_hi = y_bot - tray_h;
  const float y_mid = y_bot - tray_h * 0.64f;
  const float w = win_size.x;

  // Build smooth curved Wii System Menu tray polygon along the top profile
  std::vector<ImVec2> top_curve;
  top_curve.reserve(65);
  for (int i = 0; i <= 64; ++i)
  {
    const float u = static_cast<float>(i) / 64.0f;
    const float x = x0 + w * u;
    float shoulder = 0.0f;
    if (u < 0.26f)
    {
      const float k = (0.26f - u) / 0.26f;
      shoulder = 0.5f - 0.5f * std::cos(k * kPi);
    }
    else if (u > 0.74f)
    {
      const float k = (u - 0.74f) / 0.26f;
      shoulder = 0.5f - 0.5f * std::cos(k * kPi);
    }
    const float y = y_mid - (y_mid - y_hi) * shoulder;
    top_curve.emplace_back(x, y);
  }

  std::vector<ImVec2> poly = top_curve;
  poly.emplace_back(x1, y_bot);
  poly.emplace_back(x0, y_bot);
  dl->AddConcavePolyFilled(poly.data(), static_cast<int>(poly.size()), IM_COL32(216, 225, 236, 248));

  // Crisp signature Wii cyan underline tracing the tray curve
  dl->AddPolyline(top_curve.data(), static_cast<int>(top_curve.size()),
                  IM_COL32(43, 186, 236, 220), 0, 2.2f * scale);
}

} // namespace

int main(int argc, char** argv)
{
  bool use_wayland = false;
  bool check_audio = false;
  bool test_waveout = false;
  std::optional<fs::path> extract_only;
  std::optional<fs::path> screenshot_path;
  int initial_tab = 0;

  for (int i = 1; i < argc; ++i)
  {
    const std::string_view arg = argv[i];
    if (arg == "-X11" || arg == "--x11")
      use_wayland = false;
    else if (arg == "--wayland")
      use_wayland = true;
    else if (arg == "--extract" && i + 1 < argc)
      extract_only = argv[++i];
    else if (arg == "--screenshot" && i + 1 < argc)
      screenshot_path = argv[++i];
    else if (arg == "--check-audio")
      check_audio = true;
    else if (arg == "--test-waveout")
      test_waveout = true;
    else if (arg == "--tab" && i + 1 < argc)
      initial_tab = std::clamp(std::atoi(argv[++i]), 0, 5);
  }

  const fs::path exe_dir = ExecutableDirectory(argv[0]);
  fs::path release_directory = exe_dir;
  fs::path project_root = exe_dir.parent_path();
  std::error_code dir_ec;
  if (fs::is_directory(exe_dir / "port_pc", dir_ec))
  {
    project_root = exe_dir;
    release_directory = exe_dir / "port_pc";
  }
  else if (fs::is_directory(exe_dir / "extracted", dir_ec))
  {
    project_root = exe_dir;
  }
  else if (fs::is_directory(exe_dir.parent_path() / "extracted", dir_ec))
  {
    project_root = exe_dir.parent_path();
  }

  std::error_code portable_ec;
  fs::path user_directory = DefaultUserDirectory();
  if (fs::is_directory(release_directory / "Sys", portable_ec) ||
      fs::is_directory(release_directory / "user", portable_ec))
  {
    fs::create_directories(release_directory / "user", portable_ec);
    if (fs::is_directory(release_directory / "user", portable_ec))
      user_directory = release_directory / "user";
  }

  if (extract_only)
  {
    ExtractionState extraction;
    extraction.running = true;
    const bool success = ExtractDisc(*extract_only, project_root, &extraction);
    std::lock_guard lock(extraction.mutex);
    if (!success)
      std::cerr << "extraction failed: " << extraction.error << '\n';
    else
      std::cout << extraction.status << '\n';
    return success ? 0 : 1;
  }

  if (check_audio)
  {
    int ok_count = 0;
    for (int t = 0; t < static_cast<int>(BGM_TRACKS.size()); ++t)
    {
      DecodedTrack tr;
      const fs::path p = project_root / "extracted" / BGM_TRACKS[t].relative_path;
      const bool ok = DecodeBrstmFile(p, &tr);
      std::fprintf(stderr, "[audio-check] track %d (%s): %s frames=%u loop=%u\n", t,
                   BGM_TRACKS[t].short_name, ok ? "BRSTM_OK" : "FAIL", tr.total_frames,
                   tr.loop_start_frame);
      if (ok && tr.total_frames > 0)
        ++ok_count;
    }
    return ok_count == static_cast<int>(BGM_TRACKS.size()) ? 0 : 1;
  }

  if (test_waveout)
  {
    WiiAudioEngine eng;
    LauncherAudioSettings cfg{};
    cfg.track_index = 0;
    cfg.muted = false;
    cfg.volume = 0.001f;
    eng.Init(project_root / "extracted", cfg);
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    const bool is_open = eng.audio_open.load(std::memory_order_acquire);
    const std::uint64_t frames = eng.rendered_frames.load(std::memory_order_relaxed);
    std::uint32_t cursor = 0;
    {
      std::lock_guard lock(eng.mutex);
      cursor = eng.play_cursor;
    }
    const std::uint32_t mm = eng.last_mmresult.load(std::memory_order_relaxed);
    std::fprintf(stderr,
                 "[waveout-test] open=%d mmresult=%u rendered_frames=%llu play_cursor=%u\n",
                 is_open ? 1 : 0, mm, static_cast<unsigned long long>(frames), cursor);
    eng.Shutdown();
    return (is_open && frames >= 4800) ? 0 : 1;
  }

  auto config = moderngekko::frontend::LoadConfig(user_directory, true);
  if (!config)
  {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Error en config.ini", config.error.c_str(),
                             nullptr);
    return 2;
  }

  SDL_setenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1", 0);
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))
    return 1;

  const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  SDL_WindowFlags win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (screenshot_path)
    win_flags |= SDL_WINDOW_HIDDEN;

  SDL_Window* window =
      SDL_CreateWindow("WuhuCompiled — Menú Wii Nativo",
                       static_cast<int>(1140 * scale), static_cast<int>(700 * scale), win_flags);
  if (!window)
  {
    SDL_Quit();
    return 1;
  }

  const fs::path assets_dir = release_directory / "assets";
  if (SDL_Surface* icon_surf = SDL_LoadBMP((assets_dir / "icon.bmp").string().c_str()))
  {
    SDL_SetWindowIcon(window, icon_surf);
    SDL_DestroySurface(icon_surf);
  }
#if defined(_WIN32)
  if (HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
          SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)))
  {
    BOOL dark_mode = FALSE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_mode,
                          sizeof(dark_mode));
    COLORREF caption_color = RGB(242, 246, 251);
    DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &caption_color, sizeof(caption_color));
    COLORREF text_color = RGB(44, 56, 70);
    DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/, &text_color, sizeof(text_color));
  }
#endif

  SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
  if (!renderer)
  {
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 1;
  }
  SDL_SetRenderVSync(renderer, 1);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.IniFilename = nullptr;

  static const ImWchar wii_glyph_ranges[] = {
      0x0020, 0x00FF,
      0x2010, 0x2027,
      0,
  };

  ImFont* font_regular = nullptr;
  ImFont* font_semibold = nullptr;
  ImFont* font_card_title = nullptr;
  ImFont* font_hero = nullptr;
  ImFont* font_small = nullptr;
  ImFont* font_clock = nullptr;
  {
    const char* regular_ttf = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* bold_ttf = "C:\\Windows\\Fonts\\segoeuib.ttf";
    std::error_code ec;
    if (fs::is_regular_file(regular_ttf, ec) && fs::is_regular_file(bold_ttf, ec))
    {
      font_regular = io.Fonts->AddFontFromFileTTF(regular_ttf, std::round(16.0f * scale), nullptr,
                                                  wii_glyph_ranges);
      font_semibold = io.Fonts->AddFontFromFileTTF(bold_ttf, std::round(16.0f * scale), nullptr,
                                                   wii_glyph_ranges);
      font_card_title = io.Fonts->AddFontFromFileTTF(bold_ttf, std::round(21.0f * scale), nullptr,
                                                     wii_glyph_ranges);
      font_hero = io.Fonts->AddFontFromFileTTF(bold_ttf, std::round(24.0f * scale), nullptr,
                                               wii_glyph_ranges);
      font_small = io.Fonts->AddFontFromFileTTF(regular_ttf, std::round(13.5f * scale), nullptr,
                                                wii_glyph_ranges);
      font_clock = io.Fonts->AddFontFromFileTTF(bold_ttf, std::round(27.0f * scale), nullptr,
                                                wii_glyph_ranges);
    }
  }

  ApplyWiiConsoleStyle(scale);
  ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  WiiLauncherTextures wii_art;
  LoadOfficialWiiArt(renderer, project_root / "extracted", &wii_art);
  if (SDL_Surface* mark_surf = SDL_LoadBMP((assets_dir / "logo_mark.bmp").string().c_str()))
  {
    wii_art.logo_mark = SDL_CreateTextureFromSurface(renderer, mark_surf);
    SDL_DestroySurface(mark_surf);
    if (wii_art.logo_mark)
      SDL_SetTextureScaleMode(wii_art.logo_mark, SDL_SCALEMODE_LINEAR);
  }

  LauncherAudioSettings audio_cfg = LoadLauncherAudioSettings(user_directory);
  WiiAudioEngine audio_engine;
  if (!screenshot_path)
    audio_engine.Init(project_root / "extracted", audio_cfg);

  std::vector<fs::path> images = FindDiscImages(release_directory);
  std::optional<fs::path> selected_image =
      images.empty() ? std::nullopt : std::optional<fs::path>(images.front());

  const auto& resolutions = moderngekko::frontend::SupportedResolutions();
  const auto& graphics_backends = moderngekko::frontend::SupportedGraphicsBackends();
  bool show_fps_in_title = config.show_fps_in_title;
  bool fullscreen = config.fullscreen;

  std::uint8_t current_lang_id = ReadWiiSystemLanguage(user_directory);
  int language_index = 0;
  for (std::size_t i = 0; i < GAME_LANGUAGES.size(); ++i)
  {
    if (GAME_LANGUAGES[i].sysconf_id == current_lang_id)
      language_index = static_cast<int>(i);
  }

  int wiimote_source_mode = 1;
  int real_wiimote_count = 1;
  ReadWiimoteMode(user_directory, &wiimote_source_mode, &real_wiimote_count);
  bool attach_nunchuk = DetectWiimoteNunchukAttached(user_directory);
  WritePepoMoteDsuConfig(user_directory);

  AdvancedGfxSettings adv_gfx = LoadAdvancedGfxSettings(user_directory);
  std::optional<fs::path> pepomote_exe = FindPepoMoteExecutable(release_directory);
  bool pepomote_running = IsPepoMoteProcessRunning();
  Uint64 last_pepomote_poll_ms = SDL_GetTicks();

  std::array<char, 31> netplay_nickname{};
  std::array<char, 256> netplay_address{};
  std::snprintf(netplay_nickname.data(), netplay_nickname.size(), "%s",
                config.netplay_nickname.c_str());
  std::snprintf(netplay_address.data(), netplay_address.size(), "%s",
                config.netplay_address.c_str());
  int netplay_port = config.netplay_port;
  bool automatic_buffer = config.netplay_buffer == "auto";
  int manual_buffer = automatic_buffer ? 5 : std::stoi(config.netplay_buffer);
  int netplay_game_index = 1;

  int resolution_index = 2;
  for (std::size_t i = 0; i < resolutions.size(); ++i)
  {
    if (config.resolution == resolutions[i].text)
      resolution_index = static_cast<int>(i);
  }
  int graphics_backend_index = 0;
  for (std::size_t i = 0; i < graphics_backends.size(); ++i)
  {
    if (config.graphics_backend == graphics_backends[i].value)
      graphics_backend_index = static_cast<int>(i);
  }

  DialogState dialog;
  std::vector<ControllerOption> controllers = EnumerateControllers();
  std::vector<std::string> configured_controllers =
      moderngekko::frontend::ReadConfiguredControllers(user_directory);
  std::string selected_controller =
      configured_controllers.empty() ? config.controller : configured_controllers.front();
  if (selected_controller.empty() || selected_controller == "DSUClient/0/PepoMote")
    selected_controller = "DInput/0/Keyboard Mouse";
  int controller_index = FindController(controllers, selected_controller);
  std::string controller_status =
      (wiimote_source_mode == 3)
          ? "PepoMote Activo (Giroscopio MotionPlus + Puntero IR)"
          : (wiimote_source_mode == 2)
                ? "Control Wii Original Activo (Bluetooth / DolphinBar)"
                : "Modo PC Activo (Teclado, Ratón y Mando)";

  const auto save_current_config = [&]() -> bool
  {
    config.graphics_backend = graphics_backends[graphics_backend_index].value;
    config.resolution = resolutions[resolution_index].text;
    config.fullscreen = fullscreen;
    config.show_fps_in_title = show_fps_in_title;
    config.controller = selected_controller;
    if (config.controllers.empty())
      config.controllers = {selected_controller};
    std::string error;
    if (!moderngekko::frontend::SaveConfig(user_directory, config, &error))
    {
      std::lock_guard lock(dialog.mutex);
      dialog.error = std::move(error);
      return false;
    }
    SaveAdvancedGfxSettings(user_directory, adv_gfx, resolutions[resolution_index].dolphin_scale,
                            graphics_backends[graphics_backend_index].value, fullscreen,
                            wiimote_source_mode == 2, show_fps_in_title);
    return true;
  };

  if (!screenshot_path)
  {
    SaveAdvancedGfxSettings(user_directory, adv_gfx, resolutions[resolution_index].dolphin_scale,
                            graphics_backends[graphics_backend_index].value, fullscreen,
                            wiimote_source_mode == 2, show_fps_in_title);
  }

  const auto ensure_controller_ready = [&]() -> bool
  {
    if (wiimote_source_mode == 3)
      return ApplyPepoMoteWiimoteProfile(user_directory);
    if (moderngekko::frontend::ControllerConfigExists(user_directory))
      return true;
    const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                  : std::string("DInput/0/Keyboard Mouse");
    std::string msg;
    if (!moderngekko::frontend::GenerateControllerConfig(user_directory, dev, &msg))
    {
      std::lock_guard lock(dialog.mutex);
      dialog.error = std::move(msg);
      return false;
    }
    ApplyWiimoteMode(user_directory, wiimote_source_mode, real_wiimote_count, dev);
    return true;
  };

  ExtractionState extraction;
  bool extraction_reloaded = false;
  std::jthread extraction_thread;

  UpdateState update_state;
  std::jthread update_thread;
  if (!screenshot_path)
    update_thread = std::jthread([&update_state] { CheckForUpdatesWorker(&update_state); });

  PepoDownloadState pepo_dl;
  std::jthread pepo_dl_thread;

  enum class LaunchMode
  {
    None,
    Solo,
    Host,
    Join,
  };
  LaunchMode launch_mode = LaunchMode::None;
  int selected_game_to_launch = 0;
  bool done = false;
  int active_section = initial_tab; // 0=Canales, 1=Gráficos, 2=Controles, 3=Red, 4=Disco, 5=Actualiz.
  std::array<float, 3> card_hover_anim{};
  std::array<bool, 3> card_was_hovered{};
  int frame_counter = 0;

  while (!done)
  {
    bool controllers_changed = false;
    SDL_Event event;
    while (SDL_PollEvent(&event))
    {
      ImGui_ImplSDL3_ProcessEvent(&event);
      if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        done = true;
      if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
          event.key.key == SDLK_M && !ImGui::GetIO().WantTextInput)
      {
        audio_cfg.muted = !audio_cfg.muted;
        audio_engine.muted.store(audio_cfg.muted, std::memory_order_release);
        SaveLauncherAudioSettings(user_directory, audio_cfg);
      }
      if (event.type == SDL_EVENT_JOYSTICK_ADDED || event.type == SDL_EVENT_JOYSTICK_REMOVED ||
          event.type == SDL_EVENT_GAMEPAD_REMAPPED)
      {
        controllers_changed = true;
      }
    }
    if (controllers_changed)
    {
      controllers = EnumerateControllers();
      controller_index = FindController(controllers, selected_controller);
    }

    const Uint64 now_ms = SDL_GetTicks();
    const float time_sec = static_cast<float>(now_ms) * 0.001f;
    if (now_ms - last_pepomote_poll_ms >= 1500)
    {
      pepomote_running = IsPepoMoteProcessRunning();
      last_pepomote_poll_ms = now_ms;
    }

    {
      std::lock_guard lock(dialog.mutex);
      if (dialog.selected)
      {
        selected_image = std::move(dialog.selected);
        if (std::ranges::find(images, *selected_image) == images.end())
          images.insert(images.begin(), *selected_image);
        dialog.selected.reset();
      }
    }

    if (!extraction.running && !extraction_reloaded)
    {
      std::optional<fs::path> finished;
      {
        std::lock_guard lock(extraction.mutex);
        finished = extraction.finished_game;
      }
      if (finished.has_value())
      {
        if (!wii_art.btn_sports)
          LoadOfficialWiiArt(renderer, project_root / "extracted", &wii_art);
        audio_engine.ReloadAfterExtraction();
        extraction_reloaded = true;
      }
    }

    if (pepo_dl.finished.exchange(false))
    {
      std::lock_guard lock(pepo_dl.mutex);
      if (pepo_dl.installed_path)
        pepomote_exe = pepo_dl.installed_path;
      ApplyPepoMoteWiimoteProfile(user_directory);
      save_current_config();
      controller_status = "PepoMote instalado y perfil DSU + MotionPlus listo.";
    }
    if (update_state.restart_requested.load())
      done = true;

    std::array<bool, 3> partition_extracted{};
    std::array<bool, 3> module_present{};
    bool all_ready = true;
    for (std::size_t i = 0; i < BUNDLED_GAMES.size(); ++i)
    {
      std::error_code ec;
      const fs::path dol_path =
          project_root / "extracted" / BUNDLED_GAMES[i].folder_name / "sys" / "main.dol";
      const fs::path dll_path = release_directory / BUNDLED_GAMES[i].dll_name;
      partition_extracted[i] = fs::is_regular_file(dol_path, ec);
      module_present[i] = fs::is_regular_file(dll_path, ec);
      if (!partition_extracted[i] || !module_present[i])
        all_ready = false;
    }

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("##WuhuWiiShell", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);

    const ImVec2 win_pos = viewport->WorkPos;
    const ImVec2 win_size = viewport->WorkSize;
    ImDrawList* bg_dl = ImGui::GetWindowDrawList();
    DrawWiiBackground(bg_dl, win_pos, win_size, scale);

    const float header_h = 74.0f * scale;
    const float tray_h = 78.0f * scale;
    const float pad_x = 32.0f * scale;

    // =========================================================================
    // TOP WII HEADER BAR (Logo + Clean Pill Tabs + Audio Mute Capsule)
    // =========================================================================
    bg_dl->AddRectFilled(win_pos, ImVec2(win_pos.x + win_size.x, win_pos.y + header_h),
                         IM_COL32(250, 253, 255, 224));
    bg_dl->AddLine(ImVec2(win_pos.x, win_pos.y + header_h),
                   ImVec2(win_pos.x + win_size.x, win_pos.y + header_h),
                   IM_COL32(204, 216, 228, 220), 1.2f * scale);

    // Left Brand Mark (Clean WuhuCompiled Island Squircle + Single-line Wordmark)
    const float mark_sz = 44.0f * scale;
    const ImVec2 mark_p0(win_pos.x + pad_x, win_pos.y + (header_h - mark_sz) * 0.5f);
    const ImVec2 mark_p1(mark_p0.x + mark_sz, mark_p0.y + mark_sz);
    if (wii_art.logo_mark)
    {
      bg_dl->AddImageRounded(reinterpret_cast<ImTextureID>(wii_art.logo_mark), mark_p0, mark_p1,
                             ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                             IM_COL32(255, 255, 255, 255), 11.0f * scale);
      bg_dl->AddRect(mark_p0, mark_p1, IM_COL32(188, 210, 228, 210), 11.0f * scale, 0, 1.1f * scale);
    }
    else
    {
      DrawWiiConsoleLogoMark(bg_dl,
                             ImVec2(mark_p0.x + mark_sz * 0.5f, win_pos.y + header_h * 0.5f),
                             16.0f * scale, scale, time_sec);
    }
    if (font_hero)
      ImGui::PushFont(font_hero);
    const float word_h = ImGui::CalcTextSize("WuhuCompiled").y;
    const float word_x = mark_p1.x + 12.0f * scale;
    const float word_y = win_pos.y + (header_h - word_h) * 0.5f;
    bg_dl->AddText(ImVec2(word_x, word_y), IM_COL32(50, 64, 80, 255), "Wuhu");
    const float wuhu_w = ImGui::CalcTextSize("Wuhu").x;
    bg_dl->AddText(ImVec2(word_x + wuhu_w, word_y), kColCyan, "Compiled");
    if (font_hero)
      ImGui::PopFont();

    // Audio Capsule (Right side of header)
    const float audio_capsule_w = 186.0f * scale;
    const float audio_x = win_pos.x + win_size.x - pad_x - audio_capsule_w;
    const float mute_btn_d = 38.0f * scale;
    const float audio_y = win_pos.y + (header_h - mute_btn_d) * 0.5f;

    ImGui::SetCursorScreenPos(ImVec2(audio_x, audio_y));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 255, 255, 240));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(232, 246, 253, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(210, 238, 250, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, mute_btn_d * 0.5f);
    if (ImGui::Button("##WiiMuteBtn", ImVec2(mute_btn_d, mute_btn_d)))
    {
      audio_cfg.muted = !audio_cfg.muted;
      audio_engine.muted.store(audio_cfg.muted, std::memory_order_release);
      if (!audio_cfg.muted)
        audio_engine.PlaySfx(WiiSfxKind::Click);
      SaveLauncherAudioSettings(user_directory, audio_cfg);
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(audio_cfg.muted ? "Activar música (M)" : "Silenciar música (M)");

    DrawSpeakerIcon(bg_dl, ImVec2(audio_x + mute_btn_d * 0.5f, audio_y + mute_btn_d * 0.5f),
                    mute_btn_d * 0.72f, audio_cfg.muted, time_sec);

    // Track Selector Pill right next to Mute button
    const float track_pill_w = audio_capsule_w - mute_btn_d - 8.0f * scale;
    ImGui::SetCursorScreenPos(ImVec2(audio_x + mute_btn_d + 8.0f * scale, audio_y + 2.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(235, 242, 249, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(220, 238, 250, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 18.0f * scale);
    if (font_small)
      ImGui::PushFont(font_small);
    const std::string track_pill_label =
        audio_cfg.muted ? "Silenciado" : std::string(BGM_TRACKS[audio_cfg.track_index].short_name);
    if (ImGui::Button((track_pill_label + "##WiiTrackBtn").c_str(),
                      ImVec2(track_pill_w, mute_btn_d - 4.0f * scale)))
    {
      audio_engine.PlaySfx(WiiSfxKind::Click);
      ImGui::OpenPopup("##WiiAudioPopup");
    }
    if (font_small)
      ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Elegir música de fondo y volumen");

    if (ImGui::BeginPopup("##WiiAudioPopup"))
    {
      if (font_semibold)
        ImGui::PushFont(font_semibold);
      ImGui::TextColored(ImVec4(0.0f, 0.58f, 0.78f, 1.0f), "Música del Menú Wii");
      if (font_semibold)
        ImGui::PopFont();
      ImGui::Separator();
      for (int t = 0; t < static_cast<int>(BGM_TRACKS.size()); ++t)
      {
        const bool sel = (audio_cfg.track_index == t);
        if (ImGui::Selectable(BGM_TRACKS[t].display_name, sel))
        {
          audio_cfg.track_index = t;
          audio_cfg.muted = false;
          audio_engine.muted.store(false, std::memory_order_release);
          audio_engine.SelectTrack(t);
          audio_engine.PlaySfx(WiiSfxKind::Click);
          SaveLauncherAudioSettings(user_directory, audio_cfg);
        }
      }
      ImGui::Spacing();
      ImGui::SetNextItemWidth(220.0f * scale);
      int vol_pct = static_cast<int>(std::lround(audio_cfg.volume * 100.0f));
      if (ImGui::SliderInt("Volumen", &vol_pct, 0, 100, "%d%%"))
      {
        audio_cfg.volume = static_cast<float>(vol_pct) / 100.0f;
        audio_engine.target_volume.store(audio_cfg.volume, std::memory_order_release);
        SaveLauncherAudioSettings(user_directory, audio_cfg);
      }
      if (ImGui::Checkbox("Silenciar (Tecla M)", &audio_cfg.muted))
      {
        audio_engine.muted.store(audio_cfg.muted, std::memory_order_release);
        SaveLauncherAudioSettings(user_directory, audio_cfg);
      }
      ImGui::EndPopup();
    }

    // Center Pill Navigation Tabs
    constexpr std::array<const char*, 6> kTabNames = {
        "Canales", "Gráficos", "Controles", "Red", "Disco", "Actualiz."};
    const float pill_h = 38.0f * scale;
    const float pill_w = 88.0f * scale;
    const float pill_gap = 4.0f * scale;
    const float track_pad = 4.0f * scale;
    const float pills_total_w =
        static_cast<float>(kTabNames.size()) * pill_w +
        static_cast<float>(kTabNames.size() - 1) * pill_gap + track_pad * 2.0f;
    const float brand_right = win_pos.x + pad_x + 210.0f * scale;
    const float pills_x =
        std::max(brand_right, (win_pos.x + win_size.x * 0.49f) - pills_total_w * 0.5f);
    const float pills_y = win_pos.y + (header_h - (pill_h + track_pad * 2.0f)) * 0.5f;

    bg_dl->AddRectFilled(
        ImVec2(pills_x, pills_y),
        ImVec2(pills_x + pills_total_w, pills_y + pill_h + track_pad * 2.0f),
        IM_COL32(230, 238, 246, 255), (pill_h + track_pad * 2.0f) * 0.5f);
    bg_dl->AddRect(
        ImVec2(pills_x, pills_y),
        ImVec2(pills_x + pills_total_w, pills_y + pill_h + track_pad * 2.0f),
        IM_COL32(204, 216, 228, 220), (pill_h + track_pad * 2.0f) * 0.5f, 0, 1.0f);

    for (int t = 0; t < static_cast<int>(kTabNames.size()); ++t)
    {
      const bool active = (active_section == t);
      const float px = pills_x + track_pad + static_cast<float>(t) * (pill_w + pill_gap);
      const float py = pills_y + track_pad;
      ImGui::SetCursorScreenPos(ImVec2(px, py));
      ImGui::PushID(t + 100);
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, pill_h * 0.5f);
      ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
      ImGui::PushStyleColor(ImGuiCol_Button,
                            active ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 0));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                            active ? IM_COL32(255, 255, 255, 255)
                                   : IM_COL32(246, 250, 255, 200));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(236, 246, 253, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, active ? kColCyan : kColSlate);
      if (font_semibold)
        ImGui::PushFont(font_semibold);
      if (ImGui::Button(kTabNames[t], ImVec2(pill_w, pill_h)))
      {
        if (active_section != t)
          audio_engine.PlaySfx(WiiSfxKind::Click);
        active_section = t;
      }
      if (font_semibold)
        ImGui::PopFont();
      ImGui::PopStyleColor(4);
      ImGui::PopStyleVar(2);

      if (active)
      {
        bg_dl->AddRectFilled(
            ImVec2(px + 22.0f * scale, py + pill_h - 3.0f * scale),
            ImVec2(px + pill_w - 22.0f * scale, py + pill_h - 0.5f * scale),
            kColCyanGlow, 2.0f * scale);
      }
      if (t == 4 && !all_ready)
      {
        bg_dl->AddCircleFilled(ImVec2(px + pill_w - 13.0f * scale, py + 10.0f * scale),
                               4.0f * scale, kColWarn, 12);
      }
      if (t == 5 && update_state.update_available.load())
      {
        bg_dl->AddCircleFilled(ImVec2(px + pill_w - 13.0f * scale, py + 10.0f * scale),
                               4.0f * scale, kColCyanGlow, 12);
      }
      ImGui::PopID();
    }

    // =========================================================================
    // MAIN CONTENT AREA
    // =========================================================================
    const float content_top = win_pos.y + header_h + 18.0f * scale;
    const float content_h = win_size.y - header_h - tray_h - 26.0f * scale;
    const float content_w = win_size.x - pad_x * 2.0f;

    ImGui::SetCursorScreenPos(ImVec2(win_pos.x + pad_x, content_top));
    ImGui::BeginChild("##WiiBody", ImVec2(content_w, content_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);

    // =========================================================================
    // TAB 0: CANALES WII (3 Clean Iconic Wii Channel TVs)
    // =========================================================================
    if (active_section == 0)
    {
      const float gap = 22.0f * scale;
      const float card_w = (content_w - gap * 2.0f) / 3.0f;
      const float card_h = std::min(content_h - 34.0f * scale, 456.0f * scale);
      const float start_y = std::max(4.0f * scale, (content_h - 28.0f * scale - card_h) * 0.45f);
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 body_p0 = ImGui::GetWindowPos();

      for (std::size_t i = 0; i < BUNDLED_GAMES.size(); ++i)
      {
        const auto& g = BUNDLED_GAMES[i];
        const bool ready = partition_extracted[i] && module_present[i];
        const float cx = body_p0.x + static_cast<float>(i) * (card_w + gap);
        const float lift = -4.0f * scale * card_hover_anim[i];
        const float cy = body_p0.y + start_y + lift;
        const ImVec2 c0(cx, cy);
        const ImVec2 c1(cx + card_w, cy + card_h);
        const float round = 24.0f * scale;

        // Soft ambient drop shadow
        dl->AddRectFilled(
            ImVec2(c0.x + 2.0f * scale, c0.y + 6.0f * scale),
            ImVec2(c1.x + 2.0f * scale, c1.y + 10.0f * scale),
            IM_COL32(28, 60, 96, static_cast<int>(18 + 20 * card_hover_anim[i])), round);

        // Wii Channel outer porcelain shell
        dl->AddRectFilled(c0, c1, kColCardBg, round);

        // Channel Artwork Viewport inside the shell
        const float art_pad = 12.0f * scale;
        const float footer_h = 114.0f * scale;
        const ImVec2 art0(c0.x + art_pad, c0.y + art_pad);
        const ImVec2 art1(c1.x - art_pad, c1.y - footer_h);
        DrawChannelStageArt(dl, art0, art1, i, wii_art, scale, time_sec);

        // Channel Footer Text (Title + Subtitle + Ready Dot)
        const float tx = c0.x + 18.0f * scale;
        const float ty = c1.y - footer_h + 12.0f * scale;
        if (font_card_title)
          ImGui::PushFont(font_card_title);
        dl->AddText(ImVec2(tx, ty), kColSlate, g.card_title);
        if (font_card_title)
          ImGui::PopFont();

        // Status pill on top-right of footer
        const float dot_x = c1.x - 18.0f * scale;
        const float dot_y = ty + 11.0f * scale;
        dl->AddCircleFilled(ImVec2(dot_x - 38.0f * scale, dot_y), 4.0f * scale,
                            ready ? kColReady : kColWarn, 12);
        if (font_small)
          ImGui::PushFont(font_small);
        dl->AddText(ImVec2(dot_x - 30.0f * scale, ty + 2.0f * scale),
                    ready ? kColReady : kColWarn, ready ? "Listo" : "Falta");
        dl->AddText(ImVec2(tx, ty + 28.0f * scale), kColSlateSoft, g.subtitle);
        if (font_small)
          ImGui::PopFont();

        // Glossy Wii "Comenzar" Pill Button
        const ImVec2 btn_p0(c0.x + 18.0f * scale, c1.y - 54.0f * scale);
        const ImVec2 btn_sz(card_w - 36.0f * scale, 40.0f * scale);
        ImGui::SetCursorScreenPos(btn_p0);
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(!ready);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, btn_sz.y * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.4f * scale);
        const float h_mix = card_hover_anim[i];
        ImGui::PushStyleColor(
            ImGuiCol_Button,
            ready ? ImVec4(0.95f - 0.87f * h_mix, 0.97f - 0.35f * h_mix, 0.99f - 0.13f * h_mix, 1.0f)
                  : ImVec4(0.92f, 0.94f, 0.96f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.06f, 0.65f, 0.88f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.02f, 0.52f, 0.76f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border,
                              ready ? ImVec4(0.16f, 0.72f, 0.92f, 0.95f)
                                    : ImVec4(0.75f, 0.80f, 0.86f, 0.8f));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              (ready && h_mix > 0.45f) ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                       : ImVec4(0.04f, 0.48f, 0.68f, 1.0f));
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        const bool btn_clicked =
            ImGui::Button(ready ? "Comenzar" : "Extraer Disco primero", btn_sz);
        if (font_semibold)
          ImGui::PopFont();
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(2);
        ImGui::EndDisabled();

        // Invisible clickable hit area on the TV artwork screen too (just like clicking a Wii Channel)
        ImGui::SetCursorScreenPos(art0);
        const bool art_clicked =
            ImGui::InvisibleButton("##ArtHit", ImVec2(art1.x - art0.x, art1.y - art0.y));
        const bool art_hovered = ImGui::IsItemHovered();

        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool card_hovered =
            (mouse.x >= c0.x && mouse.x <= c1.x && mouse.y >= c0.y && mouse.y <= c1.y) ||
            art_hovered;
        if (card_hovered && !card_was_hovered[i])
          audio_engine.PlaySfx(WiiSfxKind::Hover);
        card_was_hovered[i] = card_hovered;

        const float goal = card_hovered ? 1.0f : 0.0f;
        card_hover_anim[i] += (goal - card_hover_anim[i]) * 0.22f;

        // Luminous Wii Cyan Channel Ring on Hover / Subtle Silver Bezel at Rest
        if (card_hover_anim[i] > 0.04f)
        {
          const int glow_a = static_cast<int>(210.0f * card_hover_anim[i]);
          dl->AddRect(c0, c1, IM_COL32(43, 186, 236, glow_a), round, 0, 2.8f * scale);
        }
        dl->AddRect(c0, c1, kColBezel, round, 0, 1.2f * scale);

        if ((btn_clicked || (art_clicked && ready)) && ready)
        {
          audio_engine.PlaySfx(WiiSfxKind::Launch);
          if (ensure_controller_ready() && save_current_config())
          {
            selected_game_to_launch = static_cast<int>(i);
            launch_mode = LaunchMode::Solo;
            done = true;
          }
        }
        else if (art_clicked && !ready)
        {
          audio_engine.PlaySfx(WiiSfxKind::Click);
          active_section = 4;
        }
        ImGui::PopID();
      }

      // Single unobtrusive hint line below channels
      if (font_small)
        ImGui::PushFont(font_small);
      const char* hint = "Atajos en juego:  ESC / F2 menú en juego   •   F3 FPS   •   F11 pantalla completa   •   Tecla M música";
      const float hw = ImGui::CalcTextSize(hint).x;
      dl->AddText(ImVec2(body_p0.x + (content_w - hw) * 0.5f, body_p0.y + start_y + card_h + 12.0f * scale),
                  kColSlateSoft, hint);
      if (font_small)
        ImGui::PopFont();
    }

    // =========================================================================
    // TAB 1: GRÁFICOS, FPS BOOST E IDIOMA
    // =========================================================================
    else if (active_section == 1)
    {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 14.0f * scale));
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(14.0f * scale, 7.0f * scale));
      ImGui::BeginChild("##WiiGfxCard", ImVec2(0, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_card_title)
        ImGui::PushFont(font_card_title);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f), "Opciones de Pantalla, FPS y Sistema");
      if (font_card_title)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();

      const float col_w = (ImGui::GetContentRegionAvail().x - 28.0f * scale) * 0.5f;
      if (ImGui::BeginTable("##GfxGrid", 2, ImGuiTableFlags_SizingStretchSame))
      {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextUnformatted("Idioma del Juego (Wii SYSCONF)");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##sys_lang", GAME_LANGUAGES[language_index].label))
        {
          for (std::size_t i = 0; i < GAME_LANGUAGES.size(); ++i)
          {
            if (ImGui::Selectable(GAME_LANGUAGES[i].label,
                                  language_index == static_cast<int>(i)))
            {
              language_index = static_cast<int>(i);
              WriteWiiSystemLanguage(user_directory, GAME_LANGUAGES[i].sysconf_id);
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }

        ImGui::TableSetColumnIndex(1);
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f),
                           "Fluidez e Interpolación (FPS)");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##fps_target", FPS_OPTIONS[adv_gfx.fps_mode_index].label))
        {
          for (std::size_t i = 0; i < FPS_OPTIONS.size(); ++i)
          {
            if (ImGui::Selectable(FPS_OPTIONS[i].label,
                                  adv_gfx.fps_mode_index == static_cast<int>(i)))
            {
              adv_gfx.fps_mode_index = static_cast<int>(i);
              save_current_config();
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Spacing();
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextUnformatted("API de Vídeo");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##gfx_api", graphics_backends[graphics_backend_index].text))
        {
          for (std::size_t i = 0; i < graphics_backends.size(); ++i)
          {
            if (ImGui::Selectable(graphics_backends[i].text,
                                  graphics_backend_index == static_cast<int>(i)))
            {
              graphics_backend_index = static_cast<int>(i);
              save_current_config();
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::Spacing();
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextUnformatted("Resolución Interna 3D");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##gfx_res",
                              FriendlyResolutionLabel(resolutions[resolution_index].text)))
        {
          for (std::size_t i = 0; i < resolutions.size(); ++i)
          {
            if (ImGui::Selectable(FriendlyResolutionLabel(resolutions[i].text),
                                  resolution_index == static_cast<int>(i)))
            {
              resolution_index = static_cast<int>(i);
              save_current_config();
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Spacing();
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextUnformatted("Antisolapamiento (MSAA / SSAA)");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##gfx_aa", AA_OPTIONS[adv_gfx.aa_index].label))
        {
          for (std::size_t i = 0; i < AA_OPTIONS.size(); ++i)
          {
            if (ImGui::Selectable(AA_OPTIONS[i].label,
                                  adv_gfx.aa_index == static_cast<int>(i)))
            {
              adv_gfx.aa_index = static_cast<int>(i);
              save_current_config();
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::Spacing();
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        ImGui::TextUnformatted("Filtro Anisotrópico");
        if (font_semibold)
          ImGui::PopFont();
        ImGui::SetNextItemWidth(col_w);
        if (ImGui::BeginCombo("##gfx_aniso", ANISO_OPTIONS[adv_gfx.aniso_index].label))
        {
          for (std::size_t i = 0; i < ANISO_OPTIONS.size(); ++i)
          {
            if (ImGui::Selectable(ANISO_OPTIONS[i].label,
                                  adv_gfx.aniso_index == static_cast<int>(i)))
            {
              adv_gfx.aniso_index = static_cast<int>(i);
              save_current_config();
              audio_engine.PlaySfx(WiiSfxKind::Click);
            }
          }
          ImGui::EndCombo();
        }
        ImGui::EndTable();
      }

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();

      if (ImGui::Checkbox("Pre-compilar UberShaders antes de arrancar (Evita tirones iniciales)",
                          &adv_gfx.preload_shaders))
      {
        save_current_config();
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }
      if (ImGui::Checkbox("Sincronización Vertical (VSync)", &adv_gfx.vsync))
      {
        save_current_config();
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }
      if (ImGui::Checkbox("Iniciar en Pantalla Completa (Alt+Enter)", &fullscreen))
      {
        save_current_config();
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }
      if (ImGui::Checkbox("Mostrar contador de FPS (Alternar con F3 dentro del juego)",
                          &show_fps_in_title))
      {
        save_current_config();
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }

      ImGui::EndChild();
      ImGui::PopStyleVar(2);
    }

    // =========================================================================
    // TAB 2: CONTROLES (PC / WIIMOTE REAL / PEPOMOTE)
    // =========================================================================
    else if (active_section == 2)
    {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 18.0f * scale));
      ImGui::BeginChild("##WiiControlsCard", ImVec2(0, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_card_title)
        ImGui::PushFont(font_card_title);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f), "Centro de Mandos Wii");
      if (font_card_title)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();

      const float avail_w = ImGui::GetContentRegionAvail().x;
      const float gap_ctrl = ImGui::GetStyle().ItemSpacing.x;
      const float mode_w = (avail_w - gap_ctrl * 2.0f) / 3.0f;

      auto mode_pill = [&](const char* title, int mode_id, bool active)
      {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12.0f * scale);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              active ? ImVec4(0.06f, 0.62f, 0.86f, 1.0f)
                                     : ImVec4(0.92f, 0.95f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              active ? ImVec4(0.08f, 0.68f, 0.90f, 1.0f)
                                     : ImVec4(0.84f, 0.92f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              active ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                     : ImVec4(0.18f, 0.24f, 0.30f, 1.0f));
        if (font_semibold)
          ImGui::PushFont(font_semibold);
        const bool clicked = ImGui::Button(title, ImVec2(mode_w, 42.0f * scale));
        if (font_semibold)
          ImGui::PopFont();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        return clicked;
      };

      if (mode_pill("Teclado + Ratón / Mando PC", 1, wiimote_source_mode == 1))
      {
        wiimote_source_mode = 1;
        const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                      : std::string("DInput/0/Keyboard Mouse");
        ApplyWiimoteMode(user_directory, 1, real_wiimote_count, dev, attach_nunchuk);
        save_current_config();
        controller_status = "Modo PC Activo (Teclado, Ratón y Mando)";
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }
      ImGui::SameLine();
      if (mode_pill("Wiimote Original (Bluetooth)", 2, wiimote_source_mode == 2))
      {
        wiimote_source_mode = 2;
        const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                      : std::string("DInput/0/Keyboard Mouse");
        ApplyWiimoteMode(user_directory, 2, real_wiimote_count, dev, attach_nunchuk);
        save_current_config();
        controller_status = "Control Wii Original Activo (Bluetooth / DolphinBar)";
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }
      ImGui::SameLine();
      if (mode_pill("Teléfono con PepoMote", 3, wiimote_source_mode == 3))
      {
        wiimote_source_mode = 3;
        ApplyPepoMoteWiimoteProfile(user_directory, attach_nunchuk);
        save_current_config();
        controller_status = "PepoMote Activo (Giroscopio MotionPlus + Puntero IR DSU)";
        audio_engine.PlaySfx(WiiSfxKind::Click);
      }

      ImGui::Spacing();
      ImGui::TextColored(ImVec4(0.08f, 0.56f, 0.34f, 1.0f), "Estado: %s",
                         controller_status.c_str());
      if (wiimote_source_mode == 1 || wiimote_source_mode == 3)
      {
        if (ImGui::Checkbox(
                "Conectar Nunchuk (solo deportes que lo exigen: Boxeo, Arco, Ciclismo, Moto de Agua)",
                &attach_nunchuk))
        {
          const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                        : std::string("DInput/0/Keyboard Mouse");
          ApplyWiimoteMode(user_directory, wiimote_source_mode, real_wiimote_count, dev,
                           attach_nunchuk);
          save_current_config();
          controller_status = attach_nunchuk
                                  ? "Nunchuk conectado (desmarcalo para Ping-Pong / Espada / Bolos)"
                                  : "Nunchuk desconectado (listo para Ping-Pong, Espada, Bolos, Golf)";
          audio_engine.PlaySfx(WiiSfxKind::Click);
        }
      }
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();

      if (wiimote_source_mode == 3)
      {
        if (pepomote_running)
        {
          ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.36f, 1.0f),
                             "Receptor PepoMote.exe activo en Windows (UDP 127.0.0.1:26760).");
        }
        else if (pepomote_exe)
        {
          ImGui::Text("PepoMote.exe detectado en: %s", pepomote_exe->string().c_str());
        }
        else
        {
          ImGui::TextColored(ImVec4(0.80f, 0.42f, 0.08f, 1.0f),
                             "PepoMote es externo (PepoTech · GPLv3) y no esta instalado aun. "
                             "Descargalo automaticamente con 1 clic aqui abajo:");
        }
        ImGui::Spacing();
        if (pepo_dl.downloading.load())
        {
          ImGui::ProgressBar(pepo_dl.progress.load(), ImVec2(320.0f * scale, 26.0f * scale));
        }
        else
        {
          if (pepomote_exe)
          {
            if (ImGui::Button("Abrir PepoMote.exe", ImVec2(220.0f * scale, 40.0f * scale)))
            {
              ApplyPepoMoteWiimoteProfile(user_directory);
              save_current_config();
              if (LaunchPepoMoteProcess(*pepomote_exe, user_directory))
              {
                pepomote_running = true;
                controller_status = "PepoMote.exe iniciado y vinculado (UDP 127.0.0.1:26760)";
              }
            }
          }
          else
          {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.06f, 0.62f, 0.86f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.08f, 0.70f, 0.92f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            if (ImGui::Button("Instalar PepoMote automaticamente", ImVec2(300.0f * scale, 40.0f * scale)))
            {
              pepo_dl_thread = std::jthread([&pepo_dl, release_directory]
                                            { DownloadPepoMoteWorker(&pepo_dl, release_directory); });
            }
            ImGui::PopStyleColor(3);
          }
          ImGui::SameLine();
          if (ImGui::Button("Re-aplicar Perfil PepoMote + MotionPlus",
                            ImVec2(310.0f * scale, 40.0f * scale)))
          {
            ApplyPepoMoteWiimoteProfile(user_directory);
            save_current_config();
            controller_status = "Perfil DSUClient/0/PepoMote + MotionPlus actualizado";
          }
        }
        {
          std::lock_guard lock(pepo_dl.mutex);
          if (!pepo_dl.status.empty())
            ImGui::TextColored(ImVec4(0.08f, 0.56f, 0.34f, 1.0f), "%s", pepo_dl.status.c_str());
          if (!pepo_dl.error.empty())
            ImGui::TextColored(ImVec4(0.80f, 0.22f, 0.20f, 1.0f), "%s", pepo_dl.error.c_str());
        }
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Convierte tu teléfono Android o iOS en un mando de Wii completo con MotionPlus y "
            "puntero infrarrojo (IR) sin barra sensora (github.com/PepoTechYT/PepoMote).\n"
            "1. Abre PepoMote en Windows y conecta tu teléfono por Wi-Fi o USB.\n"
            "2. WuhuCompiled deja configurado DSU (127.0.0.1:26760), MotionPlus e IRPassthrough.\n"
            "3. Inicia Wii Sports o Resort y usa Touch en PepoMote para recentrar el puntero.");
      }
      else if (wiimote_source_mode == 2)
      {
        ImGui::TextUnformatted("Cantidad de Mandos Wii Reales (1 a 4 Jugadores):");
        ImGui::SetNextItemWidth(240.0f * scale);
        if (ImGui::SliderInt("##real_count", &real_wiimote_count, 1, 4, "%d Mando(s) Wii"))
        {
          const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                        : std::string("DInput/0/Keyboard Mouse");
          ApplyWiimoteMode(user_directory, 2, real_wiimote_count, dev);
          save_current_config();
        }
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Enciende el Bluetooth (o DolphinBar Modo 4), inicia el juego y pulsa 1 + 2 o SYNC en tu Wii Remote.");
      }
      else
      {
        if (ImGui::BeginTable("##CtrlTable", 2,
                              ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_PadOuterX))
        {
          ImGui::TableSetupColumn("Función Wii", ImGuiTableColumnFlags_WidthFixed, 260.0f * scale);
          ImGui::TableSetupColumn("Teclado / Ratón / Mando PC", ImGuiTableColumnFlags_WidthStretch);
          ImGui::TableHeadersRow();
          auto row = [&](const char* a, const char* b)
          {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (font_semibold)
              ImGui::PushFont(font_semibold);
            ImGui::TextUnformatted(a);
            if (font_semibold)
              ImGui::PopFont();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(b);
          };
          row("Botón A (Aceptar)", "Clic Izquierdo • Espacio • Enter • Botón A");
          row("Botón B (Atrás / Gatillo)", "Clic Derecho • Shift Izq • Botón B");
          row("Puntero Infrarrojo", "Ratón • Stick Derecho");
          row("Golpear / Sacudir (Swing)", "I/J/K/L • F o Clic Central (Adelante) • Q/E (Inclinar)");
          row("Cruceta (D-Pad)", "W/A/S/D • Flechas • Cruceta Mando");
          row("Botones 1 / 2 / + / - / HOME", "1 y 2 • = y Backspace • TAB (Home)");
          row("Nunchuk (Opcional, casilla arriba)", "Ctrl Izq (C) • Shift Izq (Z) • Flechas (Desactivado por defecto)");
          ImGui::EndTable();
        }
        ImGui::Spacing();
        const char* preview = controller_index >= 0 ? controllers[controller_index].label.c_str()
                                                    : "Teclado + Ratón";
        ImGui::SetNextItemWidth(340.0f * scale);
        if (ImGui::BeginCombo("##ctrl_device", preview))
        {
          for (std::size_t i = 0; i < controllers.size(); ++i)
          {
            if (ImGui::Selectable(controllers[i].label.c_str(),
                                  controller_index == static_cast<int>(i)))
            {
              controller_index = static_cast<int>(i);
              selected_controller = controllers[i].device;
            }
          }
          ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Restaurar Mapeo por Defecto", ImVec2(240.0f * scale, 0)))
        {
          const std::string dev = controller_index >= 0 ? controllers[controller_index].device
                                                        : std::string("DInput/0/Keyboard Mouse");
          std::string msg;
          if (moderngekko::frontend::GenerateControllerConfig(user_directory, dev, &msg))
          {
            ApplyWiimoteMode(user_directory, 1, real_wiimote_count, dev);
            save_current_config();
            controller_status = "Mapeo por defecto restaurado";
            audio_engine.PlaySfx(WiiSfxKind::Click);
          }
        }
      }

      ImGui::EndChild();
      ImGui::PopStyleVar();
    }

    // =========================================================================
    // TAB 3: RED (NETPLAY P2P)
    // =========================================================================
    else if (active_section == 3)
    {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 18.0f * scale));
      ImGui::BeginChild("##WiiNetCard", ImVec2(0, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_card_title)
        ImGui::PushFont(font_card_title);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f), "Multijugador Online P2P (Netplay)");
      if (font_card_title)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();

      ImGui::TextUnformatted("Juego para la Sala:");
      ImGui::SetNextItemWidth(340.0f * scale);
      if (ImGui::BeginCombo("##net_game", BUNDLED_GAMES[netplay_game_index].card_title))
      {
        for (std::size_t i = 0; i < BUNDLED_GAMES.size(); ++i)
        {
          if (ImGui::Selectable(BUNDLED_GAMES[i].card_title,
                                netplay_game_index == static_cast<int>(i)))
            netplay_game_index = static_cast<int>(i);
        }
        ImGui::EndCombo();
      }
      ImGui::Spacing();
      ImGui::SetNextItemWidth(280.0f * scale);
      ImGui::InputText("Apodo (Nickname)", netplay_nickname.data(), netplay_nickname.size());
      ImGui::SetNextItemWidth(280.0f * scale);
      ImGui::InputText("Dirección IP / Host", netplay_address.data(), netplay_address.size());
      ImGui::SetNextItemWidth(160.0f * scale);
      ImGui::InputInt("Puerto UDP", &netplay_port);
      netplay_port = std::clamp(netplay_port, 1, 65535);
      ImGui::Checkbox("Buffer de entrada automático", &automatic_buffer);
      if (!automatic_buffer)
      {
        ImGui::SetNextItemWidth(220.0f * scale);
        ImGui::SliderInt("Frames de Buffer", &manual_buffer, 1, 20);
      }

      ImGui::Spacing();
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.06f, 0.62f, 0.86f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.08f, 0.70f, 0.92f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
      if (ImGui::Button("Crear Sala (Host)", ImVec2(220.0f * scale, 40.0f * scale)))
      {
        if (ensure_controller_ready())
        {
          config.netplay_nickname = netplay_nickname.data();
          config.netplay_address = netplay_address.data();
          config.netplay_port = static_cast<std::uint16_t>(netplay_port);
          config.netplay_buffer = automatic_buffer ? "auto" : std::to_string(manual_buffer);
          if (save_current_config())
          {
            selected_game_to_launch = netplay_game_index;
            launch_mode = LaunchMode::Host;
            done = true;
          }
        }
      }
      ImGui::PopStyleColor(3);
      ImGui::SameLine();
      if (ImGui::Button("Unirse a Sala (Join)", ImVec2(220.0f * scale, 40.0f * scale)))
      {
        if (ensure_controller_ready())
        {
          config.netplay_nickname = netplay_nickname.data();
          config.netplay_address = netplay_address.data();
          config.netplay_port = static_cast<std::uint16_t>(netplay_port);
          config.netplay_buffer = automatic_buffer ? "auto" : std::to_string(manual_buffer);
          if (save_current_config())
          {
            selected_game_to_launch = netplay_game_index;
            launch_mode = LaunchMode::Join;
            done = true;
          }
        }
      }

      ImGui::EndChild();
      ImGui::PopStyleVar();
    }

    // =========================================================================
    // TAB 4: DISCO ORIGINAL (.ISO / .RVZ / .WBFS)
    // =========================================================================
    else if (active_section == 4)
    {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 18.0f * scale));
      ImGui::BeginChild("##WiiDiscCard", ImVec2(0, 250.0f * scale),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_card_title)
        ImGui::PushFont(font_card_title);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f),
                         "Verificador y Extractor de Disco Wii (ISO / RVZ / WBFS)");
      if (font_card_title)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();
      ImGui::TextWrapped(
          "Selecciona tu respaldo original (.RVZ, .ISO o .WBFS) para extraer o verificar las tres "
          "particiones del disco (Wii Sports, Wii Sports Resort y Selector 2-en-1).");
      ImGui::Spacing();

      const std::string preview_disc =
          selected_image ? selected_image->string()
                         : "Ningún archivo seleccionado — Pulsa Buscar Disco...";
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##disc_combo", preview_disc.c_str()))
      {
        for (const fs::path& img : images)
        {
          const bool is_sel = selected_image && *selected_image == img;
          if (ImGui::Selectable(img.string().c_str(), is_sel))
            selected_image = img;
        }
        ImGui::EndCombo();
      }
      ImGui::Spacing();
      if (!extraction.running)
      {
        if (ImGui::Button("Buscar Archivo ISO / RVZ / WBFS...",
                          ImVec2(300.0f * scale, 40.0f * scale)))
        {
          static constexpr SDL_DialogFileFilter filters[] = {
              {"Imágenes de Disco Wii (ISO, RVZ, WBFS)", "iso;wbfs;rvz"},
              {"RVZ", "rvz"},
              {"ISO", "iso"},
              {"WBFS", "wbfs"}};
          const std::string start_dir = project_root.string();
          SDL_ShowOpenFileDialog(FileDialogCallback, &dialog, window, filters,
                                 static_cast<int>(std::size(filters)), start_dir.c_str(), false);
        }
        if (selected_image)
        {
          ImGui::SameLine();
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.06f, 0.62f, 0.86f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.08f, 0.70f, 0.92f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
          if (ImGui::Button("Verificar / Extraer Particiones",
                            ImVec2(280.0f * scale, 40.0f * scale)))
          {
            extraction.completed = 0;
            extraction.total = 1;
            extraction.running = true;
            extraction_reloaded = false;
            {
              std::lock_guard lock(extraction.mutex);
              extraction.error.clear();
              extraction.finished_game.reset();
            }
            const fs::path image = *selected_image;
            extraction_thread =
                std::jthread([image, project_root, &extraction]
                             { ExtractDisc(image, project_root, &extraction); });
          }
          ImGui::PopStyleColor(3);
        }
      }
      else
      {
        const float progress = std::min(
            1.0f, static_cast<float>(extraction.completed.load()) / extraction.total.load());
        ImGui::ProgressBar(progress, ImVec2(-1, 28.0f * scale));
      }

      {
        std::lock_guard lock(extraction.mutex);
        if (!extraction.status.empty())
          ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.36f, 1.0f), "%s", extraction.status.c_str());
        if (!extraction.error.empty())
          ImGui::TextColored(ImVec4(0.80f, 0.22f, 0.20f, 1.0f), "%s", extraction.error.c_str());
      }
      ImGui::EndChild();

      ImGui::Spacing();
      ImGui::BeginChild("##PartVerifyBox", ImVec2(0, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_semibold)
        ImGui::PushFont(font_semibold);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f), "Estado de Particiones y Módulos");
      if (font_semibold)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();
      for (std::size_t i = 0; i < BUNDLED_GAMES.size(); ++i)
      {
        const auto& g = BUNDLED_GAMES[i];
        const bool ok = partition_extracted[i] && module_present[i];
        ImGui::TextColored(ok ? ImVec4(0.08f, 0.58f, 0.36f, 1.0f)
                              : ImVec4(0.80f, 0.42f, 0.08f, 1.0f),
                           ok ? "Listo" : "Pendiente");
        ImGui::SameLine(110.0f * scale);
        ImGui::Text("%s [%s]  •  %s", g.card_title, g.id, g.dll_name);
      }
      ImGui::EndChild();
      ImGui::PopStyleVar();
    }
    else if (active_section == 5)
    {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 18.0f * scale));
      ImGui::BeginChild("##WiiUpdatesCard", ImVec2(0, 198.0f * scale),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_card_title)
        ImGui::PushFont(font_card_title);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f),
                         "Centro de Actualizaciones  •  WuhuCompiled %s", WUHU_APP_VERSION);
      if (font_card_title)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();

      {
        std::lock_guard lock(update_state.mutex);
        const bool avail = update_state.update_available.load();
        const ImVec4 st_col = !update_state.error.empty()
                                  ? ImVec4(0.80f, 0.36f, 0.14f, 1.0f)
                                  : (avail ? ImVec4(0.02f, 0.54f, 0.84f, 1.0f)
                                           : ImVec4(0.08f, 0.58f, 0.36f, 1.0f));
        ImGui::TextColored(st_col, "%s", update_state.status.c_str());
        if (!update_state.error.empty())
          ImGui::TextColored(ImVec4(0.80f, 0.22f, 0.20f, 1.0f), "%s", update_state.error.c_str());
      }
      ImGui::TextColored(ImVec4(0.32f, 0.40f, 0.48f, 1.0f),
                         "Actualizar solo renueva los binarios en segundos: no recompila el juego y "
                         "conserva intactos tus discos extraídos (extracted/), partidas y PepoMote.");
      ImGui::Spacing();

      if (update_state.downloading.load())
      {
        ImGui::ProgressBar(update_state.progress.load(), ImVec2(-1, 28.0f * scale));
      }
      else
      {
        if (!update_state.checking.load())
        {
          if (ImGui::Button("Buscar Actualizaciones en GitHub", ImVec2(270.0f * scale, 40.0f * scale)))
            update_thread = std::jthread([&update_state] { CheckForUpdatesWorker(&update_state); });
        }
        else
        {
          ImGui::TextDisabled("Comprobando ultima release...");
        }

        std::string dl_url;
        std::string latest_tag;
        {
          std::lock_guard lock(update_state.mutex);
          dl_url = update_state.download_url;
          latest_tag = update_state.latest_tag;
        }
        if (!dl_url.empty())
        {
          ImGui::SameLine();
          const bool avail = update_state.update_available.load();
          ImGui::PushStyleColor(ImGuiCol_Button,
                                avail ? ImVec4(0.06f, 0.62f, 0.86f, 1.0f)
                                      : ImVec4(0.86f, 0.91f, 0.96f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                avail ? ImVec4(0.08f, 0.70f, 0.92f, 1.0f)
                                      : ImVec4(0.78f, 0.87f, 0.95f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_Text,
                                avail ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                      : ImVec4(0.18f, 0.24f, 0.30f, 1.0f));
          const std::string btn_label =
              avail ? ("Descargar y Actualizar a " + latest_tag)
                    : ("Reinstalar version de GitHub (" + latest_tag + ")");
          if (ImGui::Button(btn_label.c_str(), ImVec2(320.0f * scale, 40.0f * scale)))
          {
            update_thread = std::jthread([&update_state, project_root]
                                         { ApplyAppUpdateWorker(&update_state, project_root); });
          }
          ImGui::PopStyleColor(3);
        }
      }
      ImGui::EndChild();

      ImGui::Spacing();
      ImGui::BeginChild("##WiiChangelogBox", ImVec2(0, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
      if (font_semibold)
        ImGui::PushFont(font_semibold);
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.0f),
                         "Notas de la Versión y Novedades");
      if (font_semibold)
        ImGui::PopFont();
      ImGui::Separator();
      ImGui::Spacing();

      std::string notes_block;
      {
        std::lock_guard lock(update_state.mutex);
        if (!update_state.release_notes.empty())
        {
          notes_block = "GitHub (" + update_state.latest_tag + " — " +
                        update_state.release_title + "):\n" +
                        update_state.release_notes + "\n\n---\nHistorial Local:\n" +
                        WUHU_LOCAL_CHANGELOG;
        }
        else
        {
          notes_block = WUHU_LOCAL_CHANGELOG;
        }
      }
      ImGui::TextWrapped("%s", notes_block.c_str());
      ImGui::EndChild();
      ImGui::PopStyleVar();
    }

    ImGui::EndChild(); // ##WiiBody

    // =========================================================================
    // BOTTOM CURVED WII MENU TRAY (Clock + Quick Profile Pills)
    // =========================================================================
    DrawWiiBottomTray(bg_dl, win_pos, win_size, tray_h, scale);

    // Center Real-Time Wii Clock & Date
    {
      const std::time_t now_tt = std::time(nullptr);
      std::tm local_tm{};
#if defined(_WIN32)
      localtime_s(&local_tm, &now_tt);
#else
      localtime_r(&now_tt, &local_tm);
#endif
      static constexpr std::array<const char*, 7> kDays = {
          "Dom", "Lun", "Mar", "Mié", "Jue", "Vie", "Sáb"};
      char time_buf[16];
      char date_buf[32];
      std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d", local_tm.tm_hour, local_tm.tm_min);
      std::snprintf(date_buf, sizeof(date_buf), "%s %02d/%02d", kDays[local_tm.tm_wday % 7],
                    local_tm.tm_mday, local_tm.tm_mon + 1);

      if (font_clock)
        ImGui::PushFont(font_clock);
      const float tw = ImGui::CalcTextSize(time_buf).x;
      bg_dl->AddText(ImVec2(win_pos.x + (win_size.x - tw) * 0.5f, win_pos.y + win_size.y - 46.0f * scale),
                     IM_COL32(72, 86, 102, 255), time_buf);
      if (font_clock)
        ImGui::PopFont();

      if (font_small)
        ImGui::PushFont(font_small);
      const float dw = ImGui::CalcTextSize(date_buf).x;
      bg_dl->AddText(ImVec2(win_pos.x + (win_size.x - dw) * 0.5f, win_pos.y + win_size.y - 20.0f * scale),
                     kColSlateSoft, date_buf);
      if (font_small)
        ImGui::PopFont();
    }

    // Left Shoulder Pill (Quick Graphics Summary)
    {
      std::string gfx_pill =
          std::string(ShortResolutionTag(resolutions[resolution_index].text)) + "  •  " +
          FPS_OPTIONS[adv_gfx.fps_mode_index].short_tag + "  •  " +
          graphics_backends[graphics_backend_index].text;
      ImGui::SetCursorScreenPos(
          ImVec2(win_pos.x + pad_x, win_pos.y + win_size.y - tray_h * 0.72f));
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 20.0f * scale);
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(250, 253, 255, 240));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(232, 246, 254, 255));
      if (font_small)
        ImGui::PushFont(font_small);
      if (ImGui::Button((gfx_pill + "##LeftTrayBtn").c_str(),
                        ImVec2(238.0f * scale, 36.0f * scale)))
      {
        audio_engine.PlaySfx(WiiSfxKind::Click);
        active_section = 1;
      }
      if (font_small)
        ImGui::PopFont();
      ImGui::PopStyleColor(2);
      ImGui::PopStyleVar();
    }

    // Right Shoulder Pill (Quick Controller Summary)
    {
      const char* ctrl_pill = wiimote_source_mode == 3
                                  ? "Mando: PepoMote"
                                  : (wiimote_source_mode == 2 ? "Mando: Wiimote BT"
                                                              : "Mando: PC / Gamepad");
      ImGui::SetCursorScreenPos(ImVec2(win_pos.x + win_size.x - pad_x - 210.0f * scale,
                                       win_pos.y + win_size.y - tray_h * 0.72f));
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 20.0f * scale);
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(250, 253, 255, 240));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(232, 246, 254, 255));
      if (font_small)
        ImGui::PushFont(font_small);
      if (ImGui::Button((std::string(ctrl_pill) + "##RightTrayBtn").c_str(),
                        ImVec2(210.0f * scale, 36.0f * scale)))
      {
        audio_engine.PlaySfx(WiiSfxKind::Click);
        active_section = 2;
      }
      if (font_small)
        ImGui::PopFont();
      ImGui::PopStyleColor(2);
      ImGui::PopStyleVar();
    }

    ImGui::End(); // ##WuhuWiiShell

    ImGui::Render();
    SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColor(renderer, 240, 245, 250, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);

    if (screenshot_path && ++frame_counter >= 4)
    {
      if (SDL_Surface* shot = SDL_RenderReadPixels(renderer, nullptr))
      {
        SDL_SaveBMP(shot, screenshot_path->string().c_str());
        SDL_DestroySurface(shot);
      }
      done = true;
    }

    SDL_RenderPresent(renderer);
  }

  audio_engine.Shutdown();
  if (extraction_thread.joinable())
    extraction_thread.join();
  if (update_thread.joinable())
    update_thread.join();
  if (pepo_dl_thread.joinable())
    pepo_dl_thread.join();

  wii_art.Destroy();
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();

  if (launch_mode != LaunchMode::None)
  {
    const auto& chosen = BUNDLED_GAMES[selected_game_to_launch];
    const fs::path game_root = project_root / "extracted" / chosen.folder_name;
    const fs::path module_dll = release_directory / chosen.dll_name;
    const fs::path runner_exe = SiblingRunner(release_directory);

    WriteDefaultGame(user_directory, game_root, nullptr);

#if defined(_WIN32)
    std::wstring cmd = L"\"" + runner_exe.wstring() + L"\" --user-dir \"" +
                       user_directory.wstring() + L"\" --game \"" + game_root.wstring() +
                       L"\" --module \"" + module_dll.wstring() + L"\" --title \"" +
                       fs::path(chosen.window_title).wstring() + L"\"";
    if (launch_mode == LaunchMode::Host)
      cmd += L" --netplay-host";
    else if (launch_mode == LaunchMode::Join)
      cmd += L" --netplay-join \"" + fs::path(config.netplay_address).wstring() + L"\"";
    if (launch_mode == LaunchMode::Host || launch_mode == LaunchMode::Join)
    {
      cmd += L" --netplay-port " + std::to_wstring(config.netplay_port) + L" --nickname \"" +
             fs::path(config.netplay_nickname).wstring() + L"\" --buffer " +
             fs::path(config.netplay_buffer).wstring();
    }

    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const std::wstring cwd = project_root.wstring();
    if (CreateProcessW(runner_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi))
    {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
      return 0;
    }
    return 1;
#endif
  }

  return 0;
}
