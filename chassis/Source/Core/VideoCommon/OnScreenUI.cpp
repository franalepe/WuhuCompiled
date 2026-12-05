// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/OnScreenUI.h"

#include "Common/CommonPaths.h"
#include "Common/EnumMap.h"
#include "Common/FileUtil.h"
#include "Common/Profiler.h"
#include "Common/Timer.h"

#include "Core/Achievements/AchievementManager.h"
#include "Core/Config/AchievementSettings.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/NetplaySettings.h"
#include "Core/Movie.h"
#include "Core/System.h"

#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/NetPlayChatUI.h"
#include "VideoCommon/NetPlayGolfUI.h"
#include "VideoCommon/OnScreenDisplay.h"
#include "VideoCommon/PerformanceMetrics.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/Statistics.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoConfig.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <inttypes.h>
#include <mutex>

#include <imgui.h>
#include <implot.h>

struct WuhuOverlaySharedState
{
  bool open = false;
  int tab = 0;
  int resolution_idx = 2; // 0=1x, 1=2x, 2=3x, 3=4x, 4=6x
  int fps_idx = 5;        // 0=60, 1=Auto, 2=90, 3=120, 4=144, 5=999
  int aa_idx = 0;         // 0=Off, 1=2x, 2=4x, 3=8x, 4=4xSSAA
  int aniso_idx = 2;      // 0=1x, 1=2x, 2=4x, 3=8x, 4=16x
  bool vsync = false;
  bool fullscreen = false;
  bool show_fps = true;
  bool muted = false;
  int volume = 100;
  int controller_mode = 1; // 1=PC, 2=Wiimote Real, 3=PepoMote
  int real_wiimote_count = 1;
  bool attach_nunchuk = false;
  bool pepomote_running = false;
  bool pepomote_found = false;
  char status_msg[256] = "Listo para jugar";
  char nickname[32] = "Player";
  char host_ip[128] = "127.0.0.1";
  int netplay_port = 2626;
  int netplay_game = 1;
  unsigned int pending_actions = 0;
};

namespace
{
constexpr unsigned int kActApplyGfx = 1u << 0;
constexpr unsigned int kActToggleFullscreen = 1u << 1;
constexpr unsigned int kActToggleFps = 1u << 2;
constexpr unsigned int kActToggleMute = 1u << 3;
constexpr unsigned int kActSaveState = 1u << 4;
constexpr unsigned int kActLoadState = 1u << 5;
constexpr unsigned int kActApplyCtrl = 1u << 6;
constexpr unsigned int kActLaunchPepo = 1u << 7;
constexpr unsigned int kActSwitchSports = 1u << 8;
constexpr unsigned int kActSwitchResort = 1u << 9;
constexpr unsigned int kActNetHost = 1u << 10;
constexpr unsigned int kActNetJoin = 1u << 11;
constexpr unsigned int kActOpenLauncher = 1u << 12;
constexpr unsigned int kActExitDesktop = 1u << 13;
constexpr unsigned int kActSetVolume = 1u << 14;

std::mutex s_wuhu_overlay_mutex;
WuhuOverlaySharedState s_wuhu_overlay;
std::mutex s_active_ui_mutex;
VideoCommon::OnScreenUI* s_active_onscreen_ui = nullptr;

static constexpr int kWuhuResCount = 15;
static constexpr std::array<const char*, kWuhuResCount> kWuhuResKeys = {
    "auto",      "640x528",   "1280x720",  "1366x768",  "1600x900",
    "1680x1050", "1920x1080", "1920x1200", "2560x1080", "2560x1440",
    "3440x1440", "3200x1800", "3840x2160", "5120x2880", "7680x4320"};
static constexpr std::array<int, kWuhuResCount> kWuhuResScales = {
    0, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 5, 6, 8, 12};
static constexpr std::array<const char*, kWuhuResCount> kWuhuResLabels = {
    "Auto (Ajustar a tu monitor)",
    "480p Nativo Wii (640x528 — 1x)",
    "720p HD (1280x720 — 2x)",
    "768p Laptop HD (1366x768 — 2x)",
    "900p HD+ (1600x900 — 2x)",
    "1050p 16:10 (1680x1050 — 3x)",
    "1080p Full HD (1920x1080 — 3x)",
    "1200p 16:10 (1920x1200 — 3x)",
    "1080p Ultrawide 21:9 (2560x1080 — 3x)",
    "1440p Quad HD / 2K (2560x1440 — 4x)",
    "1440p Ultrawide 21:9 (3440x1440 — 4x)",
    "1800p QHD+ (3200x1800 — 5x)",
    "2160p Ultra HD / 4K (3840x2160 — 6x)",
    "2880p 5K (5120x2880 — 8x)",
    "4320p 8K (7680x4320 — 12x)"};

int ResolutionIndexFromKeyAndScale(const char* key, int scale)
{
  if (key && *key)
  {
    for (int i = 0; i < kWuhuResCount; ++i)
    {
      if (std::strcmp(kWuhuResKeys[i], key) == 0)
        return i;
    }
  }
  if (scale <= 0) return 0;
  if (scale == 1) return 1;
  if (scale == 2) return 2;
  if (scale == 3) return 6;
  if (scale == 4) return 9;
  if (scale == 5) return 11;
  if (scale == 6) return 12;
  if (scale == 8) return 13;
  if (scale >= 12) return 14;
  return 6;
}

int ScaleFromResolutionIndex(int idx)
{
  return kWuhuResScales[std::clamp(idx, 0, kWuhuResCount - 1)];
}

const char* KeyFromResolutionIndex(int idx)
{
  return kWuhuResKeys[std::clamp(idx, 0, kWuhuResCount - 1)];
}

int FpsIndexFromTarget(int hz)
{
  if (hz == -1) return 1;
  if (hz >= 999) return 5;
  if (hz >= 144) return 4;
  if (hz >= 120) return 3;
  if (hz >= 90) return 2;
  return 0;
}

int TargetFromFpsIndex(int idx)
{
  static constexpr std::array<int, 6> kTargets = {60, -1, 90, 120, 144, 999};
  return kTargets[std::clamp(idx, 0, 5)];
}

void DrawWuhuInGameOverlay(float scale)
{
  WuhuOverlaySharedState snap;
  {
    std::lock_guard lk(s_wuhu_overlay_mutex);
    if (!s_wuhu_overlay.open)
      return;
    snap = s_wuhu_overlay;
  }

  const float s = std::clamp(scale, 0.85f, 2.5f);
  const ImVec2 disp = ImGui::GetIO().DisplaySize;
  if (disp.x < 100.0f || disp.y < 100.0f)
    return;

  // Dim backdrop softly
  ImGui::GetBackgroundDrawList()->AddRectFilled(
      ImVec2(0.0f, 0.0f), disp, IM_COL32(14, 24, 38, 152));

  const float win_w = std::min(780.0f * s, disp.x * 0.92f);
  const float win_h = std::min(530.0f * s, disp.y * 0.90f);
  ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);

