// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DolphinNoGUI/Platform.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/ConfigManager.h"
#include "Core/Core.h"
#include "Core/SavestateLayout.h"
#include "Core/State.h"
#include "Core/System.h"

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/StringUtil.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <windows.h>
#include <climits>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <thread>

#include "AudioCommon/AudioCommon.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/HW/Wiimote.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "VideoCommon/OnScreenDisplay.h"
#include "VideoCommon/Present.h"
#include "resource.h"

extern std::atomic<bool> g_wuhu_window_minimized;

extern void WuhuOverlaySetOpen(bool open);
extern bool WuhuOverlayIsOpen();
extern void WuhuOverlaySyncFromRuntime(int efb_scale, const char* res_key, int interp_target,
                                       int msaa, bool ssaa, int aniso, bool vsync, bool fullscreen,
                                       bool show_fps, bool muted, int volume, int ctrl_mode,
                                       int real_count, bool attach_nunchuk, bool pepo_running,
                                       bool pepo_found, const char* status, const char* nick,
                                       const char* ip, int port, int game_idx);
extern void WuhuOverlayUpdateStatus(bool pepo_running, bool pepo_found, const char* status);
extern unsigned int WuhuOverlayPollActions(int* out_res_scale, const char** out_res_key,
                                           int* out_fps_target, int* out_msaa, bool* out_ssaa,
                                           int* out_aniso, bool* out_vsync, int* out_volume,
                                           int* out_ctrl_mode, int* out_real_count,
                                           bool* out_attach_nunchuk, int* out_net_game,
                                           char* out_nick, int nick_cap, char* out_ip, int ip_cap,
                                           int* out_port);
extern void WuhuOverlayInputMouseWheel(float wheel_y);
extern void WuhuOverlayInputChar(unsigned int ch);
extern void WuhuOverlayInputKey(int nav_key, bool down);

namespace
{
// Menu command ids. Load State entries are allocated a contiguous range,
// since the list is rebuilt from disk each time the menu opens.
constexpr UINT ID_SAVE_STATE = 41001;
constexpr UINT ID_PAUSE = 41002;
constexpr UINT ID_MUTE = 41003;
constexpr UINT ID_FULLSCREEN = 41004;
constexpr UINT ID_SHOW_FPS = 41005;
constexpr UINT ID_LOAD_STATE_FIRST = 41100;
constexpr UINT ID_LOAD_STATE_LAST = 41199;

// Hold-to-fast-forward target. 2x is fast enough to skip a cutscene without
// outrunning what most hosts can actually emulate.
constexpr float FAST_FORWARD_SPEED = 2.0f;

namespace fs = std::filesystem;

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

fs::path WuhuExeDir()
{
  wchar_t buf[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, buf, MAX_PATH) == 0)
    return fs::current_path();
  return fs::path(buf).parent_path();
}

bool IsPepoMoteRunningW()
{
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
}

std::optional<fs::path> FindPepoMoteExeW(const fs::path& port_pc_dir)
{
  std::error_code ec;
  std::vector<fs::path> candidates = {
      port_pc_dir / "PepoMote.exe",
      port_pc_dir.parent_path() / "PepoMote.exe",
  };
  if (const char* user_profile = std::getenv("USERPROFILE"))
  {
    const fs::path up(user_profile);
    candidates.push_back(up / "Desktop" / "PepoMote" / "PepoMote.exe");
    candidates.push_back(up / "Desktop" / "PepoMote.exe");
    candidates.push_back(up / "Desktop" / "03_Juegos_y_Emuladores" / "PepoMote" / "PepoMote.exe");
  }
  for (const auto& c : candidates)
  {
    if (fs::is_regular_file(c, ec))
      return c;
  }
  return std::nullopt;
}

void WriteDsuConfig(const fs::path& config_dir)
{
  std::error_code ec;
  fs::create_directories(config_dir, ec);
  std::ofstream out(config_dir / "DSUClient.ini", std::ios::trunc);
  if (out)
  {
    out << "[Server]\n"
        << "Enabled = True\n"
        << "Entries = PepoMote:127.0.0.1:26760;\n";
  }
  const Config::Info<bool> dsu_enabled{{Config::System::DualShockUDPClient, "Server", "Enabled"},
                                       false};
  const Config::Info<std::string> dsu_entries{
      {Config::System::DualShockUDPClient, "Server", "Entries"}, ""};
  Config::SetBaseOrCurrent(dsu_enabled, true);
  Config::SetBaseOrCurrent(dsu_entries, std::string("PepoMote:127.0.0.1:26760;"));
}