  // Nintendo Wii Porcelain & Cyan transient styles
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 14.0f * s);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 18.0f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * s, 7.0f * s));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.0f * s, 9.0f * s));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.95f, 0.97f, 0.99f, 0.97f));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1.00f, 1.00f, 1.00f, 0.96f));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.99f, 0.995f, 1.00f, 0.99f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.70f, 0.80f, 0.90f, 0.90f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.14f, 0.19f, 0.25f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.91f, 0.945f, 0.98f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.84f, 0.91f, 0.98f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.90f, 0.94f, 0.98f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.80f, 0.90f, 0.98f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.70f, 0.86f, 0.96f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(0.00f, 0.60f, 0.80f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.08f, 0.65f, 0.86f, 1.00f));
  ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.14f, 0.66f, 0.88f, 0.24f));
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.14f, 0.66f, 0.88f, 0.36f));

  unsigned int add_actions = 0;
  bool close_requested = false;

  if (ImGui::Begin("##WuhuInGameMenu", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoSavedSettings))
  {
    // Header row
    ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.00f), "WuhuCompiled");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.42f, 0.50f, 0.58f, 1.00f), "— Centro de Control en Juego");
    ImGui::SameLine(ImGui::GetWindowWidth() - 165.0f * s);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.04f, 0.60f, 0.84f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.08f, 0.68f, 0.90f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 1.00f, 1.00f, 1.00f));
    if (ImGui::Button("Continuar [ESC]", ImVec2(142.0f * s, 32.0f * s)))
      close_requested = true;
    ImGui::PopStyleColor(3);

    ImGui::Separator();

    // Tabs row
    static constexpr std::array<const char*, 3> kTabs = {
        "Gráficos y Fluidez", "Mandos y PepoMote", "Multijugador / Juegos"};
    const float tab_w = (ImGui::GetContentRegionAvail().x - 24.0f * s) / 3.0f;
    for (int t = 0; t < 3; ++t)
    {
      if (t > 0)
        ImGui::SameLine();
      const bool active = (snap.tab == t);
      ImGui::PushStyleColor(ImGuiCol_Button,
                            active ? ImVec4(0.05f, 0.60f, 0.84f, 1.0f)
                                   : ImVec4(0.90f, 0.94f, 0.98f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_Text,
                            active ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                   : ImVec4(0.18f, 0.24f, 0.30f, 1.0f));
      if (ImGui::Button(kTabs[t], ImVec2(tab_w, 34.0f * s)))
        snap.tab = t;
      ImGui::PopStyleColor(2);
    }

    ImGui::Spacing();
    const float body_h = ImGui::GetContentRegionAvail().y - 46.0f * s;
    ImGui::BeginChild("##WuhuOverlayBody", ImVec2(0, body_h), ImGuiChildFlags_Borders);

    if (snap.tab == 0)
    {
      static constexpr const char* kFpsLabels[] = {
          "60 FPS (Original)", "Auto (Hz del Monitor)", "90 FPS", "120 FPS", "144 FPS", "Ilimitado"};
      static constexpr const char* kAaLabels[] = {
          "Desactivado (Más rápido)", "2x MSAA", "4x MSAA", "8x MSAA", "4x SSAA"};
      static constexpr const char* kAnisoLabels[] = {
          "1x (Nativo)", "2x", "4x (Equilibrado)", "8x", "16x (Máximo)"};

      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.00f), "Ajustes Visuales en Vivo");
      ImGui::Spacing();
      ImGui::SetNextItemWidth(340.0f * s);
      if (ImGui::Combo("Resolución de Monitor / 3D", &snap.resolution_idx, kWuhuResLabels.data(),
                       kWuhuResCount))
        add_actions |= kActApplyGfx;
      ImGui::SetNextItemWidth(300.0f * s);
      if (ImGui::Combo("Fluidez / Interpolación FPS", &snap.fps_idx, kFpsLabels, 6))
        add_actions |= kActApplyGfx;
      ImGui::SetNextItemWidth(300.0f * s);
      if (ImGui::Combo("Antialiasing (MSAA / SSAA)", &snap.aa_idx, kAaLabels, 5))
        add_actions |= kActApplyGfx;
      ImGui::SetNextItemWidth(300.0f * s);
      if (ImGui::Combo("Filtro Anisotrópico", &snap.aniso_idx, kAnisoLabels, 5))
        add_actions |= kActApplyGfx;

      ImGui::Spacing();
      if (ImGui::Checkbox("Sincronización Vertical (VSync)", &snap.vsync))
        add_actions |= kActApplyGfx;
      ImGui::SameLine();
      if (ImGui::Checkbox("Pantalla Completa [F11]", &snap.fullscreen))
        add_actions |= kActToggleFullscreen;

      if (ImGui::Checkbox("Mostrar Contador FPS [F3]", &snap.show_fps))
        add_actions |= kActToggleFps;
      ImGui::SameLine();
      if (ImGui::Checkbox("Silenciar Audio del Juego", &snap.muted))
        add_actions |= kActToggleMute;
      ImGui::SetNextItemWidth(300.0f * s);
      if (ImGui::SliderInt("Volumen del Juego", &snap.volume, 0, 100, "%d%%"))
      {
        if (snap.volume > 0 && snap.muted)
          snap.muted = false;
        add_actions |= kActSetVolume;
      }

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
      if (ImGui::Button("Guardar Partida Rápida [F1]", ImVec2(230.0f * s, 34.0f * s)))
        add_actions |= kActSaveState;
      ImGui::SameLine();
      if (ImGui::Button("Cargar Última Partida Rápida", ImVec2(230.0f * s, 34.0f * s)))
        add_actions |= kActLoadState;
    }
    else if (snap.tab == 1)
    {
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.00f),
                         "Cambiar Mando o PepoMote sin Cerrar el Juego");
      ImGui::Spacing();

      const float mw = (ImGui::GetContentRegionAvail().x - 24.0f * s) / 3.0f;
      auto ctrl_pill = [&](const char* lbl, int mode_id) {
        const bool sel = (snap.controller_mode == mode_id);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              sel ? ImVec4(0.05f, 0.60f, 0.84f, 1.0f)
                                  : ImVec4(0.90f, 0.94f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              sel ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                  : ImVec4(0.18f, 0.24f, 0.30f, 1.0f));
        if (ImGui::Button(lbl, ImVec2(mw, 38.0f * s)))
        {
          snap.controller_mode = mode_id;
          add_actions |= kActApplyCtrl;
        }
        ImGui::PopStyleColor(2);
      };

      ctrl_pill("Teclado / Mando PC", 1);
      ImGui::SameLine();
      ctrl_pill("Wiimote Original (BT)", 2);
      ImGui::SameLine();
      ctrl_pill("Teléfono PepoMote", 3);

      ImGui::Spacing();
      if (snap.controller_mode == 2)
      {
        ImGui::SetNextItemWidth(240.0f * s);
        if (ImGui::SliderInt("Mandos Wii Activos (Local)", &snap.real_wiimote_count, 1, 4, "%d Mando(s)"))
          add_actions |= kActApplyCtrl;
      }
      else if (snap.controller_mode == 3)
      {
        ImGui::TextColored(snap.pepomote_running ? ImVec4(0.06f, 0.58f, 0.34f, 1.0f)
                                                 : ImVec4(0.76f, 0.42f, 0.08f, 1.0f),
                           snap.pepomote_running
                               ? "PepoMote.exe detectado en ejecución (DSU UDP 127.0.0.1:26760)"
                               : "PepoMote.exe no está abierto todavía.");
        if (snap.pepomote_found)
        {
          if (ImGui::Button("Abrir PepoMote.exe Ahora", ImVec2(230.0f * s, 34.0f * s)))
            add_actions |= kActLaunchPepo;
          ImGui::SameLine();
        }
      }
      if (snap.controller_mode == 1 || snap.controller_mode == 3)
      {
        if (ImGui::Checkbox("Conectar Nunchuk (Boxeo, Arco, Ciclismo, Moto de Agua)",
                            &snap.attach_nunchuk))
          add_actions |= kActApplyCtrl;
        ImGui::TextColored(
            ImVec4(0.38f, 0.46f, 0.54f, 1.0f),
            "Déjalo desmarcado para Ping-Pong, Espada, Bolos, Golf, Baloncesto y Frisbee.");
        ImGui::Spacing();
      }
      if (ImGui::Button("Recargar y Vincular Mandos Ahora", ImVec2(260.0f * s, 34.0f * s)))
        add_actions |= kActApplyCtrl;

      ImGui::Spacing();
      ImGui::TextWrapped("Estado: %s", snap.status_msg);
    }
    else
    {
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.00f), "Multijugador Online (NetPlay P2P)");
      ImGui::Spacing();
      static constexpr const char* kGames[] = {"Wii Sports", "Wii Sports Resort", "Selector 2-en-1"};
      ImGui::SetNextItemWidth(280.0f * s);
      ImGui::Combo("Juego de la Sala", &snap.netplay_game, kGames, 3);
      ImGui::SetNextItemWidth(240.0f * s);
      ImGui::InputText("Apodo", snap.nickname, sizeof(snap.nickname));
      ImGui::SetNextItemWidth(240.0f * s);
      ImGui::InputText("IP / Host", snap.host_ip, sizeof(snap.host_ip));
      ImGui::SetNextItemWidth(150.0f * s);
      ImGui::InputInt("Puerto UDP", &snap.netplay_port);
      snap.netplay_port = std::clamp(snap.netplay_port, 1, 65535);

      if (ImGui::Button("Crear Sala (Host)", ImVec2(200.0f * s, 34.0f * s)))
        add_actions |= kActNetHost;
      ImGui::SameLine();
      if (ImGui::Button("Unirse a Sala (Join)", ImVec2(200.0f * s, 34.0f * s)))
        add_actions |= kActNetJoin;

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
      ImGui::TextColored(ImVec4(0.00f, 0.56f, 0.78f, 1.00f), "Cambiar de Juego al Instante");
      if (ImGui::Button("Cambiar a Wii Sports", ImVec2(210.0f * s, 34.0f * s)))
        add_actions |= kActSwitchSports;
      ImGui::SameLine();
      if (ImGui::Button("Cambiar a Wii Sports Resort", ImVec2(230.0f * s, 34.0f * s)))
        add_actions |= kActSwitchResort;
    }

    ImGui::EndChild();
    ImGui::Spacing();

    if (ImGui::Button("Volver al Launcher WuhuCompiled", ImVec2(250.0f * s, 32.0f * s)))
      add_actions |= kActOpenLauncher;
    ImGui::SameLine();
    if (ImGui::Button("Salir al Escritorio", ImVec2(170.0f * s, 32.0f * s)))
      add_actions |= kActExitDesktop;
  }
  ImGui::End();

  ImGui::PopStyleColor(14);
  ImGui::PopStyleVar(6);

  {
    std::lock_guard lk(s_wuhu_overlay_mutex);
    if (close_requested)
      s_wuhu_overlay.open = false;
    s_wuhu_overlay.tab = snap.tab;
    s_wuhu_overlay.resolution_idx = snap.resolution_idx;
    s_wuhu_overlay.fps_idx = snap.fps_idx;
    s_wuhu_overlay.aa_idx = snap.aa_idx;
    s_wuhu_overlay.aniso_idx = snap.aniso_idx;
    s_wuhu_overlay.vsync = snap.vsync;
    s_wuhu_overlay.fullscreen = snap.fullscreen;
    s_wuhu_overlay.show_fps = snap.show_fps;
    s_wuhu_overlay.muted = snap.muted;
    s_wuhu_overlay.volume = snap.volume;
    s_wuhu_overlay.controller_mode = snap.controller_mode;
    s_wuhu_overlay.real_wiimote_count = snap.real_wiimote_count;
    s_wuhu_overlay.attach_nunchuk = snap.attach_nunchuk;
    std::memcpy(s_wuhu_overlay.nickname, snap.nickname, sizeof(snap.nickname));
    std::memcpy(s_wuhu_overlay.host_ip, snap.host_ip, sizeof(snap.host_ip));
    s_wuhu_overlay.netplay_port = snap.netplay_port;
    s_wuhu_overlay.netplay_game = snap.netplay_game;
    s_wuhu_overlay.pending_actions |= add_actions;
  }
}
}  // namespace

void WuhuOverlaySetOpen(bool open)
{
  std::lock_guard lk(s_wuhu_overlay_mutex);
  s_wuhu_overlay.open = open;
}

bool WuhuOverlayIsOpen()
{
  std::lock_guard lk(s_wuhu_overlay_mutex);
  return s_wuhu_overlay.open;
}

void WuhuOverlaySyncFromRuntime(int efb_scale, const char* res_key, int interp_target, int msaa,
                                bool ssaa, int aniso, bool vsync, bool fullscreen, bool show_fps,
                                bool muted, int volume, int ctrl_mode, int real_count,
                                bool attach_nunchuk, bool pepo_running, bool pepo_found,
                                const char* status, const char* nick, const char* ip, int port,
                                int game_idx)
{
  std::lock_guard lk(s_wuhu_overlay_mutex);
  s_wuhu_overlay.resolution_idx = ResolutionIndexFromKeyAndScale(res_key, efb_scale);
  s_wuhu_overlay.fps_idx = FpsIndexFromTarget(interp_target);
  if (ssaa)
    s_wuhu_overlay.aa_idx = 4;
  else if (msaa >= 8)
    s_wuhu_overlay.aa_idx = 3;
  else if (msaa >= 4)
    s_wuhu_overlay.aa_idx = 2;
  else if (msaa >= 2)
    s_wuhu_overlay.aa_idx = 1;
  else
    s_wuhu_overlay.aa_idx = 0;
  s_wuhu_overlay.aniso_idx = std::clamp(aniso, 0, 4);
  s_wuhu_overlay.vsync = vsync;
  s_wuhu_overlay.fullscreen = fullscreen;
  s_wuhu_overlay.show_fps = show_fps;
  s_wuhu_overlay.muted = muted;
  s_wuhu_overlay.volume = std::clamp(volume, 0, 100);
  s_wuhu_overlay.controller_mode = std::clamp(ctrl_mode, 1, 3);
  s_wuhu_overlay.real_wiimote_count = std::clamp(real_count, 1, 4);
  s_wuhu_overlay.attach_nunchuk = attach_nunchuk;
  s_wuhu_overlay.pepomote_running = pepo_running;
  s_wuhu_overlay.pepomote_found = pepo_found;
  if (status)
    std::snprintf(s_wuhu_overlay.status_msg, sizeof(s_wuhu_overlay.status_msg), "%s", status);
  if (nick)
    std::snprintf(s_wuhu_overlay.nickname, sizeof(s_wuhu_overlay.nickname), "%s", nick);
  if (ip)
    std::snprintf(s_wuhu_overlay.host_ip, sizeof(s_wuhu_overlay.host_ip), "%s", ip);
  if (port > 0)
    s_wuhu_overlay.netplay_port = port;
  if (game_idx >= 0 && game_idx <= 2)
    s_wuhu_overlay.netplay_game = game_idx;
}