bool ApplyControllerModeIni(const fs::path& config_dir, int mode, int real_count,
                            bool attach_nunchuk)
{
  std::error_code ec;
  fs::create_directories(config_dir, ec);
  WriteDsuConfig(config_dir);
  const fs::path ini_path = config_dir / "WiimoteNew.ini";
  std::ofstream out(ini_path, std::ios::trunc);
  if (!out)
    return false;

  if (mode == 3)
  {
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
        << "[Wiimote2]\nSource = 0\n[Wiimote3]\nSource = 0\n[Wiimote4]\nSource = 0\n";
    return true;
  }

  for (int i = 1; i <= 4; ++i)
  {
    out << "[Wiimote" << i << "]\n";
    if (mode == 2)
    {
      out << "Source = " << (i <= real_count ? 2 : 0) << "\n";
      continue;
    }
    if (i == 1)
    {
      out << "Device = DInput/0/Keyboard Mouse\n"
          << "Source = 1\n"
          << "Buttons/A = `Click 0` | `SPACE` | `RETURN`\n"
          << "Buttons/B = `Click 1` | `LSHIFT`\n"
          << "Buttons/1 = `1`\n"
          << "Buttons/2 = `2`\n"
          << "Buttons/- = `BACK`\n"
          << "Buttons/+ = `EQUALS`\n"
          << "Buttons/Home = `TAB`\n"
          << "D-Pad/Up = `W` | `UP`\n"
          << "D-Pad/Down = `S` | `DOWN`\n"
          << "D-Pad/Left = `A` | `LEFT`\n"
          << "D-Pad/Right = `D` | `RIGHT`\n"
          << "IR/Up = `Cursor Y-`\n"
          << "IR/Down = `Cursor Y+`\n"
          << "IR/Left = `Cursor X-`\n"
          << "IR/Right = `Cursor X+`\n"
          << "Swing/Up = `I`\n"
          << "Swing/Down = `K`\n"
          << "Swing/Left = `J`\n"
          << "Swing/Right = `L`\n"
          << "Swing/Forward = `F` | `Click 2`\n"
          << "Swing/Backward = `R`\n"
          << "Tilt/Left = `Q`\n"
          << "Tilt/Right = `E`\n"
          << "Shake/X = `F` | `Click 2`\n"
          << "Shake/Y = `F` | `Click 2`\n"
          << "Shake/Z = `F` | `Click 2`\n"
          << "Extension = " << (attach_nunchuk ? "Nunchuk" : "None") << "\n"
          << "Extension/Attach MotionPlus = True\n"
          << "Nunchuk/Buttons/C = `LCONTROL`\n"
          << "Nunchuk/Buttons/Z = `LSHIFT`\n"
          << "Nunchuk/Stick/Up = `W`\n"
          << "Nunchuk/Stick/Down = `S`\n"
          << "Nunchuk/Stick/Left = `A`\n"
          << "Nunchuk/Stick/Right = `D`\n";
    }
    else
    {
      out << "Source = 0\n";
    }
  }
  return true;
}

int ReadControllerModeIni(const fs::path& config_dir, int* out_real_count,
                          bool* out_attach_nunchuk)
{
  *out_real_count = 1;
  if (out_attach_nunchuk)
    *out_attach_nunchuk = false;
  std::ifstream in(config_dir / "WiimoteNew.ini");
  if (!in)
    return 1;
  std::string line;
  int slot = 0;
  int src1 = 1;
  int real_cnt = 0;
  bool pepo = false;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.starts_with("[Wiimote"))
      slot = (line.size() >= 10 && line[8] >= '1' && line[8] <= '4') ? (line[8] - '0') : 0;
    else if (slot == 1 && line.find("DSUClient/0/PepoMote") != std::string::npos)
      pepo = true;
    else if (slot == 1 && line.starts_with("Extension ="))
    {
      if (out_attach_nunchuk)
        *out_attach_nunchuk = (line.find("Nunchuk") != std::string::npos);
    }
    else if (slot >= 1 && slot <= 4 && line.starts_with("Source"))
    {
      const auto pos = line.find('=');
      if (pos != std::string::npos)
      {
        const int v = std::atoi(line.c_str() + pos + 1);
        if (slot == 1) src1 = v;
        if (v == 2) ++real_cnt;
      }
    }
  }
  if (real_cnt > 0) *out_real_count = real_cnt;
  if (src1 == 2) return 2;
  if (pepo) return 3;
  return 1;
}

std::string ReadConfigIniResolutionKey(const fs::path& user_dir)
{
  std::ifstream in(user_dir / "config.ini");
  if (!in)
    return {};
  std::string line;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.starts_with("resolution="))
      return line.substr(11);
  }
  return {};
}

void PersistConfigIniResolutionKey(const fs::path& user_dir, const char* res_key)
{
  if (!res_key || !*res_key)
    return;
  const fs::path cfg_path = user_dir / "config.ini";
  std::ifstream in(cfg_path);
  if (!in)
    return;
  std::vector<std::string> lines;
  std::string line;
  bool replaced = false;
  while (std::getline(in, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.starts_with("resolution="))
    {
      lines.push_back(std::string("resolution=") + res_key);
      replaced = true;
    }
    else
    {
      lines.push_back(line);
    }
  }
  in.close();
  if (!replaced)
    return;
  std::ofstream out(cfg_path, std::ios::trunc);
  if (!out)
    return;
  for (const auto& l : lines)
    out << l << '\n';
}