void WuhuOverlayUpdateStatus(bool pepo_running, bool pepo_found, const char* status)
{
  std::lock_guard lk(s_wuhu_overlay_mutex);
  s_wuhu_overlay.pepomote_running = pepo_running;
  s_wuhu_overlay.pepomote_found = pepo_found;
  if (status)
    std::snprintf(s_wuhu_overlay.status_msg, sizeof(s_wuhu_overlay.status_msg), "%s", status);
}

unsigned int WuhuOverlayPollActions(int* out_res_scale, const char** out_res_key,
                                    int* out_fps_target, int* out_msaa, bool* out_ssaa,
                                    int* out_aniso, bool* out_vsync, int* out_volume,
                                    int* out_ctrl_mode, int* out_real_count,
                                    bool* out_attach_nunchuk, int* out_net_game, char* out_nick,
                                    int nick_cap, char* out_ip, int ip_cap, int* out_port)
{
  std::lock_guard lk(s_wuhu_overlay_mutex);
  const unsigned int acts = s_wuhu_overlay.pending_actions;
  s_wuhu_overlay.pending_actions = 0;
  if (acts == 0)
    return 0;

  if (out_res_scale)
    *out_res_scale = ScaleFromResolutionIndex(s_wuhu_overlay.resolution_idx);
  if (out_res_key)
    *out_res_key = KeyFromResolutionIndex(s_wuhu_overlay.resolution_idx);
  if (out_fps_target)
    *out_fps_target = TargetFromFpsIndex(s_wuhu_overlay.fps_idx);
  if (out_msaa && out_ssaa)
  {
    static constexpr std::array<int, 5> kMsaa = {1, 2, 4, 8, 4};
    *out_msaa = kMsaa[std::clamp(s_wuhu_overlay.aa_idx, 0, 4)];
    *out_ssaa = (s_wuhu_overlay.aa_idx == 4);
  }
  if (out_aniso)
    *out_aniso = std::clamp(s_wuhu_overlay.aniso_idx, 0, 4);
  if (out_vsync)
    *out_vsync = s_wuhu_overlay.vsync;
  if (out_volume)
    *out_volume = std::clamp(s_wuhu_overlay.volume, 0, 100);
  if (out_ctrl_mode)
    *out_ctrl_mode = s_wuhu_overlay.controller_mode;
  if (out_real_count)
    *out_real_count = s_wuhu_overlay.real_wiimote_count;
  if (out_attach_nunchuk)
    *out_attach_nunchuk = s_wuhu_overlay.attach_nunchuk;
  if (out_net_game)
    *out_net_game = s_wuhu_overlay.netplay_game;
  if (out_nick && nick_cap > 0)
    std::snprintf(out_nick, static_cast<std::size_t>(nick_cap), "%s", s_wuhu_overlay.nickname);
  if (out_ip && ip_cap > 0)
    std::snprintf(out_ip, static_cast<std::size_t>(ip_cap), "%s", s_wuhu_overlay.host_ip);
  if (out_port)
    *out_port = s_wuhu_overlay.netplay_port;
  return acts;
}

void WuhuOverlayInputMouseWheel(float wheel_y)
{
  std::lock_guard ui_lk(s_active_ui_mutex);
  if (!s_active_onscreen_ui)
    return;
  auto lock = s_active_onscreen_ui->GetImGuiLock();
  ImGui::GetIO().AddMouseWheelEvent(0.0f, wheel_y);
}

void WuhuOverlayInputChar(unsigned int ch)
{
  std::lock_guard ui_lk(s_active_ui_mutex);
  if (!s_active_onscreen_ui)
    return;
  auto lock = s_active_onscreen_ui->GetImGuiLock();
  ImGui::GetIO().AddInputCharacter(ch);
}

void WuhuOverlayInputKey(int nav_key, bool down)
{
  static constexpr std::array<ImGuiKey, 10> kNavKeys = {
      ImGuiKey_Tab,       ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow,
      ImGuiKey_DownArrow, ImGuiKey_Backspace, ImGuiKey_Delete,     ImGuiKey_Enter,
      ImGuiKey_Home,      ImGuiKey_End};
  if (nav_key < 0 || nav_key >= static_cast<int>(kNavKeys.size()))
    return;
  std::lock_guard ui_lk(s_active_ui_mutex);
  if (!s_active_onscreen_ui)
    return;
  auto lock = s_active_onscreen_ui->GetImGuiLock();
  ImGui::GetIO().AddKeyEvent(kNavKeys[nav_key], down);
}

namespace VideoCommon
{
bool OnScreenUI::Initialize(u32 width, u32 height, float scale)
{
  std::unique_lock<std::mutex> imgui_lock(m_imgui_mutex);

  if (!IMGUI_CHECKVERSION())
  {
    PanicAlertFmt("ImGui version check failed");
    return false;
  }
  if (!ImGui::CreateContext())
  {
    PanicAlertFmt("Creating ImGui context failed");
    return false;
  }
  if (!ImPlot::CreateContext())
  {
    PanicAlertFmt("Creating ImPlot context failed");
    return false;
  }

  // Don't create an ini file. TODO: Do we want this in the future?
  ImGui::GetIO().IniFilename = nullptr;
  SetScale(scale);

  PortableVertexDeclaration vdecl = {};
  vdecl.position = {ComponentFormat::Float, 2, offsetof(ImDrawVert, pos), true, false};
  vdecl.texcoords[0] = {ComponentFormat::Float, 2, offsetof(ImDrawVert, uv), true, false};
  vdecl.colors[0] = {ComponentFormat::UByte, 4, offsetof(ImDrawVert, col), true, false};
  vdecl.stride = sizeof(ImDrawVert);
  m_imgui_vertex_format = g_gfx->CreateNativeVertexFormat(vdecl);
  if (!m_imgui_vertex_format)
  {
    PanicAlertFmt("Failed to create ImGui vertex format");
    return false;
  }

  // Font defaults
  ImGuiIO& io = ImGui::GetIO();
  m_imgui_textures.clear();

  // User supplied font
  std::string file = File::GetUserPath(D_LOAD_IDX) + "OSD_Font.ttf";

  bool font_exists = File::Exists(file);
  if (!font_exists)
  {
    // Default supplied font
    file = File::GetSysDirectory() + DIR_SEP + RESOURCES_DIR + DIR_SEP + "OSD_Font.ttf";
    font_exists = File::Exists(file);
  }

  if (font_exists)
  {
    io.Fonts->Clear();
    io.Fonts->AddFontFromFileTTF(file.c_str());
  }
#ifdef _WIN32
  else if (File::Exists("C:\\Windows\\Fonts\\segoeui.ttf"))
  {
    static constexpr ImWchar kLatin1Ranges[] = {0x0020, 0x00FF, 0};
    io.Fonts->Clear();
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 17.0f, nullptr, kLatin1Ranges);
  }
#endif

  // Setup new font management behavior
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;

  if (!RecompileImGuiPipeline())
    return false;

  {
    std::lock_guard ui_lk(s_active_ui_mutex);
    s_active_onscreen_ui = this;
  }

  m_imgui_last_frame_time = Common::Timer::NowUs();
  m_ready = true;
  BeginImGuiFrameUnlocked(width, height);  // lock is already held

  return true;
}

OnScreenUI::~OnScreenUI()
{
  {
    std::lock_guard ui_lk(s_active_ui_mutex);
    if (s_active_onscreen_ui == this)
      s_active_onscreen_ui = nullptr;
  }
  std::unique_lock<std::mutex> imgui_lock(m_imgui_mutex);

  ImGui::EndFrame();
  ImPlot::DestroyContext();
  ImGui::DestroyContext();
  m_imgui_textures.clear();
}

bool OnScreenUI::RecompileImGuiPipeline()
{
  if (g_presenter->GetBackbufferFormat() == AbstractTextureFormat::Undefined)
  {
    // No backbuffer (nogui) means no imgui rendering will happen
    // Some backends don't like making pipelines with no render targets
    return true;
  }

  const bool linear_space_output =
      g_presenter->GetBackbufferFormat() == AbstractTextureFormat::RGBA16F;

  std::unique_ptr<AbstractShader> vertex_shader = g_gfx->CreateShaderFromSource(
      ShaderStage::Vertex, FramebufferShaderGen::GenerateImGuiVertexShader(), nullptr,
      "ImGui vertex shader");
  std::unique_ptr<AbstractShader> pixel_shader = g_gfx->CreateShaderFromSource(
      ShaderStage::Pixel, FramebufferShaderGen::GenerateImGuiPixelShader(linear_space_output),
      nullptr, "ImGui pixel shader");
  if (!vertex_shader || !pixel_shader)
  {
    PanicAlertFmt("Failed to compile ImGui shaders");
    return false;
  }

  // GS is used to render the UI to both eyes in stereo modes.
  std::unique_ptr<AbstractShader> geometry_shader;
  if (g_gfx->UseGeometryShaderForUI())
  {
    geometry_shader = g_gfx->CreateShaderFromSource(
        ShaderStage::Geometry, FramebufferShaderGen::GeneratePassthroughGeometryShader(1, 1),
        nullptr, "ImGui passthrough geometry shader");
    if (!geometry_shader)
    {
      PanicAlertFmt("Failed to compile ImGui geometry shader");
      return false;
    }
  }

  AbstractPipelineConfig pconfig = {};
  pconfig.vertex_format = m_imgui_vertex_format.get();
  pconfig.vertex_shader = vertex_shader.get();
  pconfig.geometry_shader = geometry_shader.get();
  pconfig.pixel_shader = pixel_shader.get();
  pconfig.rasterization_state = RenderState::GetNoCullRasterizationState(PrimitiveType::Triangles);
  pconfig.depth_state = RenderState::GetNoDepthTestingDepthState();
  pconfig.blending_state = RenderState::GetNoBlendingBlendState();
  pconfig.blending_state.blend_enable = true;
  pconfig.blending_state.src_factor = SrcBlendFactor::SrcAlpha;
  pconfig.blending_state.dst_factor = DstBlendFactor::InvSrcAlpha;
  pconfig.blending_state.src_factor_alpha = SrcBlendFactor::Zero;
  pconfig.blending_state.dst_factor_alpha = DstBlendFactor::One;
  pconfig.framebuffer_state.color_texture_format = g_presenter->GetBackbufferFormat();
  pconfig.framebuffer_state.depth_texture_format = AbstractTextureFormat::Undefined;
  pconfig.framebuffer_state.samples = 1;
  pconfig.framebuffer_state.per_sample_shading = false;
  pconfig.usage = AbstractPipelineUsage::Utility;
  m_imgui_pipeline = g_gfx->CreatePipeline(pconfig);
  if (!m_imgui_pipeline)
  {
    PanicAlertFmt("Failed to create imgui pipeline");
    return false;
  }

  return true;
}