void PersistGfxIni(const fs::path& config_dir, int efb_scale, int interp_target, int msaa,
                   bool ssaa, int aniso, bool vsync, bool show_fps)
{
  std::error_code ec;
  fs::create_directories(config_dir, ec);
  std::ofstream out(config_dir / "GFX.ini", std::ios::trunc);
  if (!out)
    return;
  out << "[Hardware]\n"
      << "VSync = " << (vsync ? "True" : "False") << '\n'
      << "[Settings]\n"
      << "AspectRatio = 0\n"
      << "BackendMultithreading = True\n"
      << "DumpTextures = False\n"
      << "FastDepthCalc = True\n"
      << "InternalResolution = " << efb_scale << '\n'
      << "MSAA = " << msaa << '\n'
      << "SSAA = " << (ssaa ? "True" : "False") << '\n'
      << "ShowFPS = " << (show_fps ? "True" : "False") << '\n'
      << "ShowSpeedColors = True\n"
      << "ShaderCache = True\n"
      << "ShaderCompilationMode = 2\n"
      << "ShaderCompilerThreads = 4\n"
      << "ShaderPrecompilerThreads = 4\n"
      << "WaitForShadersBeforeStarting = True\n"
      << "[Enhancements]\n"
      << "DisableCopyFilter = True\n"
      << "ForceTrueColor = True\n"
      << "MaxAnisotropy = " << aniso << '\n'
      << "FrameInterpolationTarget = " << interp_target << '\n'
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

bool SpawnNoConsoleAndExit(const fs::path& exe_path, const std::wstring& cmd_args,
                           const fs::path& cwd, bool hide_console)
{
  std::wstring full = L"\"" + exe_path.wstring() + L"\" " + cmd_args;
  std::vector<wchar_t> buf(full.begin(), full.end());
  buf.push_back(L'\0');
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const DWORD flags = hide_console ? CREATE_NO_WINDOW : 0;
  if (!CreateProcessW(exe_path.c_str(), buf.data(), nullptr, nullptr, FALSE, flags, nullptr,
                      cwd.c_str(), &si, &pi))
  {
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

class PlatformWin32 final : public Platform
{
public:
  ~PlatformWin32() override;

  bool Init() override;
  void SetTitle(const std::string& string) override;
  void MainLoop() override;

  WindowSystemInfo GetWindowSystemInfo() const override;

private:
  static constexpr TCHAR WINDOW_CLASS_NAME[] = _T("DolphinNoGUI");

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

  static bool RegisterRenderWindowClass();
  bool CreateRenderWindow();
  bool CreateMenus();
  void RefreshMenu(HMENU menu);
  void SaveStateToStatesDirectory();
  void LoadLatestStateFromDirectory();
  void SyncOverlayFromCurrentState();
  void ProcessOverlayActions();
  void ToggleFullscreen();
  void ToggleInGameFpsOverlay();
  void UpdateWindowPosition();
  void ProcessEvents();

  HWND m_hwnd{};
  HMENU m_menu{};
  HMENU m_file_menu{};
  HMENU m_load_menu{};
  HMENU m_view_menu{};
  // Parallel to the Load State menu entries, rebuilt whenever it opens.
  std::vector<std::string> m_load_state_paths;
  std::time_t m_last_save_time{};
  std::size_t m_save_sequence{};
  bool m_fullscreen = false;
  bool m_menu_visible = false;
  bool m_overlay_open = false;
  u32 m_overlay_mouse_mask = 0;
  std::chrono::steady_clock::time_point m_last_pepo_poll{};
  LONG m_windowed_style = 0;
  RECT m_windowed_rect{};

  int m_window_x = Config::Get(Config::MAIN_RENDER_WINDOW_XPOS);
  int m_window_y = Config::Get(Config::MAIN_RENDER_WINDOW_YPOS);
  int m_window_width = Config::Get(Config::MAIN_RENDER_WINDOW_WIDTH);
  int m_window_height = Config::Get(Config::MAIN_RENDER_WINDOW_HEIGHT);
};

PlatformWin32::~PlatformWin32()
{
  timeEndPeriod(1);
  if (m_hwnd)
    DestroyWindow(m_hwnd);
}

bool PlatformWin32::RegisterRenderWindowClass()
{
  WNDCLASSEX wc = {};
  wc.cbSize = sizeof(WNDCLASSEX);
  wc.style = 0;
  wc.lpfnWndProc = WndProc;
  wc.cbClsExtra = 0;
  wc.cbWndExtra = 0;
  wc.hInstance = GetModuleHandle(nullptr);
  wc.hIcon = LoadIcon(wc.hInstance, MAKEINTRESOURCE(1));
  if (!wc.hIcon)
    wc.hIcon = LoadIcon(wc.hInstance, IDI_ICON1);
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(11, 15, 24));
  wc.lpszMenuName = nullptr;
  wc.lpszClassName = WINDOW_CLASS_NAME;
  wc.hIconSm = wc.hIcon;

  if (!RegisterClassEx(&wc))
  {
    MessageBox(nullptr, _T("Window registration failed."), _T("Error"), MB_ICONERROR | MB_OK);
    return false;
  }

  return true;
}

bool PlatformWin32::CreateRenderWindow()
{
  m_hwnd = CreateWindowEx(0, WINDOW_CLASS_NAME, _T("WuhuCompiled"), WS_OVERLAPPEDWINDOW,
                          m_window_x < 0 ? CW_USEDEFAULT : m_window_x,
                          m_window_y < 0 ? CW_USEDEFAULT : m_window_y, m_window_width,
                          m_window_height, nullptr, nullptr, GetModuleHandle(nullptr), this);
  if (!m_hwnd)
  {
    MessageBox(nullptr, _T("CreateWindowEx failed."), _T("Error"), MB_ICONERROR | MB_OK);
    return false;
  }

  ShowWindow(m_hwnd, SW_SHOW);
  UpdateWindow(m_hwnd);
  return true;
}

bool PlatformWin32::CreateMenus()
{
  m_menu = CreateMenu();
  m_file_menu = CreatePopupMenu();
  m_load_menu = CreatePopupMenu();
  m_view_menu = CreatePopupMenu();
  if (!m_menu || !m_file_menu || !m_load_menu || !m_view_menu)
    return false;

  AppendMenuW(m_file_menu, MF_STRING, ID_SAVE_STATE, L"&Guardar Estado\tF1");
  AppendMenuW(m_file_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(m_load_menu), L"&Cargar Estado");
  AppendMenuW(m_file_menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m_file_menu, MF_STRING, ID_PAUSE, L"&Pausar");

  AppendMenuW(m_view_menu, MF_STRING, ID_FULLSCREEN, L"&Pantalla Completa\tAlt+Enter / F11");
  AppendMenuW(m_view_menu, MF_STRING, ID_SHOW_FPS, L"&Mostrar Contador FPS Interno\tF3");
  AppendMenuW(m_view_menu, MF_STRING, ID_MUTE, L"&Silenciar Audio");

  AppendMenuW(m_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(m_file_menu), L"&Archivo");
  AppendMenuW(m_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(m_view_menu), L"&Vista");
  // Keep the menu bar hidden by default for a clean native PC game look (toggleable with F10)
  m_menu_visible = false;
  SetMenu(m_hwnd, nullptr);
  return true;
}

// Rebuilt on open rather than cached: states are written by this process while
// the menu is closed, and by the launcher between sessions.
void PlatformWin32::RefreshMenu(const HMENU menu)
{
  if (menu == m_file_menu)
  {
    auto& system = Core::System::GetInstance();
    const bool paused = Core::GetState(system) == Core::State::Paused;
    CheckMenuItem(m_file_menu, ID_PAUSE, MF_BYCOMMAND | (paused ? MF_CHECKED : MF_UNCHECKED));
    return;
  }

  if (menu == m_view_menu)
  {
    CheckMenuItem(m_view_menu, ID_MUTE,
                  MF_BYCOMMAND |
                      (Config::Get(Config::MAIN_AUDIO_MUTED) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m_view_menu, ID_FULLSCREEN,
                  MF_BYCOMMAND | (m_fullscreen ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(m_view_menu, ID_SHOW_FPS,
                  MF_BYCOMMAND |
                      (Config::Get(Config::GFX_SHOW_FPS) ? MF_CHECKED : MF_UNCHECKED));
    return;
  }

  if (menu != m_load_menu)
    return;

  while (DeleteMenu(m_load_menu, 0, MF_BYPOSITION))
  {
  }
  m_load_state_paths.clear();

  // Location, extension and order all come from State::Layout, so this menu and
  // any frontend listing the same directory cannot disagree.
  const std::vector<std::filesystem::path> states =
       State::Layout::List(StringToPath(File::GetUserPath(D_STATESAVES_IDX)));

  if (states.empty())
  {
    AppendMenuW(m_load_menu, MF_STRING | MF_GRAYED, 0, L"(no savestates)");
    return;
  }

  const std::size_t limit = std::min<std::size_t>(
      states.size(), ID_LOAD_STATE_LAST - ID_LOAD_STATE_FIRST + 1);
  for (std::size_t i = 0; i < limit; ++i)
  {
    AppendMenuW(m_load_menu, MF_STRING, ID_LOAD_STATE_FIRST + i,
                states[i].filename().wstring().c_str());
    m_load_state_paths.push_back(PathToString(states[i]));
  }
}

void PlatformWin32::SaveStateToStatesDirectory()
{
  const std::string directory = File::GetUserPath(D_STATESAVES_IDX);
  File::CreateFullPath(directory);
  const std::time_t now = std::time(nullptr);
  if (now == m_last_save_time)
    ++m_save_sequence;
  else
  {
    m_last_save_time = now;
    m_save_sequence = 0;
  }

  const std::filesystem::path path =
      StringToPath(directory) /
      State::Layout::TimestampedName(now, m_save_sequence, State::Layout::MANUAL_PREFIX);
  State::SaveAs(Core::System::GetInstance(), PathToString(path));
  OSD::AddMessage("Partida rápida guardada [F1]", OSD::Duration::SHORT, OSD::Color::GREEN);
}

void PlatformWin32::LoadLatestStateFromDirectory()
{
  const std::vector<fs::path> states =
      State::Layout::List(StringToPath(File::GetUserPath(D_STATESAVES_IDX)));
  if (states.empty())
  {
    OSD::AddMessage("No hay partidas rápidas guardadas", OSD::Duration::SHORT, OSD::Color::YELLOW);
    return;
  }
  State::LoadAs(Core::System::GetInstance(), PathToString(states.front()));
  OSD::AddMessage("Partida rápida cargada", OSD::Duration::SHORT, OSD::Color::CYAN);
}

void PlatformWin32::SyncOverlayFromCurrentState()
{
  const fs::path config_dir = StringToPath(File::GetUserPath(D_CONFIG_IDX));
  const fs::path user_dir = StringToPath(File::GetUserPath(D_USER_IDX));
  const fs::path exe_dir = WuhuExeDir();
  int real_cnt = 1;
  bool attach_nunchuk = false;
  const int ctrl_mode = ReadControllerModeIni(config_dir, &real_cnt, &attach_nunchuk);
  const std::string res_key = ReadConfigIniResolutionKey(user_dir);
  const bool pepo_run = IsPepoMoteRunningW();
  const bool pepo_found = FindPepoMoteExeW(exe_dir).has_value();

  WuhuOverlaySyncFromRuntime(
      Config::Get(Config::GFX_EFB_SCALE),
      res_key.empty() ? nullptr : res_key.c_str(),
      Config::Get(Config::GFX_ENHANCE_FRAME_INTERPOLATION_TARGET),
      static_cast<int>(Config::Get(Config::GFX_MSAA)),
      Config::Get(Config::GFX_SSAA),
      static_cast<int>(Config::Get(Config::GFX_ENHANCE_MAX_ANISOTROPY)),
      Config::Get(Config::GFX_VSYNC),
      m_fullscreen,
      Config::Get(Config::GFX_SHOW_FPS),
      Config::Get(Config::MAIN_AUDIO_MUTED),
      Config::Get(Config::MAIN_AUDIO_VOLUME),
      ctrl_mode, real_cnt, attach_nunchuk, pepo_run, pepo_found,
      ctrl_mode == 3 ? "Perfil PepoMote listo (UDP 127.0.0.1:26760)"
                     : (ctrl_mode == 2 ? "Wiimote Bluetooth activo" : "Modo Teclado/Ratón/Mando PC"),
      nullptr, nullptr, 0, -1);
}

void PlatformWin32::ProcessOverlayActions()
{
  const bool is_open_now = WuhuOverlayIsOpen();
  if (m_overlay_open != is_open_now)
  {
    m_overlay_open = is_open_now;
    if (!m_overlay_open && g_presenter)
      g_presenter->SetMousePress(0);
  }

  const fs::path exe_dir = WuhuExeDir();
  const fs::path config_dir = StringToPath(File::GetUserPath(D_CONFIG_IDX));
  fs::path user_dir = StringToPath(File::GetUserPath(D_USER_IDX));
  {
    std::wstring us = user_dir.wstring();
    while (us.size() > 3 && (us.back() == L'\\' || us.back() == L'/'))
      us.pop_back();
    user_dir = fs::path(us);
  }
  const fs::path root_dir =
      fs::is_directory(exe_dir.parent_path() / "extracted") ? exe_dir.parent_path() : exe_dir;

  if (m_overlay_open)
  {
    const auto now = std::chrono::steady_clock::now();
    if (now - m_last_pepo_poll > std::chrono::milliseconds(1500))
    {
      m_last_pepo_poll = now;
      WuhuOverlayUpdateStatus(IsPepoMoteRunningW(), FindPepoMoteExeW(exe_dir).has_value(), nullptr);
    }
  }

  int res_scale = 3;
  const char* res_key = nullptr;
  int fps_target = 999;
  int msaa = 1;
  bool ssaa = false;
  int aniso = 2;
  bool vsync = false;
  int volume = 100;
  int ctrl_mode = 1;
  int real_count = 1;
  bool attach_nunchuk = false;
  int net_game = 1;
  char nick[64] = {};
  char ip[128] = {};
  int port = 2626;
  const unsigned int acts =
      WuhuOverlayPollActions(&res_scale, &res_key, &fps_target, &msaa, &ssaa, &aniso, &vsync,
                             &volume, &ctrl_mode, &real_count, &attach_nunchuk, &net_game, nick,
                             sizeof(nick), ip, sizeof(ip), &port);
  if (acts == 0)
    return;

  if (acts & kActApplyGfx)
  {
    Config::SetBaseOrCurrent(Config::GFX_EFB_SCALE, res_scale);
    Config::SetBaseOrCurrent(Config::GFX_ENHANCE_FRAME_INTERPOLATION_TARGET, fps_target);
    Config::SetBaseOrCurrent(Config::GFX_MSAA, static_cast<u32>(msaa));
    Config::SetBaseOrCurrent(Config::GFX_SSAA, ssaa);
    Config::SetBaseOrCurrent(Config::GFX_ENHANCE_MAX_ANISOTROPY,
                             static_cast<AnisotropicFilteringMode>(aniso));
    Config::SetBaseOrCurrent(Config::GFX_VSYNC, vsync);
    PersistGfxIni(config_dir, res_scale, fps_target, msaa, ssaa, aniso, vsync,
                  Config::Get(Config::GFX_SHOW_FPS));
    PersistConfigIniResolutionKey(user_dir, res_key);
    OSD::AddMessage("Gráficos aplicados en vivo", OSD::Duration::SHORT, OSD::Color::GREEN);
  }
  if (acts & kActToggleFullscreen)
  {
    ToggleFullscreen();
  }
  if (acts & kActToggleFps)
  {
    ToggleInGameFpsOverlay();
    PersistGfxIni(config_dir, res_scale, fps_target, msaa, ssaa, aniso, vsync,
                  Config::Get(Config::GFX_SHOW_FPS));
  }
  if (acts & kActToggleMute)
  {
    auto& system = Core::System::GetInstance();
    AudioCommon::ToggleMuteVolume(system);
    const bool now_muted = Config::Get(Config::MAIN_AUDIO_MUTED);
    OSD::AddMessage(now_muted ? "Audio silenciado" : "Audio activado", OSD::Duration::SHORT,
                    now_muted ? OSD::Color::YELLOW : OSD::Color::GREEN);
    SyncOverlayFromCurrentState();
  }
  if (acts & kActSetVolume)
  {
    auto& system = Core::System::GetInstance();
    const int clamped_vol = std::clamp(volume, 0, 100);
    Config::SetBaseOrCurrent(Config::MAIN_AUDIO_VOLUME, clamped_vol);
    if (clamped_vol > 0 && Config::Get(Config::MAIN_AUDIO_MUTED))
      Config::SetBaseOrCurrent(Config::MAIN_AUDIO_MUTED, false);
    AudioCommon::UpdateSoundStream(system);
    SyncOverlayFromCurrentState();
  }
  if (acts & kActSaveState)
  {
    SaveStateToStatesDirectory();
  }
  if (acts & kActLoadState)
  {
    LoadLatestStateFromDirectory();
  }
  if (acts & kActLaunchPepo)
  {
    ApplyControllerModeIni(config_dir, 3, real_count, attach_nunchuk);
    SetEnvironmentVariableW(L"PEPOMOTE_DOLPHIN_DIR", config_dir.wstring().c_str());
    if (auto pepo = FindPepoMoteExeW(exe_dir))
    {
      ShellExecuteW(m_hwnd, L"open", pepo->c_str(), nullptr, pepo->parent_path().c_str(), SW_SHOWNORMAL);
      auto& system = Core::System::GetInstance();
      {
        const Core::CPUThreadGuard guard(system);
        g_controller_interface.RefreshDevices();
        Wiimote::LoadConfig();
      }
      WuhuOverlayUpdateStatus(true, true, "PepoMote.exe lanzado y perfil DSU vinculado");
      OSD::AddMessage("PepoMote.exe lanzado y vinculado", OSD::Duration::SHORT, OSD::Color::CYAN);
    }
  }
  if (acts & kActApplyCtrl)
  {
    ApplyControllerModeIni(config_dir, ctrl_mode, real_count, attach_nunchuk);
    auto& system = Core::System::GetInstance();
    {
      const Core::CPUThreadGuard guard(system);
      g_controller_interface.RefreshDevices();
      Wiimote::LoadConfig();
      WiimoteReal::Refresh();
    }
    const char* msg = ctrl_mode == 3
                          ? (attach_nunchuk ? "PepoMote + Nunchuk recargado"
                                            : "PepoMote + MotionPlus recargado (sin Nunchuk)")
                          : (ctrl_mode == 2
                                 ? "Wiimote Bluetooth recargado"
                                 : (attach_nunchuk ? "Modo PC + Nunchuk recargado"
                                                   : "Modo PC recargado (sin Nunchuk — listo para Ping-Pong)"));
    WuhuOverlayUpdateStatus(IsPepoMoteRunningW(), FindPepoMoteExeW(exe_dir).has_value(), msg);
    OSD::AddMessage(msg, OSD::Duration::SHORT, OSD::Color::CYAN);
  }

  auto launch_game_or_netplay = [&](int g_idx, int net_mode) {
    struct GSpec { const wchar_t* folder; const wchar_t* dll; const wchar_t* title; };
    static constexpr GSpec kSpecs[] = {
        {L"wii_sports", L"gRSPE01_recomp.dll", L"Wii Sports (Port Nativo PC)"},
        {L"wii_sports_resort", L"gRZTE01_recomp.dll", L"Wii Sports Resort (Port Nativo PC)"},
        {L"sp2e01", L"gSP2E01_recomp.dll", L"WuhuCompiled — Selector 2-en-1"},
    };
    const auto& g = kSpecs[std::clamp(g_idx, 0, 2)];
    const fs::path runner = exe_dir / L"moderngekko-run.exe";
    const DWORD pid = GetCurrentProcessId();
    std::wstring args = L"--wait-pid " + std::to_wstring(pid) + L" --user-dir \"" +
                        user_dir.wstring() + L"\" --game \"" +
                        (root_dir / L"extracted" / g.folder).wstring() + L"\" --module \"" +
                        (exe_dir / g.dll).wstring() + L"\" --title \"" + g.title + L"\"";
    if (net_mode == 1)
      args += L" --netplay-host";
    else if (net_mode == 2)
      args += L" --netplay-join \"" + fs::path(ip).wstring() + L"\"";
    if (net_mode != 0)
    {
      args += L" --netplay-port " + std::to_wstring(port) + L" --nickname \"" +
              fs::path(nick).wstring() + L"\" --buffer auto";
    }
    if (SpawnNoConsoleAndExit(runner, args, root_dir, true))
    {
      RequestShutdown();
      Stop();
    }
  };

  if (acts & kActSwitchSports)
    launch_game_or_netplay(0, 0);
  else if (acts & kActSwitchResort)
    launch_game_or_netplay(1, 0);
  else if (acts & kActNetHost)
    launch_game_or_netplay(net_game, 1);
  else if (acts & kActNetJoin)
    launch_game_or_netplay(net_game, 2);
  else if (acts & kActOpenLauncher)
  {
    const fs::path top_launcher = root_dir / L"WuhuCompiled.exe";
    const fs::path local_launcher = exe_dir / L"ModernGekko.exe";
    const fs::path launcher = fs::is_regular_file(top_launcher) ? top_launcher : local_launcher;
    if (SpawnNoConsoleAndExit(launcher, L"", root_dir, false))
    {
      RequestShutdown();
      Stop();
    }
  }
  else if (acts & kActExitDesktop)
  {
    RequestShutdown();
    Stop();
  }
}

void PlatformWin32::ToggleInGameFpsOverlay()
{
  const bool next_show = !Config::Get(Config::GFX_SHOW_FPS);
  Config::SetBaseOrCurrent(Config::GFX_SHOW_FPS, next_show);
  Config::SetBaseOrCurrent(Config::GFX_SHOW_SPEED_COLORS, true);
  OSD::AddMessage(next_show ? "Contador FPS Interno: ACTIVADO [F3]"
                            : "Contador FPS Interno: OCULTO [F3]",
                  OSD::Duration::SHORT, next_show ? OSD::Color::GREEN : OSD::Color::CYAN);
}

void PlatformWin32::ToggleFullscreen()
{
  if (!m_fullscreen)
  {
    GetWindowRect(m_hwnd, &m_windowed_rect);
    m_windowed_style = GetWindowLong(m_hwnd, GWL_STYLE);

    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfo(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
      return;

    SetMenu(m_hwnd, nullptr);
    SetWindowLong(m_hwnd, GWL_STYLE, m_windowed_style & ~WS_OVERLAPPEDWINDOW);
    SetWindowPos(m_hwnd, HWND_TOP, monitor.rcMonitor.left, monitor.rcMonitor.top,
                 monitor.rcMonitor.right - monitor.rcMonitor.left,
                 monitor.rcMonitor.bottom - monitor.rcMonitor.top,
                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    m_fullscreen = true;
    m_window_fullscreen = true;
    Config::SetBaseOrCurrent(Config::MAIN_FULLSCREEN, true);
    return;
  }

  SetWindowLong(m_hwnd, GWL_STYLE, m_windowed_style);
  SetMenu(m_hwnd, m_menu_visible ? m_menu : nullptr);
  SetWindowPos(m_hwnd, nullptr, m_windowed_rect.left, m_windowed_rect.top,
               m_windowed_rect.right - m_windowed_rect.left,
               m_windowed_rect.bottom - m_windowed_rect.top,
               SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOZORDER);
  m_fullscreen = false;
  m_window_fullscreen = false;
  Config::SetBaseOrCurrent(Config::MAIN_FULLSCREEN, false);
}

bool PlatformWin32::Init()
{
  if (!RegisterRenderWindowClass() || !CreateRenderWindow() || !CreateMenus())
    return false;

  if (Config::Get(Config::MAIN_FULLSCREEN))
  {
    ToggleFullscreen();
    ProcessEvents();
  }

  if (Config::Get(Config::MAIN_DISABLE_SCREENSAVER))
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

  timeBeginPeriod(1);

  SyncOverlayFromCurrentState();
  OSD::AddMessage("Menú rápido en juego: pulsa [ESC] o [F2]", OSD::Duration::NORMAL,
                  OSD::Color::CYAN);

  UpdateWindowPosition();
  return true;
}

void PlatformWin32::SetTitle(const std::string& string)
{
  SetWindowTextW(m_hwnd, UTF8ToWString(string).c_str());
}

void PlatformWin32::MainLoop()
{
  while (IsRunning())
  {
    UpdateRunningFlag();
    Core::HostDispatchJobs(Core::System::GetInstance());
    ProcessEvents();
    ProcessOverlayActions();
    UpdateWindowPosition();

    // TODO: Is this sleep appropriate?
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

WindowSystemInfo PlatformWin32::GetWindowSystemInfo() const
{
  WindowSystemInfo wsi;
  wsi.type = WindowSystemType::Windows;
  wsi.render_window = reinterpret_cast<void*>(m_hwnd);
  wsi.render_surface = reinterpret_cast<void*>(m_hwnd);
  return wsi;
}

void PlatformWin32::UpdateWindowPosition()
{
  if (m_window_fullscreen)
    return;

  RECT rc = {};
  if (!GetWindowRect(m_hwnd, &rc))
    return;

  m_window_x = rc.left;
  m_window_y = rc.top;
  m_window_width = rc.right - rc.left;
  m_window_height = rc.bottom - rc.top;
}

void PlatformWin32::ProcessEvents()
{
  MSG msg;
  while (PeekMessage(&msg, m_hwnd, 0, 0, PM_REMOVE))
  {
    TranslateMessage(&msg);
    DispatchMessage(&msg);
  }
}

LRESULT PlatformWin32::WndProc(const HWND hwnd, const UINT msg, const WPARAM wParam,
                               const LPARAM lParam)
{
  PlatformWin32* platform = reinterpret_cast<PlatformWin32*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  switch (msg)
  {
  case WM_NCCREATE:
  {
    platform = static_cast<PlatformWin32*>(reinterpret_cast<CREATESTRUCT*>(lParam)->lpCreateParams);
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(platform));
    return DefWindowProc(hwnd, msg, wParam, lParam);
  }

  case WM_CREATE:
  {
    if (hwnd)
    {
      // Apply Windows 11 Immersive Dark Mode and WuhuCompiled dark navy caption color
      const BOOL dark_mode = TRUE;
      DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_mode,
                            sizeof(dark_mode));
      const COLORREF caption_color = RGB(11, 15, 24);
      DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &caption_color,
                            sizeof(caption_color));
      constexpr DWM_WINDOW_CORNER_PREFERENCE corner_preference = DWMWCP_DONOTROUND;
      DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner_preference,
                            sizeof(corner_preference));
    }
  }
  break;

  case WM_SIZE:
  {
    g_wuhu_window_minimized.store(wParam == SIZE_MINIMIZED, std::memory_order_relaxed);
    if (g_presenter && wParam != SIZE_MINIMIZED)
      g_presenter->ResizeSurface();
  }
  break;

  case WM_SETCURSOR:
    if (platform && platform->m_overlay_open && LOWORD(lParam) == HTCLIENT)
    {
      SetCursor(LoadCursor(nullptr, IDC_ARROW));
      return TRUE;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);

  case WM_MOUSEMOVE:
    if (platform && platform->m_overlay_open && g_presenter)
    {
      g_presenter->SetMousePos(static_cast<float>(static_cast<short>(LOWORD(lParam))),
                               static_cast<float>(static_cast<short>(HIWORD(lParam))));
      return 0;
    }
    break;

  case WM_LBUTTONDOWN:
  case WM_LBUTTONUP:
  case WM_RBUTTONDOWN:
  case WM_RBUTTONUP:
    if (platform && platform->m_overlay_open && g_presenter)
    {
      g_presenter->SetMousePos(static_cast<float>(static_cast<short>(LOWORD(lParam))),
                               static_cast<float>(static_cast<short>(HIWORD(lParam))));
      if (msg == WM_LBUTTONDOWN) platform->m_overlay_mouse_mask |= 1u;
      if (msg == WM_LBUTTONUP) platform->m_overlay_mouse_mask &= ~1u;
      if (msg == WM_RBUTTONDOWN) platform->m_overlay_mouse_mask |= 2u;
      if (msg == WM_RBUTTONUP) platform->m_overlay_mouse_mask &= ~2u;
      g_presenter->SetMousePress(platform->m_overlay_mouse_mask);
      return 0;
    }
    break;

  case WM_MOUSEWHEEL:
    if (platform && platform->m_overlay_open)
    {
      WuhuOverlayInputMouseWheel(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f);
      return 0;
    }
    break;

  case WM_CHAR:
    if (platform && platform->m_overlay_open)
    {
      WuhuOverlayInputChar(static_cast<unsigned int>(wParam));
      return 0;
    }
    break;

  case WM_KEYDOWN:
    // Bit 30 of lParam is the previous key state: ignore auto-repeat, or holding
    // F1 down would write a state every few milliseconds.
    if ((wParam == VK_ESCAPE || wParam == VK_F2) &&
        (static_cast<ULONG_PTR>(lParam) & (1u << 30)) == 0)
    {
      platform->m_overlay_open = !platform->m_overlay_open;
      if (platform->m_overlay_open)
      {
        platform->SyncOverlayFromCurrentState();
      }
      else
      {
        platform->m_overlay_mouse_mask = 0;
        if (g_presenter)
          g_presenter->SetMousePress(0);
      }
      WuhuOverlaySetOpen(platform->m_overlay_open);
      return 0;
    }
    if (platform && platform->m_overlay_open)
    {
      int nav = -1;
      if (wParam == VK_TAB) nav = 0;
      else if (wParam == VK_LEFT) nav = 1;
      else if (wParam == VK_RIGHT) nav = 2;
      else if (wParam == VK_UP) nav = 3;
      else if (wParam == VK_DOWN) nav = 4;
      else if (wParam == VK_BACK) nav = 5;
      else if (wParam == VK_DELETE) nav = 6;
      else if (wParam == VK_RETURN) nav = 7;
      else if (wParam == VK_HOME) nav = 8;
      else if (wParam == VK_END) nav = 9;
      if (nav >= 0)
      {
        WuhuOverlayInputKey(nav, true);
        return 0;
      }
    }
    if (wParam == VK_F1 && (static_cast<ULONG_PTR>(lParam) & (1u << 30)) == 0)
    {
      platform->SaveStateToStatesDirectory();
      return 0;
    }
    else if (wParam == VK_F3 && (static_cast<ULONG_PTR>(lParam) & (1u << 30)) == 0)
    {
      platform->ToggleInGameFpsOverlay();
      return 0;
    }
    else if (wParam == VK_F9)
    {
      Config::SetCurrent(Config::MAIN_EMULATION_SPEED, FAST_FORWARD_SPEED);
      return 0;
    }
    else if (wParam == VK_F11 && (static_cast<ULONG_PTR>(lParam) & (1u << 30)) == 0)
    {
      platform->ToggleFullscreen();
      return 0;
    }
    break;

  case WM_KEYUP:
    if (platform && platform->m_overlay_open)
    {
      int nav = -1;
      if (wParam == VK_TAB) nav = 0;
      else if (wParam == VK_LEFT) nav = 1;
      else if (wParam == VK_RIGHT) nav = 2;
      else if (wParam == VK_UP) nav = 3;
      else if (wParam == VK_DOWN) nav = 4;
      else if (wParam == VK_BACK) nav = 5;
      else if (wParam == VK_DELETE) nav = 6;
      else if (wParam == VK_RETURN) nav = 7;
      else if (wParam == VK_HOME) nav = 8;
      else if (wParam == VK_END) nav = 9;
      if (nav >= 0)
      {
        WuhuOverlayInputKey(nav, false);
        return 0;
      }
    }
    if (wParam == VK_F9)
    {
      Config::SetCurrent(Config::MAIN_EMULATION_SPEED,
                         Config::GetBase(Config::MAIN_EMULATION_SPEED));
      return 0;
    }
    break;

  case WM_KILLFOCUS:
    Config::SetCurrent(Config::MAIN_EMULATION_SPEED,
                       Config::GetBase(Config::MAIN_EMULATION_SPEED));
    break;

  case WM_SYSKEYDOWN:
    if (wParam == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000) != 0)
    {
      platform->ToggleFullscreen();
      return 0;
    }
    if (wParam == VK_F10 && platform && !platform->m_fullscreen)
    {
      platform->m_menu_visible = !platform->m_menu_visible;
      SetMenu(hwnd, platform->m_menu_visible ? platform->m_menu : nullptr);
      return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);

  case WM_INITMENUPOPUP:
    if (platform)
      platform->RefreshMenu(reinterpret_cast<HMENU>(wParam));
    break;

  case WM_COMMAND:
  {
    if (!platform)
      break;
    const UINT command = LOWORD(wParam);
    auto& system = Core::System::GetInstance();
    if (command == ID_SAVE_STATE)
    {
      platform->SaveStateToStatesDirectory();
    }
    else if (command == ID_PAUSE)
    {
      const bool paused = Core::GetState(system) == Core::State::Paused;
      Core::SetState(system, paused ? Core::State::Running : Core::State::Paused);
    }
    else if (command == ID_MUTE)
    {
      AudioCommon::ToggleMuteVolume(system);
      platform->SyncOverlayFromCurrentState();
    }
    else if (command == ID_FULLSCREEN)
    {
      platform->ToggleFullscreen();
    }
    else if (command == ID_SHOW_FPS)
    {
      platform->ToggleInGameFpsOverlay();
    }
    else if (command >= ID_LOAD_STATE_FIRST && command <= ID_LOAD_STATE_LAST)
    {
      const std::size_t index = command - ID_LOAD_STATE_FIRST;
      if (index < platform->m_load_state_paths.size())
        State::LoadAs(system, platform->m_load_state_paths[index]);
    }
    break;
  }

  case WM_CLOSE:
    platform->RequestShutdown();
    platform->Stop();
    break;

  default:
    return DefWindowProc(hwnd, msg, wParam, lParam);
  }

  return 0;
}
}  // namespace

std::unique_ptr<Platform> Platform::CreateWin32Platform()
{
  return std::make_unique<PlatformWin32>();
}