void OnScreenUI::BeginImGuiFrame(u32 width, u32 height)
{
  std::unique_lock<std::mutex> imgui_lock(m_imgui_mutex);
  BeginImGuiFrameUnlocked(width, height);
}

void OnScreenUI::BeginImGuiFrameUnlocked(u32 width, u32 height)
{
  m_backbuffer_width = width;
  m_backbuffer_height = height;

  const u64 current_time_us = Common::Timer::NowUs();
  const u64 time_diff_us = current_time_us - m_imgui_last_frame_time;
  const float time_diff_secs = static_cast<float>(time_diff_us / 1000000.0);
  m_imgui_last_frame_time = current_time_us;

  // Update I/O with window dimensions.
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize =
      ImVec2(static_cast<float>(m_backbuffer_width), static_cast<float>(m_backbuffer_height));
  io.DeltaTime = time_diff_secs;

  ImGui::NewFrame();
}

void OnScreenUI::DrawImGui()
{
  ImDrawData* draw_data = ImGui::GetDrawData();
  if (!draw_data)
    return;

  g_gfx->SetViewport(0.0f, 0.0f, static_cast<float>(m_backbuffer_width),
                     static_cast<float>(m_backbuffer_height), 0.0f, 1.0f);

  // Uniform buffer for draws.
  struct ImGuiUbo
  {
    float u_rcp_viewport_size_mul2[2];
    float padding[2];
  };
  ImGuiUbo ubo = {{1.0f / m_backbuffer_width * 2.0f, 1.0f / m_backbuffer_height * 2.0f}};

  // Set up common state for drawing.
  g_gfx->SetPipeline(m_imgui_pipeline.get());
  g_gfx->SetSamplerState(0, RenderState::GetPointSamplerState());
  g_vertex_manager->UploadUtilityUniforms(&ubo, sizeof(ubo));

  for (int i = 0; i < draw_data->CmdListsCount; i++)
  {
    const ImDrawList* cmdlist = draw_data->CmdLists[i];
    if (cmdlist->VtxBuffer.empty() || cmdlist->IdxBuffer.empty())
      return;

    u32 base_vertex, base_index;
    g_vertex_manager->UploadUtilityVertices(cmdlist->VtxBuffer.Data, sizeof(ImDrawVert),
                                            cmdlist->VtxBuffer.Size, cmdlist->IdxBuffer.Data,
                                            cmdlist->IdxBuffer.Size, &base_vertex, &base_index);

    for (const ImDrawCmd& cmd : cmdlist->CmdBuffer)
    {
      if (cmd.UserCallback)
      {
        cmd.UserCallback(cmdlist, &cmd);
        continue;
      }

      g_gfx->SetScissorRect(g_gfx->ConvertFramebufferRectangle(
          MathUtil::Rectangle<int>(
              static_cast<int>(cmd.ClipRect.x), static_cast<int>(cmd.ClipRect.y),
              static_cast<int>(cmd.ClipRect.z), static_cast<int>(cmd.ClipRect.w)),
          g_gfx->GetCurrentFramebuffer()));
      g_gfx->SetTexture(0, reinterpret_cast<const AbstractTexture*>(cmd.GetTexID()));
      g_gfx->DrawIndexed(base_index, cmd.ElemCount, base_vertex);
      base_index += cmd.ElemCount;
    }
  }

  // Some capture software (such as OBS) hooks SwapBuffers and uses glBlitFramebuffer to copy our
  // back buffer just before swap. Because glBlitFramebuffer honors the scissor test, the capture
  // itself will be clipped to whatever bounds were last set by ImGui, resulting in a rather useless
  // capture whenever any ImGui windows are open. We'll reset the scissor rectangle to the entire
  // viewport here to avoid this problem.
  g_gfx->SetScissorRect(g_gfx->ConvertFramebufferRectangle(
      MathUtil::Rectangle<int>(0, 0, m_backbuffer_width, m_backbuffer_height),
      g_gfx->GetCurrentFramebuffer()));
}

// Create On-Screen-Messages
void OnScreenUI::DrawDebugText()
{
  if (Config::Get(Config::MAIN_MOVIE_SHOW_OSD))
  {
    // Position under the FPS display.
    ImGui::SetNextWindowPos(
        ImVec2(ImGui::GetIO().DisplaySize.x - ImGui::GetFontSize() * m_backbuffer_scale,
               80.f * m_backbuffer_scale),
        ImGuiCond_FirstUseEver, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(5.0f * ImGui::GetFontSize() * m_backbuffer_scale,
                                               2.1f * ImGui::GetFontSize() * m_backbuffer_scale),
                                        ImGui::GetIO().DisplaySize);
    if (ImGui::Begin("Movie", nullptr, ImGuiWindowFlags_NoFocusOnAppearing))
    {
      auto& movie = Core::System::GetInstance().GetMovie();
      if (movie.IsPlayingInput())
      {
        ImGui::Text("Frame: %" PRIu64 " / %" PRIu64, movie.GetCurrentFrame(),
                    movie.GetTotalFrames());
        ImGui::Text("Input: %" PRIu64 " / %" PRIu64, movie.GetCurrentInputCount(),
                    movie.GetTotalInputCount());
      }
      else if (Config::Get(Config::MAIN_SHOW_FRAME_COUNT))
      {
        ImGui::Text("Frame: %" PRIu64, movie.GetCurrentFrame());
        if (movie.IsRecordingInput())
          ImGui::Text("Input: %" PRIu64, movie.GetCurrentInputCount());
      }
      if (Config::Get(Config::MAIN_SHOW_LAG))
        ImGui::Text("Lag: %" PRIu64 "\n", movie.GetCurrentLagCount());
      if (Config::Get(Config::MAIN_MOVIE_SHOW_INPUT_DISPLAY))
        ImGui::TextUnformatted(movie.GetInputDisplay().c_str());
      if (Config::Get(Config::MAIN_MOVIE_SHOW_RTC))
        ImGui::TextUnformatted(movie.GetRTCDisplay().c_str());
      if (Config::Get(Config::MAIN_MOVIE_SHOW_RERECORD))
        ImGui::TextUnformatted(movie.GetRerecords().c_str());
    }
    ImGui::End();
  }

  if (g_ActiveConfig.bOverlayStats)
    g_stats.Display();

  if (Config::Get(Config::GFX_SHOW_NETPLAY_MESSAGES) && g_netplay_chat_ui)
    g_netplay_chat_ui->Display();

  if (Config::Get(Config::NETPLAY_GOLF_MODE_OVERLAY) && g_netplay_golf_ui)
    g_netplay_golf_ui->Display();

  if (g_ActiveConfig.bOverlayProjStats)
    g_stats.DisplayProj();

  if (g_ActiveConfig.bOverlayScissorStats)
    g_stats.DisplayScissor();

  const std::string profile_output = Common::Profiler::ToString();
  if (!profile_output.empty())
    ImGui::TextUnformatted(profile_output.c_str());
}

void OnScreenUI::DrawChallengesAndLeaderboards()
{
  if (!Config::Get(Config::MAIN_OSD_MESSAGES))
    return;
#ifdef USE_RETRO_ACHIEVEMENTS
  auto& instance = AchievementManager::GetInstance();
  std::lock_guard lg{instance.GetLock()};
  const bool challenge_indicators_enabled = Config::Get(Config::RA_CHALLENGE_INDICATORS_ENABLED);
  const bool challenges_updated = instance.AreChallengesUpdated();
  const auto& challenges = instance.GetActiveChallenges();

  if (!challenge_indicators_enabled)
  {
    if (challenges_updated)
      instance.ResetChallengesUpdated();
    if (!m_challenge_texture_map.empty())
      m_challenge_texture_map.clear();
  }
  else if (challenges_updated || m_challenge_texture_map.size() != challenges.size())
  {
    if (challenges_updated)
      instance.ResetChallengesUpdated();
    m_challenge_texture_map.clear();
    for (const auto& name : challenges)
    {
      const auto& icon = instance.GetAchievementBadge(name, false);
      const u32 width = icon.width;
      const u32 height = icon.height;
      TextureConfig tex_config(width, height, 1, 1, 1, AbstractTextureFormat::RGBA8, 0,
                               AbstractTextureType::Texture_2DArray);
      auto res = m_challenge_texture_map.insert_or_assign(name, g_gfx->CreateTexture(tex_config));
      res.first->second->Load(0, width, height, width, icon.data.data(),
                              sizeof(u32) * width * height);
    }
  }

  float leaderboard_y = ImGui::GetIO().DisplaySize.y;
  if (challenge_indicators_enabled && !m_challenge_texture_map.empty())
  {
    float scale = ImGui::GetIO().DisplaySize.y / 1024.0;
    ImGui::SetNextWindowSize(ImVec2(0, 0));
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y), 0,
                            ImVec2(1, 1));
    if (ImGui::Begin("Challenges", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing))
    {
      for (auto& [name, texture] : m_challenge_texture_map)
      {
        ImGui::Image(*texture.get(), ImVec2(static_cast<float>(texture->GetWidth()) * scale,
                                            static_cast<float>(texture->GetHeight()) * scale));
        ImGui::SameLine();
      }
    }
    leaderboard_y -= ImGui::GetWindowHeight();
    ImGui::End();
  }

  const auto& leaderboard_progress = instance.GetActiveLeaderboards();
  if (Config::Get(Config::RA_LEADERBOARD_TRACKER_ENABLED) && !leaderboard_progress.empty())
  {
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x, leaderboard_y), 0,
                            ImVec2(1.0, 1.0));
    ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f));
    if (ImGui::Begin("Leaderboards", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing))
    {
      for (const auto& value : leaderboard_progress)
        ImGui::TextUnformatted(value.c_str());
    }
    ImGui::End();
  }
#endif  // USE_RETRO_ACHIEVEMENTS
}

void OnScreenUI::Finalize()
{
  auto lock = GetImGuiLock();

  auto& perf_metrics = Core::System::GetInstance().GetPerfMetrics();
  perf_metrics.DrawImGuiStats(m_backbuffer_scale);
  DrawDebugText();
  OSD::DrawMessages();
  DrawChallengesAndLeaderboards();
  DrawWuhuInGameOverlay(m_backbuffer_scale);
  ImGui::Render();

  // Check for font changes
  ImGuiStyle& style = ImGui::GetStyle();
  const int size = Config::Get(Config::MAIN_OSD_FONT_SIZE);
  if (size != style.FontSizeBase)
    style.FontSizeBase = static_cast<float>(size);

  // Create or update fonts.
  ImDrawData* draw_data = ImGui::GetDrawData();
  if (draw_data->Textures != nullptr)
    for (ImTextureData* tex : *draw_data->Textures)
      if (tex->Status != ImTextureStatus_OK)
        UpdateImguiTexture(tex);
}

void OnScreenUI::UpdateImguiTexture(ImTextureData* tex)
{
  if (tex->Status == ImTextureStatus_WantCreate)
  {
    // Create new font texture.
    IM_ASSERT(tex->TexID == ImTextureID_Invalid);
    IM_ASSERT(tex->Format == ImTextureFormat_RGBA32);

    TextureConfig font_tex_config(tex->Width, tex->Height, 1, 1, 1, AbstractTextureFormat::RGBA8, 0,
                                  AbstractTextureType::Texture_2DArray);
    std::unique_ptr<AbstractTexture> font_tex =
        g_gfx->CreateTexture(font_tex_config, "ImGui font texture");

    if (!font_tex)
    {
      PanicAlertFmt("Failed to create ImGui texture");
      return;
    }

    font_tex->Load(0, tex->Width, tex->Height, tex->Width, tex->Pixels,
                   sizeof(u32) * tex->Width * tex->Height);

    tex->SetTexID(static_cast<ImTextureID>(*font_tex.get()));
    // Keeps the texture alive.
    m_imgui_textures.push_back(std::move(font_tex));
    tex->SetStatus(ImTextureStatus_OK);
  }
  else if (tex->Status == ImTextureStatus_WantUpdates)
  {
    AbstractTexture* font_tex = reinterpret_cast<AbstractTexture*>(tex->GetTexID());

    if (!font_tex || tex->TexID == ImTextureID_Invalid)
    {
      PanicAlertFmt("ImGui texture not created before update");
      return;
    }

    for (const ImTextureRect& r : tex->Updates)
    {
      // Rect of texture that will be updated.
      const int x_offset = static_cast<int>(r.x);
      const int y_offset = static_cast<int>(r.y);
      const int width = static_cast<int>(r.w);
      const int height = static_cast<int>(r.h);

      // Create a staging texture to update the font texture with.
      TextureConfig font_tex_config(width, height, 1, 1, 1, AbstractTextureFormat::RGBA8, 0,
                                    AbstractTextureType::Texture_2DArray);
      std::unique_ptr<AbstractStagingTexture> stage =
          g_gfx->CreateStagingTexture(StagingTextureType::Upload, font_tex_config);

      const int src_pitch = width * tex->BytesPerPixel;

      // Write to staging texture.
      for (int y = 0; y < height; y++)
      {
        const MathUtil::Rectangle<int> rect_line = {0, y, width, y + 1};
        stage->WriteTexels(rect_line, tex->GetPixelsAt(x_offset, y_offset + y), src_pitch);
      }

      // Copy to font texture.
      const MathUtil::Rectangle<int> rect_staging = {0, 0, width, height};
      const MathUtil::Rectangle<int> rect_target = {x_offset, y_offset, width + x_offset,
                                                    height + y_offset};

      stage->CopyToTexture(rect_staging, font_tex, rect_target, 0, 0);
    }

    tex->SetStatus(ImTextureStatus_OK);
  }
  else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0)
  {
    AbstractTexture* font_tex = reinterpret_cast<AbstractTexture*>(tex->GetTexID());

    tex->SetTexID(ImTextureID_Invalid);

    m_imgui_textures.erase(
        std::find_if(m_imgui_textures.begin(), m_imgui_textures.end(),
                     [font_tex](auto& element) { return element.get() == font_tex; }));

    tex->Status = ImTextureStatus_Destroyed;
  }
}

std::unique_lock<std::mutex> OnScreenUI::GetImGuiLock()
{
  return std::unique_lock<std::mutex>(m_imgui_mutex);
}

void OnScreenUI::SetScale(float backbuffer_scale)
{
  ImGui::GetIO().DisplayFramebufferScale.x = backbuffer_scale;
  ImGui::GetIO().DisplayFramebufferScale.y = backbuffer_scale;

  // ScaleAllSizes scales in-place, so calling it twice will double-apply the scale
  // Reset the style first so that the scale is applied to the base style, not an already-scaled one
  ImGuiStyle& style = ImGui::GetStyle();
  style = {};
  style.FontScaleMain = backbuffer_scale;
  style.WindowRounding = 7.0f;
  style.ScaleAllSizes(backbuffer_scale);

  m_backbuffer_scale = backbuffer_scale;
}
void OnScreenUI::SetKeyMap(const DolphinKeyMap& key_map)
{
  static constexpr DolphinKeyMap dolphin_to_imgui_map = {
      ImGuiKey_Tab,       ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_UpArrow,
      ImGuiKey_DownArrow, ImGuiKey_PageUp,    ImGuiKey_PageDown,   ImGuiKey_Home,
      ImGuiKey_End,       ImGuiKey_Insert,    ImGuiKey_Delete,     ImGuiKey_Backspace,
      ImGuiKey_Space,     ImGuiKey_Enter,     ImGuiKey_Escape,     ImGuiKey_KeypadEnter,
      ImGuiKey_A,         ImGuiKey_C,         ImGuiKey_V,          ImGuiKey_X,
      ImGuiKey_Y,         ImGuiKey_Z,
  };

  auto lock = GetImGuiLock();

  if (!ImGui::GetCurrentContext())
    return;

  m_dolphin_to_imgui_map.clear();
  for (int dolphin_key = 0; dolphin_key <= static_cast<int>(DolphinKey::Z); dolphin_key++)
  {
    const int imgui_key = dolphin_to_imgui_map[DolphinKey(dolphin_key)];
    if (imgui_key >= 0)
    {
      const int mapped_key = key_map[DolphinKey(dolphin_key)];
      m_dolphin_to_imgui_map[mapped_key & 0x1FF] = imgui_key;
    }
  }
}

void OnScreenUI::SetKey(u32 key, bool is_down, const char* chars)
{
  auto lock = GetImGuiLock();
  if (auto iter = m_dolphin_to_imgui_map.find(key); iter != m_dolphin_to_imgui_map.end())
    ImGui::GetIO().AddKeyEvent((ImGuiKey)iter->second, is_down);

  if (chars)
    ImGui::GetIO().AddInputCharactersUTF8(chars);
}

void OnScreenUI::SetMousePos(float x, float y)
{
  auto lock = GetImGuiLock();

  ImGui::GetIO().AddMousePosEvent(x, y);
}

void OnScreenUI::SetMousePress(u32 button_mask)
{
  auto lock = GetImGuiLock();

  for (size_t i = 0; i < std::size(ImGui::GetIO().MouseDown); i++)
  {
    ImGui::GetIO().AddMouseButtonEvent(static_cast<int>(i), (button_mask & (1u << i)) != 0);
  }
}

}  // namespace VideoCommon
