// The Chimera adapter around Dolphin: boot a machine into a paused state,
// advance it exactly one VI field at a time, and hand out the machine's
// memory. Compiled for both flavors; the native reference drives it via
// run-native.cpp, the guest via the waterbox ABI shim (M1).
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstdint>
#include <memory>
#include <cstdlib>
#include <initializer_list>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <thread>
#include <array>
#include <map>

#include "Common/FileUtil.h"
#include "Common/Config/Config.h"
#include "Common/Config/Layer.h"
#include "Common/MsgHandler.h"
#include "Common/Logging/LogManager.h"
#include "Common/WindowSystemInfo.h"
#include "Core/Boot/Boot.h"
#include "Core/BootManager.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/DSP.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "DiscIO/Volume.h"
#include "DiscIO/VolumeDisc.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "AudioCommon/AudioCommon.h"
#include "AudioCommon/Mixer.h"
#include "AudioCommon/SoundStream.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "InputCommon/ControllerEmu/ControlGroup/Attachments.h"
#include "InputCommon/ControllerEmu/ControlGroup/ControlGroup.h"
#include "InputCommon/ControllerEmu/Setting/NumericSetting.h"
#include "InputCommon/InputConfig.h"
#include "InputCommon/GCPadStatus.h"
#include "Core/Config/GraphicsSettings.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/Widescreen.h"
#include "VideoCommon/TextureConfig.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "UICommon/UICommon.h"
#include "Common/NandPaths.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/Uids.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/WiiUtils.h"
#include "DiscIO/VolumeWad.h"
#include "zip-reader.h"

#include "dolphin-driver.h"

/* A text a person reads is a key of languages/en.json, each of its
 * arguments after a TEXT_ARG (chimera docs/translations.md). TEXT_ARG is a
 * string of its own so the byte after it is never read as more of its hex. */
#define TEXT_ARG "\x1f"

static std::string s_error;

// ---- the input wire -------------------------------------------------------
// Wire order (waterbox.config to declare the same): buttons
// 0 A, 1 B, 2 X, 3 Y, 4 Z, 5 Start, 6 Up, 7 Down, 8 Left, 9 Right, 10 L, 11 R;
// axes 0 MainX, 1 MainY, 2 CX, 3 CY, 4 TriggerL, 5 TriggerR (0..255, 128 center).
struct PadWire
{
  uint16_t buttons = 0;
  uint8_t axis[6] = {0x80, 0x80, 0x80, 0x80, 0, 0};
  // A Triforce cabinet's Test, Service and Coin switches, per player: dolphin's
  // baseboard reads them from GCPadStatus::switches (chimera#148)
  uint8_t switches = 0;
};
static PadWire s_pad[4];

// ---- the discs (chimera#286) ------------------------------------------------
//
// Every disc the project put in its Game slot, in the slot's order, which is
// the order the selector steps through - the controls the other cores with
// discs have (DuckStation's machine-console.inc is the model). All of it is
// the machine's: which disc is in, which one the selector is on, whether the
// lid is up. It lives in the driver's memory, so a state carries it and a
// movie that changes discs replays the change.
static constexpr int kMaxDiscs = 8;
static char s_discs[kMaxDiscs][512];
static int s_disc_count;
static int s_disc_inserted;   // -1 while the lid is up
static int s_disc_was_inserted;
static int s_disc_selected;
static bool s_lid_up;
static uint8_t s_console[3], s_console_was[3];
static bool s_input_read;
// What a lag frame is (chimera#292). By default a frame in which the game made
// no new picture: no copy of the drawn frame to the XFB, the buffer the screen
// shows, which Dolphin announces as after_frame_event. The other choice, the
// first controller not read, almost never happens on a GameCube: the serial
// chip reads the pads by itself every field once a game has turned it on.
static bool s_lag_by_picture = true;
static std::atomic<bool> s_picture_new;
static Common::EventHook s_picture_hook;
static bool s_memcard_a = true;
static bool s_memcard_b = false;

// ---- live memory card swap (chimera#886) -----------------------------------
static constexpr int kMaxMemcards = 8;
struct MemcardPoolEntry
{
  std::string name;
  std::vector<uint8_t> data;
};
static MemcardPoolEntry s_card_pool[kMaxMemcards];
static int s_card_pool_count = 0;
static int s_card_init_idx[2] = {-1, -1};
static int s_card_selected[2] = {0, 0};
static int s_card_inserted[2] = {-1, -1};
static bool s_card_ejected[2] = {false, false};
static int s_card_loading_idx[2] = {-1, -1};
static uint32_t s_card_activity[2] = {0, 0};
static uint32_t s_card_activity_prev[2] = {0, 0};
static int s_card_activity_now[2] = {0, 0};
static uint8_t s_mc_console[6], s_mc_console_was[6];
static bool s_memcard_probe = false;
static int s_memcard_probe_frame = 0;
// The Wii's "Screen: Widescreen" system setting, which a Wii game reads from
// its SYSCONF to choose 16:9 or 4:3 (chimera#147). Part of the machine: the
// game draws differently, so a movie records it. A GameCube has no such
// setting and ignores it.
static bool s_widescreen = false;
// which console the project declares ("gamecube"/"wii"); empty = don't check
static char s_machine[16];
// A Triforce cabinet (chimera#148): the machine is a GameCube with Sega's
// baseboard on serial device 0 and the media board on EXI serial port 1, and
// its two players' panels are read by the baseboard's I/O adapters through
// Pad::GetStatus (patch 0022) - so both pads are fed whatever the port
// settings say, and the other serial devices are left unplugged.
static bool Triforce()
{
  return strcmp(s_machine, "triforce") == 0;
}
static PowerPC::CPUCore s_cpu_core = PowerPC::CPUCore::JIT64;
static bool s_renderer_opengl;
// The backend Init actually chose, not the setting: the bridge can be live
// while a project asked for the software renderer, and the GL hooks below must
// not run then (g_gfx is an SWGfx and the OGL helper casts it unchecked).
static bool s_gl_backend;
// The Renderer setting's "vulkan-hw", and whether Init chose Dolphin's Vulkan
// backend for it (chimera issue 248). Never both this and s_gl_backend.
static bool s_renderer_vulkan;
static bool s_vk_backend;
// either of the two: the picture is drawn on a graphics card
static bool OnACard()
{
  return s_gl_backend || s_vk_backend;
}
static bool s_port_present[4] = {true, false, false, false};

// ---- the Wii's controllers (chimera#285) -------------------------------------
//
// What each port holds. A GameCube has its own controller or nothing; a Wii
// has that, or a Wii Remote alone, with a Nunchuk, or with a Classic
// Controller. A port is one player's controller, so it is one setting and one
// wire whatever is plugged in: on a Wii the wire is the GameCube controller's
// twelve buttons and six axes, then what only the Wii's controllers have, and
// a name means the same on each (A is the Wii Remote's A, the Classic's a or
// the GameCube's A, the main stick is the Nunchuk's or the Classic's left).
// The values reach Dolphin's emulated Wii Remote and its extension through
// their input override, the way Dolphin's own TAS input reaches them, read
// whenever the emulated controller is updated.
enum class PortDevice : uint8_t
{
  None,
  GameCube,
  WiiRemote,
  WiiRemoteNunchuk,
  Classic,
};
static PortDevice s_port_device[4] = {PortDevice::GameCube, PortDevice::None, PortDevice::None,
                                      PortDevice::None};
// A Wii Remote held sideways (chimera#820): Dolphin's own "Sideways Wii
// Remote" option for that port's Wii Remote. Games such as Mega Man 9 are
// played that way, and read the d-pad turned a quarter: with the option, Up
// is the direction the player sees as up (the Wii Remote's own Right), as in
// Dolphin, and the tilt turns with it. The port's columns are a Wii Remote's.
static bool s_sideways[4];
static bool IsWiiDevice(PortDevice d)
{
  return d == PortDevice::WiiRemote || d == PortDevice::WiiRemoteNunchuk || d == PortDevice::Classic;
}
enum WiiButton
{
  WB_A, WB_B, WB_X, WB_Y, WB_Z, WB_START, WB_UP, WB_DOWN, WB_LEFT, WB_RIGHT, WB_L, WB_R,
  WB_1, WB_2, WB_PLUS, WB_MINUS, WB_HOME, WB_SHAKE, WB_C, WB_ZL, WB_ZR,
  WB_COUNT
};
enum WiiAxis
{
  WA_MAIN_X, WA_MAIN_Y, WA_C_X, WA_C_Y, WA_TRIGGER_L, WA_TRIGGER_R,
  WA_POINT_X, WA_POINT_Y, WA_TILT_X, WA_TILT_Y,
  WA_COUNT
};
struct WiiWire
{
  uint8_t button[WB_COUNT];
  int32_t axis[WA_COUNT];  // as the package declares them
};
static WiiWire s_wii[4];
// defined with the adapter's C surface, further down
extern "C" {
static void SetUpWiiControllers();
}
// The emulation options a project may pin (chimera#149), as the project gave
// them; kUnset = nothing pinned, dolphin's own value stands. Dolphin's own
// value is not one number: dolphin keeps a list of settings per game
// (Data/Sys/GameSettings, in the package), and a game on it runs with the
// list's value. Chimera hands over every declared option, the ones left at
// their defaults too, so "not given" cannot be told from "left alone" - and a
// default that was pinned overrode the list: Mega Man 9 asks for a more
// careful texture cache there, got the package's 'fast' instead, and drew
// its name box late (chimera#820). So what a person did not choose pins
// nothing: the choice 'default' of an option that has one, and MMU left off
// (the owner, 2026-12-14). Every other declared default is dolphin's own
// default for a game its list does not name.
static constexpr int kUnset = -1000;
struct Options
{
  int mmu = kUnset;
  int widescreen_hack = kUnset;
  int internal_resolution = kUnset;
  int msaa = kUnset;
  int ssaa = kUnset;
  int anisotropy = kUnset;
  int texture_filtering = kUnset;
  int texture_cache = kUnset;
  int gpu_texture_decoding = kUnset;
};
static Options s_opt;
extern "C" int chimera_dolphin_gpu_bridge_present(void) __attribute__((weak));
// the guest end of the Vulkan bridge (vk-shim.cpp); the native reference has none
extern "C" int chimera_dolphin_vulkan_bridge_present(void) __attribute__((weak));
extern "C" uint64_t chimera_dolphin_vulkan_context(void) __attribute__((weak));
extern "C" void chimera_dolphin_vulkan_quiet(void) __attribute__((weak));
extern "C" void chimera_dolphin_vulkan_old_device_gone(void) __attribute__((weak));

static constexpr uint16_t kWireBit[12] = {
    PAD_BUTTON_A,    PAD_BUTTON_B,    PAD_BUTTON_X,    PAD_BUTTON_Y,
    PAD_TRIGGER_Z,   PAD_BUTTON_START, PAD_BUTTON_UP,  PAD_BUTTON_DOWN,
    PAD_BUTTON_LEFT, PAD_BUTTON_RIGHT, PAD_TRIGGER_L,  PAD_TRIGGER_R,
};

// ---- video out ------------------------------------------------------------
// The field hook converts the scanned-out XFB (YUYV in guest RAM) to BGRA.
// It fires AFTER the VI's progressive reassembly (ForceProgressive, dolphin's
// default): an interlaced game's two fields hand out the same full-height
// frame, so the picture holds still instead of bobbing a line at field rate.
static uint32_t s_video[720 * 576];
// Above 1x internal resolution on the GPU, the picture is the crisp XFB the
// presenter fetched (patch 0023), read back here - up to 4x the machine's.
static std::vector<uint32_t> s_video_hi;
static bool s_video_is_hi;
static bool CrispPicture()
{
  return OnACard() && s_opt.internal_resolution != kUnset && s_opt.internal_resolution > 1;
}
static int s_video_w = 640, s_video_h = 480;

// ---- save data ------------------------------------------------------------
// The memory cards report in through patch 0015's hook; the frontend reads
// them out through the savedata exports and mounts prior saves back at
// "savedata/<name>", which is exactly the path the machine opens.
struct MemcardReg
{
  std::string name;
  uint8_t* data = nullptr;
  uint32_t size = 0;
};
static MemcardReg s_memcard[2];

// A Wii keeps its saves in NAND, not on a card: every file under a title's
// data directory is exported too, named "nand/<NAND path>" (chimera#147).
// Taken as a snapshot by the count, as the export contract asks.
void Chimera_ListNandSaves(std::vector<std::pair<std::string, const std::vector<u8>*>>& out);
struct NandSave
{
  std::string name;
  const std::vector<u8>* data;
};
static std::vector<NandSave> s_nand_saves;

extern "C" void Chimera_RegisterMemcard(int slot, const char* filename, uint8_t* data,
                                        uint32_t size)
{
  if (slot < 0 || slot > 1)
    return;
  if (!filename)
  {
    s_memcard[slot] = {};
    return;
  }
  const char* base = strrchr(filename, '/');
  s_memcard[slot].name = base ? base + 1 : filename;
  s_memcard[slot].data = data;
  s_memcard[slot].size = size;
}

extern "C" int Chimera_LoadMemcard(int slot, uint8_t* dst, uint32_t* out_size)
{
  if (slot < 0 || slot > 1 || !out_size)
    return 0;
  const int idx = s_card_loading_idx[slot];
  if (idx < 0 || idx >= s_card_pool_count || s_card_pool[idx].data.empty())
    return 0;
  const uint32_t sz = static_cast<uint32_t>(s_card_pool[idx].data.size());
  *out_size = sz;
  if (dst)
    memcpy(dst, s_card_pool[idx].data.data(), sz);
  return 1;
}

extern "C" void Chimera_MemcardActivity(int slot)
{
  if (slot == 0 || slot == 1)
    s_card_activity[slot]++;
}

// ---- audio out ------------------------------------------------------------
static int16_t s_audio[16384 * 2];
static int s_audio_frames;
static uint64_t s_audio_acc;

static uint32_t YuyvToBgra(int y, int u, int v)
{
  const int c = y - 16, d = u - 128, e = v - 128;
  auto clamp = [](int x) { return x < 0 ? 0 : (x > 255 ? 255 : x); };
  const int r = clamp((298 * c + 409 * e + 128) >> 8);
  const int g = clamp((298 * c - 100 * d - 208 * e + 128) >> 8);
  const int b = clamp((298 * c + 516 * d + 128) >> 8);
  return 0xFF000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

extern "C" uint64_t Chimera_SettingsSerialSeconds()
{
  // the same fixed machine epoch the RTC starts at: deterministic, and a
  // plausible moment for the console to have been set up
  return 946684800ull;
}

extern "C" bool Chimera_GetPadStatus(int chan, GCPadStatus* status)
{
  if (chan < 0 || chan >= 4)
    return false;
  if (Triforce() ? chan >= 2 : !s_port_present[chan])
    return false;
  const PadWire& w = s_pad[chan];
  status->button = w.buttons;
  status->stickX = w.axis[0];
  status->stickY = w.axis[1];
  status->substickX = w.axis[2];
  status->substickY = w.axis[3];
  status->triggerLeft = uint8_t(w.buttons & PAD_TRIGGER_L ? 255 : w.axis[4]);
  status->triggerRight = uint8_t(w.buttons & PAD_TRIGGER_R ? 255 : w.axis[5]);
  status->switches = w.switches;
  status->isConnected = true;
  if (chan == 0)
    s_input_read = true;
  return true;
}

// The widescreen hack (chimera#149). dolphin widens the projection by the
// picture's aspect over the aspect it is DRAWN at, and works that out when it
// presents to a window - which this core never does, so the hack did nothing.
// Here the screen is a 16:9 one, stated rather than measured from a window:
// dolphin's own arithmetic, on a constant, from the VI's aspect (machine
// state) - the same view on every host. The picture stays the machine's 640
// pixels wide, squeezed; Config > Display at 16:9 shows it as it was meant.
static void WidenTheView()
{
  float source = Core::System::GetInstance().GetVideoInterface().GetAspectRatio();
  if (g_widescreen && g_widescreen->IsGameWidescreen())
    source *= (16.0f / 9.0f) / (4.0f / 3.0f);
  const float adjust = source / (16.0f / 9.0f);
  const float w = adjust > 1 ? 1.0f : adjust;
  const float h = adjust > 1 ? 1.0f / adjust : 1.0f;
  g_Config.fAspectRatioHackW = g_ActiveConfig.fAspectRatioHackW = w;
  g_Config.fAspectRatioHackH = g_ActiveConfig.fAspectRatioHackH = h;
}

extern "C" void Chimera_OutputField(int /*field*/, uint32_t xfb_addr, uint32_t fb_width,
                                    uint32_t fb_stride, uint32_t fb_height)
{
  static int logged;
  if (logged < 3 && getenv("CHIMERA_TRACE_FIELD"))
  {
    fprintf(stderr, "[field] xfb %08x w %u stride %u h %u\n", xfb_addr, fb_width, fb_stride,
            fb_height);
    logged++;
  }
  if (OnACard() && s_opt.widescreen_hack == 1)
    WidenTheView();
  if (!xfb_addr || !fb_width || !fb_height)
    return;
  auto& memory = Core::System::GetInstance().GetMemory();
  const uint32_t w = fb_width > 720 ? 720 : fb_width;
  const uint32_t h = fb_height > 576 ? 576 : fb_height;
  const uint8_t* src = memory.GetPointerForRange(xfb_addr, fb_stride * h);
  if (!src)
    return;
  for (uint32_t line = 0; line < h; line++)
  {
    const uint8_t* p = src + line * fb_stride;
    uint32_t* out = s_video + line * w;
    for (uint32_t x = 0; x + 1 < w; x += 2)
    {
      const int y0 = p[0], u = p[1], y1 = p[2], v = p[3];
      out[x] = YuyvToBgra(y0, u, v);
      out[x + 1] = YuyvToBgra(y1, u, v);
      p += 4;
    }
  }
  s_video_w = int(w);
  s_video_h = int(h);
  s_video_is_hi = false;
}

// patch 0023: the XFB the presenter just fetched, at internal resolution. It
// runs after Chimera_OutputField for the same field (single core: the swap is
// synchronous), so when it is used it replaces that field's RAM decode.
void Chimera_PresentedXFB(AbstractTexture* texture, const MathUtil::Rectangle<int>& rect)
{
  if (!CrispPicture() || !texture || rect.GetWidth() <= 0 || rect.GetHeight() <= 0 ||
      texture->GetFormat() != AbstractTextureFormat::RGBA8)
    return;
  const int w = std::min(rect.GetWidth(), 720 * 4), h = std::min(rect.GetHeight(), 576 * 4);
  // made per field, not kept: a state load moves the GL context (#43), and a
  // kept one would hold names from the old one
  std::unique_ptr<AbstractStagingTexture> readback = g_gfx->CreateStagingTexture(
      StagingTextureType::Readback, TextureConfig(u32(w), u32(h), 1, 1, 1,
                                                  AbstractTextureFormat::RGBA8, 0,
                                                  AbstractTextureType::Texture_2DArray));
  if (!readback)
    return;
  const MathUtil::Rectangle<int> src{rect.left, rect.top, rect.left + w, rect.top + h};
  readback->CopyFromTexture(texture, src, 0, 0, readback->GetRect());
  readback->Flush();
  if (!readback->Map())
    return;
  s_video_hi.resize(size_t(w) * h);
  readback->ReadTexels(readback->GetRect(), s_video_hi.data(), u32(w) * 4);
  readback->Unmap();
  // RGBA in memory, the frontend takes BGRA
  for (uint32_t& px : s_video_hi)
    px = (px & 0xFF00FF00u) | ((px & 0xFFu) << 16) | ((px >> 16) & 0xFFu) | 0xFF000000u;
  s_video_w = w;
  s_video_h = h;
  s_video_is_hi = true;
}

// Every alert is answered "yes" and logged; a machine has nobody to ask.
static bool AlertHandler(const char* caption, const char* text, bool /*yes_no*/,
                         Common::MsgType /*style*/)
{
  fprintf(stderr, "[alert] %s: %s\n", caption, text);
  return true;
}

// The forced machine configuration rides in a layer ABOVE every file-backed
// layer, so nothing a config reload does can undo it. Same mechanism movies
// and netplay use for their own pins.
class ChimeraConfigLayer final : public Config::ConfigLayerLoader
{
public:
  ChimeraConfigLayer() : ConfigLayerLoader(Config::LayerType::CurrentRun) {}
  void Load(Config::Layer* layer) override
  {
    layer->Set(Config::MAIN_CPU_CORE, s_cpu_core);
    layer->Set(Config::MAIN_CPU_THREAD, false);
    // nothing may fault on purpose: no fastmem, no arena mirrors, in either
    // flavor (build option ENABLE_FAULT_OPTIMIZATIONS=OFF removes the
    // handler; these remove the askers)
    layer->Set(Config::MAIN_FASTMEM, false);
    layer->Set(Config::MAIN_FASTMEM_ARENA, false);
    const bool gl = s_renderer_opengl && chimera_dolphin_gpu_bridge_present &&
                    chimera_dolphin_gpu_bridge_present();
    s_gl_backend = gl;
    const bool vk = s_renderer_vulkan && chimera_dolphin_vulkan_bridge_present &&
                    chimera_dolphin_vulkan_bridge_present();
    s_vk_backend = vk;
    // patch 0021 presents the XFB decoded from the machine's memory; above 1x
    // the crisp copy in VRAM is the picture wanted (chimera#149)
    g_Config.bChimeraXfbFromRamOnly = !CrispPicture();
    layer->Set(Config::MAIN_GFX_BACKEND,
               std::string(gl ? "OGL" : vk ? "Vulkan" : "Software Renderer"));
    if (gl || vk)
    {
      // the machine's video memory stays machine state: EFB and XFB copies
      // land in RAM (GPU readbacks), which is what the gate hashes and what
      // games that read their own picture depend on
      layer->Set(Config::GFX_HACK_SKIP_EFB_COPY_TO_RAM, false);
      layer->Set(Config::GFX_HACK_SKIP_XFB_COPY_TO_RAM, false);
      // one real context: no worker-thread compilers, no disk shader cache
      layer->Set(Config::GFX_SHADER_COMPILATION_MODE, ShaderCompilationMode::Synchronous);
      layer->Set(Config::GFX_SHADER_CACHE, false);
      // (Vulkan) commands are submitted where they are recorded, not on a thread of their own
      layer->Set(Config::GFX_BACKEND_MULTITHREADING, false);
    }
    // MMU on is a choice; MMU off is not: dolphin's list turns it on for the
    // games that need it (32 of them at this pin), and off must not undo that
    if (s_opt.mmu == 1)
      layer->Set(Config::MAIN_MMU, true);
    if (s_opt.widescreen_hack != kUnset)
      layer->Set(Config::GFX_WIDESCREEN_HACK, s_opt.widescreen_hack != 0);
    if (s_opt.internal_resolution != kUnset)
      layer->Set(Config::GFX_EFB_SCALE, s_opt.internal_resolution);
    if (s_opt.msaa != kUnset)
      layer->Set(Config::GFX_MSAA, u32(s_opt.msaa));
    if (s_opt.ssaa != kUnset)
      layer->Set(Config::GFX_SSAA, s_opt.ssaa != 0);
    if (s_opt.anisotropy != kUnset)
      layer->Set(Config::GFX_ENHANCE_MAX_ANISOTROPY, AnisotropicFilteringMode(s_opt.anisotropy));
    if (s_opt.texture_filtering != kUnset)
      layer->Set(Config::GFX_ENHANCE_FORCE_TEXTURE_FILTERING, TextureFilteringMode(s_opt.texture_filtering));
    if (s_opt.texture_cache != kUnset)
      layer->Set(Config::GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES, s_opt.texture_cache);
    if (s_opt.gpu_texture_decoding != kUnset)
      layer->Set(Config::GFX_ENABLE_GPU_TEXTURE_DECODING, s_opt.gpu_texture_decoding != 0);
    // The sound processor is left to dolphin: emulated at high level, as
    // dolphin does by default, except for the games its list turns that off
    // for (DSPHLE = False, with EnableJIT = True for speed: 76 Neo Geo games
    // of the Wii's Virtual Console and the Game Boy Interface program at this
    // pin). Those run the sound processor's own code at low level, on the
    // free replacement of its ROM that dolphin ships (Data/Sys/GC, in the
    // package). Forcing high level here overrode the list for every game.
    // What is pinned is only what the run needs to be the same every time:
    // the low-level sound processor on the CPU thread (dolphin's default;
    // no entry of the list sets it).
    layer->Set(Config::MAIN_DSP_THREAD, false);
    layer->Set(Config::MAIN_AUDIO_BACKEND, std::string(BACKEND_NULLSOUND));
    layer->Set(Config::MAIN_EMULATION_SPEED, 0.0f);
    layer->Set(Config::MAIN_WIIMOTE_CONTINUOUS_SCANNING, false);
    // a port with a Wii controller has an emulated Wii Remote in its slot,
    // driven by the movie (SetUpWiiControllers); the others have none, and
    // the balance board slot is empty
    for (int i = 0; i < 4; i++)
      layer->Set(Config::GetInfoForWiimoteSource(i),
                 IsWiiDevice(s_port_device[i]) ? WiimoteSource::Emulated : WiimoteSource::None);
    layer->Set(Config::GetInfoForWiimoteSource(4), WiimoteSource::None);
    // what is plugged into each controller port is part of the machine
    for (int ch = 0; ch < 4; ch++)
    {
      layer->Set(Config::GetInfoForSIDevice(ch),
                 Triforce() ? (ch == 0 ? SerialInterface::SIDEVICE_AM_BASEBOARD :
                                         SerialInterface::SIDEVICE_NONE) :
                 s_port_present[ch] ? SerialInterface::SIDEVICE_GC_CONTROLLER :
                                      SerialInterface::SIDEVICE_NONE);
    }
    // what BootManager attaches for a Triforce image when nothing overrides it -
    // and this layer overrides the serial devices, so it has to say so itself
    if (Triforce())
      layer->Set(Config::MAIN_SERIAL_PORT_1, ExpansionInterface::EXIDeviceType::Baseboard);
    // the machine's clock belongs to the machine: a fixed epoch, never the host
    layer->Set(Config::MAIN_CUSTOM_RTC_ENABLE, true);
    layer->Set(Config::MAIN_CUSTOM_RTC_VALUE, u32(946684800));
    // BootManager writes the SYSCONF settings into the NAND's SYSCONF file
    // before the game starts, so the game reads this as the console's own
    layer->Set(Config::SYSCONF_WIDESCREEN, s_widescreen);
    // the cards live at a fixed relative path: the frontend mounts prior
    // saves there, the export names match, and no host user dir leaks in
    layer->Set(Config::MAIN_MEMCARD_A_PATH, std::string("savedata/MemoryCardA.raw"));
    layer->Set(Config::MAIN_MEMCARD_B_PATH, std::string("savedata/MemoryCardB.raw"));
    // raw cards, not GCI folders: one buffer is one save-data file
    layer->Set(Config::MAIN_SLOT_A, s_memcard_a ? ExpansionInterface::EXIDeviceType::MemoryCard :
                                                  ExpansionInterface::EXIDeviceType::None);
    layer->Set(Config::MAIN_SLOT_B, s_memcard_b ? ExpansionInterface::EXIDeviceType::MemoryCard :
                                                  ExpansionInterface::EXIDeviceType::None);
    layer->Set(Common::Log::LOGGER_VERBOSITY, Common::Log::LogLevel::LINFO);
  }
  void Save(Config::Layer*) override {}
};

static Core::System& Sys()
{
  return Core::System::GetInstance();
}

static bool WaitForState(Core::State want);

// The machine is up by the time a load error is known, and a refusal that
// leaves it running is not a refusal: the emu threads outlive main, and the
// first static destructor to notice - the async shader compiler, which asserts
// on live workers - hangs the process instead of returning the load error. Put
// the machine away first. Returns Init's failure value.
static int RefuseRunningMachine()
{
  Core::Stop(Sys());
  WaitForState(Core::State::Uninitialized);
  Core::Shutdown(Sys());
  UICommon::ShutdownControllers();
  UICommon::Shutdown();
  return 0;
}

// ---- a Wii's saves, taken back in (chimera#147) ------------------------------
// A Wii keeps a game's saves in NAND under /title/<id>/data, and Export Save
// Data hands them out as nand/<NAND path>. A Wii project's Save data slot takes
// that .zip back: its files go into the booted game's data directory once the
// boot has made it (ES_DIVerify creates it and gives it to the game's uid and
// gid), before the game runs a single instruction and before the machine is
// sealed - so the saves are baseline, and a savestate carries only what the
// game writes afterwards. Each file is the game's own: created as its uid and
// gid, with the modes the data directory has. Anything that is not this
// game's save is refused rather than ignored - a project that carries someone's
// progress and silently starts from nothing is worse than one that will not
// load (chimera docs/save-data.md).
static std::string s_wii_savedata_zip;

static bool SeedWiiSaves()
{
  if (s_wii_savedata_zip.empty())
    return true;
  if (!Sys().IsWii())
  {
    s_error = "error.wii_saves_on_gamecube";
    return false;
  }
  auto index = std::make_shared<chimera::zip_index>();
  std::string error;
  if (!chimera::zip_open(s_wii_savedata_zip, *index, error))
  {
    s_error = std::string("error.save_not_zip" TEXT_ARG) + error;
    return false;
  }

  using namespace IOS::HLE;
  using IOS::PID_KERNEL;
  const u64 title = SConfig::GetInstance().GetTitleID();
  const std::string data_dir = Common::GetTitleDataPath(title);
  const std::string prefix = "nand" + data_dir + "/";
  const auto fs = Sys().GetIOS()->GetFS();
  const auto owner = fs->GetMetadata(PID_KERNEL, PID_KERNEL, data_dir);
  if (!owner || owner->is_file)
  {
    s_error = std::string("error.no_data_dir" TEXT_ARG) + data_dir;
    return false;
  }

  size_t files = 0;
  for (size_t i = 0; i < index->entries.size(); i++)
  {
    const auto& e = index->entries[i];
    if (e.path.empty() || e.path.back() == '/')
      continue;  // a directory entry: the files under it make it
    if (e.path.compare(0, prefix.size(), prefix) != 0 || e.path.find("..") != std::string::npos)
    {
      s_error = std::string("error.save_not_this_game" TEXT_ARG) + e.path + TEXT_ARG + prefix;
      return false;
    }
    std::vector<u8> bytes(e.size);
    chimera::zip_stream stream(index, i);
    if (stream.read_at(0, bytes.data(), e.size) != e.size)
    {
      s_error = std::string("error.save_not_unpacked" TEXT_ARG) + e.path;
      return false;
    }
    const std::string path = e.path.substr(4);  // "/title/.../data/..."
    // the folders between the data directory and the file are the game's too
    for (size_t slash = data_dir.size() + 1; (slash = path.find('/', slash)) != std::string::npos; slash++)
    {
      const std::string dir = path.substr(0, slash);
      fs->CreateDirectory(owner->uid, owner->gid, dir, 0, owner->modes);  // may exist
    }
    const auto file = fs->CreateAndOpenFile(owner->uid, owner->gid, path, owner->modes);
    if (!file || !file->Write(bytes.data(), bytes.size()))
    {
      s_error = std::string("error.save_not_written" TEXT_ARG) + e.path;
      return false;
    }
    files++;
  }
  if (files == 0)
  {
    s_error = "error.save_empty";
    return false;
  }
  fprintf(stderr, "[driver] seeded %zu Wii save file(s) into %s\n", files, data_dir.c_str());
  return true;
}

void chimera_dolphin_set_wii_savedata(const char* zip_path)
{
  s_wii_savedata_zip = zip_path ? zip_path : "";
}

// ---- a channel's other .wad files (chimera#820) ------------------------------
// A WiiWare or Virtual Console game boots from its .wad, which Dolphin installs
// into the Wii's NAND for the session. Its downloadable content, or another
// channel, is a .wad of its own (Mega Man 9's DLC is a title of type 00010005),
// and a game finds it only in the NAND. So when a .wad boots, the project's
// other .wad files, in the Game slot's order, are installed first: before the
// machine is built, each the way Dolphin's own Tools > Install WAD does it
// (WiiUtils::InstallWAD, a permanent install through an IOS of its own), and
// then the booted .wad is installed and started as before. The NAND is the
// core's memory (ram-nand.cpp), so they are part of the machine from its first
// instruction and every state holds them. A project with one .wad installs
// nothing more. A file that is no .wad is not used, as before.
static std::vector<std::pair<u64, std::string>> s_wad_titles;

static std::string BaseName(const std::string& path)
{
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

static bool InstallOtherWads()
{
  for (int i = 0; i < s_disc_count; i++)
  {
    const std::string path = s_discs[i];
    const std::string name = BaseName(path);
    std::string ext = name.size() > 4 ? name.substr(name.size() - 4) : "";
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext != ".wad")
    {
      fprintf(stderr, "[driver] %s is no .wad; a project that starts a .wad installs only .wad files, so it is not used\n",
              name.c_str());
      continue;
    }
    // Dolphin reads a cut-short .wad as zeros past its end and would install
    // that, as title 0: the file must hold a title and all of its contents.
    const std::unique_ptr<DiscIO::VolumeWAD> wad = DiscIO::CreateWAD(path);
    const std::vector<IOS::ES::Content> contents =
        wad ? wad->GetTMD().GetContents() : std::vector<IOS::ES::Content>{};
    const std::vector<u64> offsets = wad ? wad->GetContentOffsets() : std::vector<u64>{};
    u8 last_byte;
    if (!wad || !wad->GetTMD().IsValid() || !wad->GetTicket().IsValid() ||
        wad->GetTMD().GetTitleId() == 0 || contents.empty() || offsets.size() != contents.size() ||
        !wad->Read(offsets.back() + std::max<u64>(contents.back().size, 1) - 1, 1, &last_byte,
                   DiscIO::PARTITION_NONE))
    {
      s_error = std::string("error.wad_not_read" TEXT_ARG) + name;
      return false;
    }
    const u64 title = wad->GetTMD().GetTitleId();
    {
      IOS::HLE::Kernel ios;
      if (!WiiUtils::InstallWAD(ios, *wad, WiiUtils::InstallType::Permanent))
      {
        s_error = std::string("error.wad_not_installed" TEXT_ARG) + name;
        return false;
      }
    }
    s_wad_titles.emplace_back(title, name);
    fprintf(stderr, "[driver] installed %s into the NAND: title %016llx, %zu content(s)\n", name.c_str(),
            static_cast<unsigned long long>(title), wad->GetTMD().GetContents().size());
  }
  return true;
}

// After the boot: each title installed above is still in the NAND, and the
// machine's own ES finds its ticket and its contents, as the game will ask it.
static bool OtherWadsSeen()
{
  if (s_wad_titles.empty())
    return true;
  auto& es = Sys().GetIOS()->GetESCore();
  for (const auto& [title, name] : s_wad_titles)
  {
    const IOS::ES::TMDReader tmd = es.FindInstalledTMD(title);
    const bool ticket = es.FindSignedTicket(title).IsValid();
    const size_t stored =
        tmd.IsValid() ? es.GetStoredContentsFromTMD(tmd, IOS::HLE::ESCore::CheckContentHashes::Yes).size() : 0;
    if (!tmd.IsValid() || !ticket || stored != tmd.GetContents().size())
    {
      s_error = std::string("error.wad_not_seen" TEXT_ARG) + name;
      return false;
    }
    fprintf(stderr, "[driver] title %016llx (%s): ES finds its ticket and %zu of %zu content(s) after the boot\n",
            static_cast<unsigned long long>(title), name.c_str(), stored, tmd.GetContents().size());
  }
  return true;
}

// Pump host-side jobs until the machine reports the wanted state. Under
// miniBox green threads the yield is what lets the EmuThread run at all.
// Returns false if the machine instead lands in a terminal state - a boot
// that failed tears down to Uninitialized, and spinning on it helps nobody.
static bool WaitForState(Core::State want)
{
  long spins = 0;
  for (;;)
  {
    const Core::State got = Core::GetState(Sys());
    spins++;
    if (getenv("CHIMERA_TRACE_STATE") && spins % 100000 == 0)
      fprintf(stderr, "[state] want %d got %d\n", int(want), int(got));
#ifndef CHIMERA_GUEST
    // Natively the pump would otherwise spin a whole core on sched_yield
    // against real threads; a short sleep after a polite start costs at most
    // 100us of latency per frame. The guest's yield IS its scheduler and
    // must stay untouched.
    if (spins > 200)
    {
      timespec ts{0, 100000};
      nanosleep(&ts, nullptr);
    }
#endif
    if (got == want)
      return true;
    if (got == Core::State::Uninitialized && want != Core::State::Uninitialized)
      return false;
    Core::HostDispatchJobs(Sys());
    std::this_thread::yield();
  }
}

// ---- a Triforce cabinet's memory, and its unplugged network --------------
//
// A cabinet keeps its settings and its bookkeeping in battery-backed memory on
// the baseboard and on the media board, and Dolphin keeps each of those in a
// file under User/Triforce. A sandboxed machine has no way to create a file,
// and a deterministic one should not start from whatever the last run left on
// somebody's disk. So here each is MEMORY: named, sparse, and alive for as
// long as the process is - a cabinet that restarts itself after its test menu
// finds what it wrote, which is the whole reason the memory has a battery.
// It is ordinary guest memory, so every whole-machine savestate carries it,
// and a new machine starts with it empty, as a board with a new battery does.
//
// Without this the files simply failed to open, in both flavors, and every
// write went nowhere: Mario Kart Arcade GP's "CAMERA ERROR - please call an
// attendant" could not be answered, because turning the camera off in the
// test menu is a write to this memory (chimera issue #184).
//
// One implementation for both flavors, over fopencookie, rather than each
// libc's fmemopen: the two differ in where a write may land and what a read
// past the end returns, and the two flavors must not.
namespace
{
struct MemoryFile
{
  std::map<u64, std::array<u8, 4096>> pages;  // only what was written
  u64 size = 0;
};
struct MemoryHandle
{
  MemoryFile* file;
  u64 pos;
};

std::map<std::string, MemoryFile>& MemoryFiles()
{
  static std::map<std::string, MemoryFile> files;
  return files;
}

ssize_t MemoryRead(void* cookie, char* out, size_t count)
{
  auto* h = static_cast<MemoryHandle*>(cookie);
  if (h->pos >= h->file->size)
    return 0;
  count = static_cast<size_t>(std::min<u64>(count, h->file->size - h->pos));
  for (size_t done = 0; done < count;)
  {
    const u64 at = h->pos + done;
    const size_t in_page = static_cast<size_t>(at & 4095);
    const size_t take = std::min(count - done, size_t{4096} - in_page);
    const auto page = h->file->pages.find(at >> 12);
    if (page == h->file->pages.end())
      std::memset(out + done, 0, take);  // never written: a hole reads as zeros
    else
      std::memcpy(out + done, page->second.data() + in_page, take);
    done += take;
  }
  h->pos += count;
  return static_cast<ssize_t>(count);
}

ssize_t MemoryWrite(void* cookie, const char* in, size_t count)
{
  auto* h = static_cast<MemoryHandle*>(cookie);
  for (size_t done = 0; done < count;)
  {
    const u64 at = h->pos + done;
    const size_t in_page = static_cast<size_t>(at & 4095);
    const size_t take = std::min(count - done, size_t{4096} - in_page);
    auto [page, fresh] = h->file->pages.try_emplace(at >> 12);
    if (fresh)
      page->second.fill(0);
    std::memcpy(page->second.data() + in_page, in + done, take);
    done += take;
  }
  h->pos += count;
  h->file->size = std::max(h->file->size, h->pos);
  return static_cast<ssize_t>(count);
}

int MemorySeek(void* cookie, off_t* offset, int whence)
{
  auto* h = static_cast<MemoryHandle*>(cookie);
  const s64 base = whence == SEEK_SET ? 0 :
                   whence == SEEK_CUR ? static_cast<s64>(h->pos) :
                   whence == SEEK_END ? static_cast<s64>(h->file->size) : -1;
  if (base < 0 || base + static_cast<s64>(*offset) < 0)
    return -1;
  h->pos = static_cast<u64>(base + static_cast<s64>(*offset));
  *offset = static_cast<off_t>(h->pos);
  return 0;
}

int MemoryClose(void* cookie)
{
  delete static_cast<MemoryHandle*>(cookie);  // the handle; the memory stays
  return 0;
}
}  // namespace

// The hook patch 0025 asks: the file of this name, as memory. Opened again
// under the same name it is the same memory.
extern "C" std::FILE* Chimera_MemoryFile(const char* name)
{
  auto* handle = new MemoryHandle{&MemoryFiles()[name], 0};
  cookie_io_functions_t io{};
  io.read = MemoryRead;
  io.write = MemoryWrite;
  io.seek = MemorySeek;
  io.close = MemoryClose;
  std::FILE* file = fopencookie(handle, "r+b", io);
  if (!file)
  {
    delete handle;
    return nullptr;
  }
  // No buffer of stdio's between the board and its memory: what was written
  // is there to be read, whether or not anybody remembered to flush.
  std::setvbuf(file, nullptr, _IONBF, 0);
  return file;
}

// And the network the media board offers a game: there is none. Dolphin maps a
// game's sockets onto the host's own, which a sandbox has not got (the call
// alone ended the machine) and which the native reference has - so that one
// went looking for the cabinet's camera on whatever network this machine is
// on. Neither does now; the game is told the socket could not be made, and
// draws exactly what it drew when the connection failed instead.
extern "C" bool Chimera_NoHostNetwork()
{
  return true;
}

// The Triforce's own firmware, SegaBoot: the program the media board starts
// from, and what a cabinet's TEST switch lands in. Dolphin looks for it at
// User/Triforce/segaboot.gcm and, without it, ignores the switch altogether -
// "trying to access the test menu without SegaBoot present will cause a
// crash". Here it is firmware the project supplies: the entry point that knows
// where it was mounted says so before the machine is built, and a machine
// that was given none has no test menu, as before.
static std::string s_sega_boot_path;

extern "C" void chimera_dolphin_set_sega_boot(const char* path)
{
  s_sega_boot_path = path ? path : "";
}

extern "C" const char* Chimera_SegaBootPath()
{
  return s_sega_boot_path.empty() ? nullptr : s_sega_boot_path.c_str();
}

extern "C" {

const char* chimera_dolphin_error(void)
{
  return s_error.c_str();
}

int chimera_dolphin_init(const char* user_dir, const char* sys_dir, const char* game_path)
{
  // Sys first: boot reads GameSettings and the free DSP roms from there.
  Common::RegisterMsgAlertHandler(AlertHandler);
  File::SetSysDirectory(sys_dir);
  UICommon::SetUserDirectory(user_dir);
  UICommon::Init();

  // The deterministic machine: interpreter, one thread, software renderer,
  // HLE audio mixed into a buffer nobody plays, no throttle - the harness is
  // the clock.
  Config::AddLayer(std::make_unique<ChimeraConfigLayer>());
  // the game finished a picture: every renderer copies it to the XFB through
  // the same command, single-core, on this thread's emulation
  s_picture_hook = GetVideoEvents().after_frame_event.Register([](Core::System&) { s_picture_new = true; });
  // land paused: zero instructions run before the first frame advance
  SConfig::GetInstance().bBootToPause = true;

  WindowSystemInfo wsi;
  wsi.type = WindowSystemType::Headless;
  UICommon::InitControllers(wsi);
  SetUpWiiControllers();

  auto boot = BootParameters::GenerateFromFile(game_path);
  if (!boot)
  {
    s_error = "error.no_boot_parameters";
    return 0;
  }
  // A disc image boots from the drive: it is the first of the project's
  // discs, the one in when the machine is switched on. A program (.dol,
  // .elf, .wad) is no disc, and the lid stays shut on an empty drive; when it
  // is a .wad, the project's other .wad files go into the NAND first.
  if (std::holds_alternative<BootParameters::Disc>(boot->parameters))
  {
    if (s_disc_count == kMaxDiscs)
      s_disc_count--;
    memmove(s_discs[1], s_discs[0], sizeof s_discs[0] * s_disc_count);
    snprintf(s_discs[0], sizeof s_discs[0], "%s", game_path);
    s_disc_count++;
  }
  else
  {
    if (std::holds_alternative<DiscIO::VolumeWAD>(boot->parameters) && !InstallOtherWads())
      return 0;
    s_disc_count = 0;
  }
  // Assign any supplied .raw cards to initial GameCube slots before BootCore
  // creates the EXI memory card devices so Chimera_LoadMemcard feeds them in.
  s_card_init_idx[0] = s_card_init_idx[1] = -1;
  s_card_loading_idx[0] = s_card_loading_idx[1] = -1;
  s_card_inserted[0] = s_card_inserted[1] = -1;
  s_card_selected[0] = s_card_selected[1] = 0;
  s_card_ejected[0] = s_card_ejected[1] = false;
  s_card_activity[0] = s_card_activity[1] = 0;
  s_card_activity_prev[0] = s_card_activity_prev[1] = 0;
  s_card_activity_now[0] = s_card_activity_now[1] = 0;
  memset(s_mc_console_was, 0, sizeof s_mc_console_was);
  s_memcard_probe_frame = 0;
  if (strcmp(s_machine, "wii") != 0 && !Triforce() && s_card_pool_count > 0)
  {
    auto contains_icase = [](const std::string& hay, const char* needle) {
      const size_t nlen = strlen(needle);
      if (hay.size() < nlen)
        return false;
      for (size_t i = 0; i + nlen <= hay.size(); i++)
      {
        bool match = true;
        for (size_t j = 0; j < nlen; j++)
        {
          if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
              std::tolower(static_cast<unsigned char>(needle[j])))
          {
            match = false;
            break;
          }
        }
        if (match)
          return true;
      }
      return false;
    };
    for (int i = 0; i < s_card_pool_count; i++)
    {
      if (s_memcard_a && s_card_init_idx[0] < 0 && contains_icase(s_card_pool[i].name, "MemoryCardA"))
        s_card_init_idx[0] = i;
      else if (s_memcard_b && s_card_init_idx[1] < 0 &&
               contains_icase(s_card_pool[i].name, "MemoryCardB"))
        s_card_init_idx[1] = i;
    }
    for (int i = 0; i < s_card_pool_count; i++)
    {
      if (i == s_card_init_idx[0] || i == s_card_init_idx[1])
        continue;
      if (s_memcard_a && s_card_init_idx[0] < 0)
        s_card_init_idx[0] = i;
      else if (s_memcard_b && s_card_init_idx[1] < 0)
        s_card_init_idx[1] = i;
    }
    s_card_loading_idx[0] = s_card_init_idx[0];
    s_card_loading_idx[1] = s_card_init_idx[1];
  }

  // BootManager owns the whole boot ritual (config game layers, SYSCONF
  // control transfer, determinism update) - bypassing it for Core::Init left
  // the shutdown transfer asserting.
  if (!BootManager::BootCore(Sys(), std::move(boot), wsi))
  {
    s_error = "error.boot_refused";
    return 0;
  }
  if (!WaitForState(Core::State::Paused))
  {
    s_error = "error.torn_down";
    // it is down, but not put away: its threads outlive Init and a joinable
    // one met by a destructor at exit is std::terminate - a failed .wad
    // install ended in a core dump instead of this load error (chimera#148)
    return RefuseRunningMachine();
  }
  // The project declares which machine it is; the image does not get a vote.
  // A mismatch is a load error, not a silent boot of the other console.
  if (s_machine[0])
  {
    const char* declared = strcmp(s_machine, "wii") == 0 ? "Wii" : Triforce() ? "Triforce" : "GameCube";
    const char* booted = Sys().IsWii() ? "Wii" : Sys().IsTriforce() ? "Triforce" : "GameCube";
    if (strcmp(declared, booted) != 0)
    {
      s_error = std::string("error.wrong_machine" TEXT_ARG) + declared + TEXT_ARG + booted;
      return RefuseRunningMachine();
    }
  }
  // A Wii Remote is a Wii's: a GameCube game has nowhere to plug one in.
  for (int i = 0; i < 4; i++)
  {
    if (IsWiiDevice(s_port_device[i]) && !Sys().IsWii())
    {
      s_error = std::string("error.wii_controller" TEXT_ARG) + std::to_string(i + 1);
      return RefuseRunningMachine();
    }
  }
  // the boot read the controllers' settings again: the Wii Remotes' extensions
  // and their input are set once more, before anything runs
  SetUpWiiControllers();
  // the saves the project starts from, before the machine is sealed
  if (!SeedWiiSaves())
    return RefuseRunningMachine();
  // the .wad files installed before the boot are there for the game
  if (!OtherWadsSeen())
    return RefuseRunningMachine();
  fprintf(stderr, "[driver] video backend: %s\n",
          g_video_backend ? g_video_backend->GetConfigName().c_str() : "(none)");
  // what the machine got for the options dolphin's per-game list sets most:
  // a project that pinned none runs the game as dolphin would. Read from the
  // machine that was started and from the video settings in use, not from
  // the config they were taken from.
  const std::string& game_id = SConfig::GetInstance().GetGameID();
  const DSPEmulator* dsp = Sys().GetDSP().GetDSPEmulator();
  fprintf(stderr, "[driver] game %s runs with mmu=%d texture_cache=%d dsp=%s\n",
          game_id.empty() ? "(none)" : game_id.c_str(), int(Sys().IsMMUMode()),
          g_ActiveConfig.iSafeTextureCache_ColorSamples,
          dsp == nullptr ? "none" : dsp->IsLLE() ? "lle" : "hle");
  // NullSound zeroes the mixer's output rate so nothing consumes samples;
  // the harness IS the consumer, at dolphin's canonical output rate.
  if (Sys().GetSoundStream())
    Sys().GetSoundStream()->GetMixer()->SetSampleRate(48000);

  // Record any Dolphin-created or default-loaded GameCube cards into the swap
  // pool so every enabled slot starts with a known pool entry.
  if (!Sys().IsWii() && !Triforce())
  {
    const bool enabled[2] = {s_memcard_a, s_memcard_b};
    for (int slot = 0; slot < 2; slot++)
    {
      if (!enabled[slot])
        continue;
      if (s_card_init_idx[slot] >= 0)
      {
        s_card_inserted[slot] = s_card_init_idx[slot];
        s_card_selected[slot] = s_card_init_idx[slot];
      }
      else if (s_memcard[slot].data && s_memcard[slot].size > 0 && s_card_pool_count < kMaxMemcards)
      {
        const int idx = s_card_pool_count++;
        s_card_pool[idx].name = s_memcard[slot].name;
        s_card_pool[idx].data.assign(s_memcard[slot].data,
                                     s_memcard[slot].data + s_memcard[slot].size);
        s_card_init_idx[slot] = idx;
        s_card_inserted[slot] = idx;
        s_card_selected[slot] = idx;
      }
    }
  }
  return 1;
}

extern "C" void chimera_dolphin_gl_frame_start(void);
extern "C" void chimera_dolphin_gl_state_loaded(void);

/* Told after every load of the machine - a savestate, a branch file, a
 * greenzone restore - with the machine stopped and before it runs again. The
 * only thing this core keeps that a load invalidates is the OGL backend's claim
 * about which GL context its objects came from, and the claim a state made
 * BEFORE anyone looked is the one that was believed and should not have been
 * (chimera issue 126; see OGLGfx.cpp). Set after the load, so the load cannot
 * wipe it. */
extern "C" void chimera_dolphin_vk_state_loaded(void) __attribute__((weak));
void chimera_dolphin_state_loaded(void)
{
  if (s_gl_backend)
    chimera_dolphin_gl_state_loaded();
  else if (s_vk_backend && chimera_dolphin_vk_state_loaded)
    chimera_dolphin_vk_state_loaded();
}

extern "C" void chimera_dolphin_gl_state_saving(void);
extern "C" void chimera_dolphin_gl_efb_blocks(void* block, size_t block_bytes, void* scratch,
                                              size_t scratch_bytes);

/* Told before every state the engine takes, the machine stopped at a field's
 * end. Under the OGL backend the frame being drawn - the EFB, colour and depth
 * - is on the card and in no state; it is copied into the core's own memory
 * here, with whatever geometry was still queued drawn first, and the rebuild
 * after a load puts it back (patch 0027, chimera issue 190). The software
 * renderer's EFB is memory already. */
extern "C" void chimera_dolphin_vk_state_saving(void) __attribute__((weak));
extern "C" void chimera_dolphin_vk_efb_blocks(void* block, size_t block_bytes, void* scratch,
                                              size_t scratch_bytes) __attribute__((weak));
void chimera_dolphin_state_saving(void)
{
  if (s_gl_backend)
    chimera_dolphin_gl_state_saving();
  else if (s_vk_backend && chimera_dolphin_vk_state_saving)
    chimera_dolphin_vk_state_saving();
}

/* Where that copy goes, handed over during Init - before any state exists, so
 * that every state there will ever be has the block mapped at the same place. */
void chimera_dolphin_efb_blocks(void* block, size_t block_bytes, void* scratch,
                                size_t scratch_bytes)
{
  chimera_dolphin_gl_efb_blocks(block, block_bytes, scratch, scratch_bytes);
  // the Vulkan backend keeps the same table in the same blocks; one of the two runs
  if (chimera_dolphin_vk_efb_blocks)
    chimera_dolphin_vk_efb_blocks(block, block_bytes, scratch, scratch_bytes);
}

extern "C" void chimera_dolphin_vk_frame_start(void) __attribute__((weak));

void chimera_dolphin_add_disc(const char* path)
{
  // the first is the one the machine boots, which chimera_dolphin_init adds
  if (s_disc_count < kMaxDiscs && path && path[0])
    snprintf(s_discs[s_disc_count++], sizeof s_discs[0], "%s", path);
}

int chimera_dolphin_disc_count(void)
{
  return s_disc_count;
}

void chimera_dolphin_set_console(int index, int state)
{
  if (index >= 0 && index < 3)
    s_console[index] = state ? 1 : 0;
  else if (index >= 3 && index < 9)
    s_mc_console[index - 3] = state ? 1 : 0;
}

static void SyncMemcardPool()
{
  for (int slot = 0; slot < 2; slot++)
  {
    const int idx = s_card_inserted[slot];
    if (idx >= 0 && idx < s_card_pool_count && s_memcard[slot].data && s_memcard[slot].size > 0)
    {
      s_card_pool[idx].data.assign(s_memcard[slot].data,
                                   s_memcard[slot].data + s_memcard[slot].size);
    }
  }
}

static void MemcardControls(const Core::CPUThreadGuard&)
{
  const bool enabled[2] = {s_memcard_a, s_memcard_b};
  for (int slot = 0; slot < 2; slot++)
  {
    const int b = slot * 3;
    const uint8_t cur_prev = s_mc_console[b + 0];
    const uint8_t cur_next = s_mc_console[b + 1];
    const uint8_t cur_swap = s_mc_console[b + 2];
    const bool prev = cur_prev && !s_mc_console_was[b + 0];
    const bool next = cur_next && !s_mc_console_was[b + 1];
    s_mc_console_was[b + 0] = cur_prev;
    s_mc_console_was[b + 1] = cur_next;
    s_mc_console_was[b + 2] = cur_swap;

    if (!enabled[slot] || s_card_pool_count <= 0)
      continue;

    if (s_card_pool_count > 1)
    {
      if (prev)
        s_card_selected[slot] = (s_card_selected[slot] + s_card_pool_count - 1) % s_card_pool_count;
      if (next)
        s_card_selected[slot] = (s_card_selected[slot] + 1) % s_card_pool_count;
    }

    const bool eject = cur_swap != 0;
    if (eject == s_card_ejected[slot])
      continue;

    SyncMemcardPool();
    s_card_ejected[slot] = eject;
    auto* chan = Sys().GetExpansionInterface().GetChannel(static_cast<u32>(slot));
    if (!chan)
      continue;

    if (eject)
    {
      s_card_loading_idx[slot] = -1;
      s_card_inserted[slot] = -1;
      chan->AddDevice(ExpansionInterface::EXIDeviceType::None, 0);
      continue;
    }

    const int sel = s_card_selected[slot];
    const int other = 1 - slot;
    if (sel >= 0 && sel < s_card_pool_count && s_card_inserted[other] != sel)
    {
      s_card_loading_idx[slot] = sel;
      chan->AddDevice(ExpansionInterface::EXIDeviceType::MemoryCard, 0);
      s_card_inserted[slot] = sel;
    }
    else
    {
      s_card_loading_idx[slot] = -1;
      s_card_inserted[slot] = -1;
      chan->AddDevice(ExpansionInterface::EXIDeviceType::None, 0);
    }
  }
}

// Before the frame runs, on the machine's own side of it.
static void DiscControls(const Core::CPUThreadGuard& guard)
{
  const bool prev = s_console[0] && !s_console_was[0];
  const bool next = s_console[1] && !s_console_was[1];
  memcpy(s_console_was, s_console, sizeof s_console);
  // PREVIOUS and NEXT are a selector: they choose, and touch no hardware.
  // They wrap both ways.
  if (s_disc_count > 1)
  {
    if (prev)
      s_disc_selected = (s_disc_selected + s_disc_count - 1) % s_disc_count;
    if (next)
      s_disc_selected = (s_disc_selected + 1) % s_disc_count;
  }
  // DISC SWAP is the lid. Held, it is up: the drive reports the cover open
  // and no disc, which is what a game asking for its other disc waits to
  // see. Released, the SELECTED disc is in. How long it stays up is how long
  // the button is held - the player's decision, and the movie's. With the
  // selector untouched the lid closes on the next disc, so the button alone
  // steps through them.
  const bool up = s_console[2] != 0;
  if (up == s_lid_up || s_disc_count == 0)
    return;
  auto& dvd = Sys().GetDVDInterface();
  s_lid_up = up;
  if (up)
  {
    dvd.EjectDisc(guard, DVD::EjectCause::User);
    s_disc_inserted = -1;
    return;
  }
  if (s_disc_count > 1 && s_disc_selected == s_disc_was_inserted)
    s_disc_selected = (s_disc_was_inserted + 1) % s_disc_count;
  std::unique_ptr<DiscIO::VolumeDisc> disc = DiscIO::CreateDiscForCore(s_discs[s_disc_selected]);
  if (!disc)
  {
    // the lid stays up on an empty tray: a drive that believes it holds a
    // disc it cannot read is worse than one that knows it is empty
    s_lid_up = true;
    fprintf(stderr, "[driver] disc %d (%s) will not open; the lid stays up\n", s_disc_selected + 1,
            s_discs[s_disc_selected]);
    return;
  }
  dvd.SetDisc(std::move(disc), {});
  s_disc_inserted = s_disc_selected;
  s_disc_was_inserted = s_disc_selected;
}

void chimera_dolphin_frame(void)
{
  if (!Triforce() && (s_disc_count > 0 || (!Sys().IsWii() && (s_memcard_a || s_memcard_b))))
  {
    const Core::CPUThreadGuard guard(Sys());
    if (s_disc_count > 0)
      DiscControls(guard);
    if (!Sys().IsWii() && (s_memcard_a || s_memcard_b))
      MemcardControls(guard);
  }
  // chimera: before the machine steps, give the OGL backend the chance to
  // notice its GL context has moved (a savestate loaded into this session) and
  // rebuild - here nothing is mid-draw. Only when the OGL BACKEND is the one
  // running: the software renderer has no GL objects to lose, and a project can
  // ask for it while the bridge is live, in which case g_gfx is an SWGfx and the
  // helper's cast would be a lie.
  if (s_gl_backend)
    chimera_dolphin_gl_frame_start();
  else if (s_vk_backend && chimera_dolphin_vk_frame_start)
    chimera_dolphin_vk_frame_start();
  // DoFrameStep stores Running before it returns and the machine stores
  // Paused at the end of the next VI field, so waiting for Paused after the
  // call cannot race the step.
  s_input_read = false;
  s_picture_new = false;
  Core::DoFrameStep(Sys());
  WaitForState(Core::State::Paused);
  // The state flag flips to Paused before the CPU thread has fully settled;
  // natively it can still be mid-slice while the harness reads memory. A
  // CPUThreadGuard blocks until the machine is genuinely quiet - the same
  // point the frozen-threads sandbox observes for free.
  {
    const Core::CPUThreadGuard guard(Sys());
  }
  for (int slot = 0; slot < 2; slot++)
  {
    s_card_activity_now[slot] = (s_card_activity[slot] != s_card_activity_prev[slot]) ? 1 : 0;
    s_card_activity_prev[slot] = s_card_activity[slot];
  }
  if (s_memcard_probe && !Sys().IsWii() && !Triforce())
  {
    auto& exi = Sys().GetExpansionInterface();
    auto* d0 = exi.GetDevice(ExpansionInterface::Slot::A);
    auto* d1 = exi.GetDevice(ExpansionInterface::Slot::B);
    const int p0 = (d0 && d0->IsPresent() && s_memcard[0].data) ? 1 : 0;
    const int p1 = (d1 && d1->IsPresent() && s_memcard[1].data) ? 1 : 0;
    char t0[17] = "ABSENT", t1[17] = "ABSENT";
    if (p0 && s_memcard[0].size >= 0x40)
    {
      memcpy(t0, s_memcard[0].data + 0x20, 16);
      t0[16] = '\0';
    }
    if (p1 && s_memcard[1].size >= 0x40)
    {
      memcpy(t1, s_memcard[1].data + 0x20, 16);
      t1[16] = '\0';
    }
    fprintf(stderr, "Memcard probe f=%d sA=%d:%u:%s sB=%d:%u:%s\n",
            s_memcard_probe_frame, p0, p0 ? s_memcard[0].size : 0u, t0,
            p1, p1 ? s_memcard[1].size : 0u, t1);
    s_memcard_probe_frame++;
  }

  // Drain the mixer: the machine made this much time pass, so this many
  // samples exist. The remainder accumulates so no fraction is ever lost.
  Mixer* mixer = Sys().GetSoundStream() ? Sys().GetSoundStream()->GetMixer() : nullptr;
  static int audlog;
  if (audlog < 2 && getenv("CHIMERA_TRACE_FIELD"))
  {
    auto& vi = Sys().GetVideoInterface();
    fprintf(stderr, "[aud] stream %p mixer %p rate %u num %u den %u\n",
            (void*)Sys().GetSoundStream(), (void*)mixer, mixer ? mixer->GetSampleRate() : 0,
            vi.GetTargetRefreshRateNumerator(), vi.GetTargetRefreshRateDenominator());
    audlog++;
  }
  s_audio_frames = 0;
  if (mixer)
  {
    auto& vi = Sys().GetVideoInterface();
    const uint64_t num = vi.GetTargetRefreshRateNumerator();
    const uint64_t den = vi.GetTargetRefreshRateDenominator();
    if (num)
    {
      s_audio_acc += uint64_t(mixer->GetSampleRate()) * den;
      uint64_t want = s_audio_acc / num;
      s_audio_acc %= num;
      if (want > 16384)
        want = 16384;
      s_audio_frames = int(mixer->Mix(s_audio, size_t(want)));
    }
  }
}

void chimera_dolphin_set_button(int pad, int index, int state)
{
  if (pad < 0 || pad >= 4 || index < 0 || index >= 12)
    return;
  if (state)
    s_pad[pad].buttons |= kWireBit[index];
  else
    s_pad[pad].buttons &= uint16_t(~kWireBit[index]);
}

// A Triforce panel's switches: 0 Test, 1 Service, 2 Coin
void chimera_dolphin_set_switch(int pad, int index, int state)
{
  static const uint8_t kSwitchBit[3] = {SWITCH_TEST, SWITCH_SERVICE, SWITCH_COIN};
  if (pad < 0 || pad >= 4 || index < 0 || index >= 3)
    return;
  if (state)
    s_pad[pad].switches |= kSwitchBit[index];
  else
    s_pad[pad].switches &= uint8_t(~kSwitchBit[index]);
}

int chimera_dolphin_triforce(void)
{
  return Triforce() ? 1 : 0;
}

// A Triforce panel's controls, as waterbox.config declares a player's
// fifteen: the GameCube pad's twelve buttons with the cabinet's Coin right
// after Start (chimera#337), then Service and Test. The pad's buttons go by
// their place on the pad's wire (A, B, X, Y, Z, Start, Up, Down, Left, Right,
// L, R), Coin, Service and Test by theirs on the switch word.
void chimera_dolphin_set_triforce_control(int pad, int wire, int state)
{
  static const int kPadButton[15] = {0, 1, 2, 3, 4, 5, -1, 6, 7, 8, 9, 10, 11, -1, -1};
  static const int kSwitch[15] = {-1, -1, -1, -1, -1, -1, 2, -1, -1, -1, -1, -1, -1, 1, 0};
  if (wire < 0 || wire >= 15)
    return;
  if (kPadButton[wire] >= 0)
    chimera_dolphin_set_button(pad, kPadButton[wire], state);
  else
    chimera_dolphin_set_switch(pad, kSwitch[wire], state);
}

void chimera_dolphin_set_axis(int pad, int index, int value)
{
  if (pad < 0 || pad >= 4 || index < 0 || index >= 6)
    return;
  s_pad[pad].axis[index] = uint8_t(value < 0 ? 0 : (value > 255 ? 255 : value));
}

int chimera_dolphin_input_was_read(void)
{
  return (s_lag_by_picture ? s_picture_new.load() : s_input_read) ? 1 : 0;
}

int chimera_dolphin_set_lag_frames(const char* name)
{
  if (name && strcmp(name, "picture") == 0)
    return s_lag_by_picture = true, 1;
  if (name && strcmp(name, "controller") == 0)
    return s_lag_by_picture = false, 1;
  return 0;
}

const uint32_t* chimera_dolphin_video(int* w, int* h)
{
  *w = s_video_w;
  *h = s_video_h;
  return s_video_is_hi ? s_video_hi.data() : s_video;
}

const int16_t* chimera_dolphin_audio(int* frames)
{
  *frames = s_audio_frames;
  return s_audio;
}

int chimera_dolphin_vsync_numerator(void)
{
  return int(Sys().GetVideoInterface().GetTargetRefreshRateNumerator());
}

int chimera_dolphin_vsync_denominator(void)
{
  return int(Sys().GetVideoInterface().GetTargetRefreshRateDenominator());
}

// Domains: main RAM always; a Wii adds MEM2 and loses the ARAM a GameCube
// has (index 1 keeps a stable meaning per machine, and the count says which
// machine this is).
int chimera_dolphin_domain_count(void)
{
  return Sys().IsWii() ? 3 : 3;
}

uint8_t* chimera_dolphin_domain_ptr(int i)
{
  auto& memory = Sys().GetMemory();
  if (Sys().IsWii())
  {
    switch (i)
    {
    case 0:
      return memory.GetRAM();
    case 1:
      return memory.GetEXRAM();
    case 2:
      return memory.GetL1Cache();
    }
    return nullptr;
  }
  switch (i)
  {
  case 0:
    return memory.GetRAM();
  case 1:
    return Sys().GetDSP().GetARAMPtr();
  case 2:
    return memory.GetL1Cache();
  }
  return nullptr;
}

int64_t chimera_dolphin_domain_size(int i)
{
  auto& memory = Sys().GetMemory();
  if (Sys().IsWii())
  {
    switch (i)
    {
    case 0:
      return memory.GetRamSizeReal();
    case 1:
      return memory.GetExRamSizeReal();
    case 2:
      return memory.GetL1CacheSize();
    }
    return 0;
  }
  switch (i)
  {
  case 0:
    return memory.GetRamSizeReal();
  case 1:
    return 16 * 1024 * 1024;
  case 2:
    return memory.GetL1CacheSize();
  }
  return 0;
}

const char* chimera_dolphin_domain_name(int i)
{
  if (Sys().IsWii())
  {
    switch (i)
    {
    case 0:
      return "System RAM";
    case 1:
      return "MEM2";
    case 2:
      return "L1 Cache";
    }
    return nullptr;
  }
  switch (i)
  {
  case 0:
    return "System RAM";
  case 1:
    return "ARAM";
  case 2:
    return "L1 Cache";
  }
  return nullptr;
}

void chimera_dolphin_set_machine(const char* name)
{
  snprintf(s_machine, sizeof s_machine, "%s", name ? name : "");
}

void chimera_dolphin_set_widescreen(int on)
{
  s_widescreen = on != 0;
}

// What dolphin was told, after boot: each option as dolphin's own config holds
// it (the gate's proof that each name reaches its knob), plus the widescreen
// factor the driver works out. The config, not the video config: a backend
// clamps what it lacks (the software renderer has no MSAA), and that is the
// backend's business, not whether the name arrived.
int chimera_dolphin_options_report(char* out, int size)
{
  return snprintf(out, size_t(size),
                  "mmu=%d widescreen_hack=%d aspect_w=%.3f internal_resolution=%d msaa=%u "
                  "ssaa=%d anisotropy=%d texture_filtering=%d texture_cache=%d "
                  "gpu_texture_decoding=%d",
                  int(Config::Get(Config::MAIN_MMU)), int(Config::Get(Config::GFX_WIDESCREEN_HACK)),
                  double(g_ActiveConfig.fAspectRatioHackW), Config::Get(Config::GFX_EFB_SCALE),
                  Config::Get(Config::GFX_MSAA), int(Config::Get(Config::GFX_SSAA)),
                  int(Config::Get(Config::GFX_ENHANCE_MAX_ANISOTROPY)),
                  int(Config::Get(Config::GFX_ENHANCE_FORCE_TEXTURE_FILTERING)),
                  Config::Get(Config::GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES),
                  int(Config::Get(Config::GFX_ENABLE_GPU_TEXTURE_DECODING)));
}

// name = value, both as the project spells them; 0 = no such option or value
int chimera_dolphin_set_option(const char* name, const char* value)
{
  if (!name || !value)
    return 0;
  auto boolean = [&](int& to) {
    if (strcmp(value, "true") == 0 || strcmp(value, "1") == 0)
      return to = 1, 1;
    if (strcmp(value, "false") == 0 || strcmp(value, "0") == 0)
      return to = 0, 1;
    return 0;
  };
  auto pick = [&](int& to, std::initializer_list<const char*> names, int first) {
    int i = first;
    for (const char* n : names)
    {
      if (strcmp(value, n) == 0)
        return to = i, 1;
      i++;
    }
    return 0;
  };
  if (strcmp(name, "mmu") == 0)
    return boolean(s_opt.mmu);
  if (strcmp(name, "widescreen_hack") == 0)
    return boolean(s_opt.widescreen_hack);
  if (strcmp(name, "ssaa") == 0)
    return boolean(s_opt.ssaa);
  if (strcmp(name, "gpu_texture_decoding") == 0)
    return boolean(s_opt.gpu_texture_decoding);
  if (strcmp(name, "internal_resolution") == 0)
    return pick(s_opt.internal_resolution, {"1x", "2x", "3x", "4x"}, 1);
  if (strcmp(name, "msaa") == 0)
  {
    const int v = strcmp(value, "off") == 0 ? 1 : strcmp(value, "2x") == 0 ? 2 :
                  strcmp(value, "4x") == 0 ? 4 : strcmp(value, "8x") == 0 ? 8 : 0;
    return v ? (s_opt.msaa = v, 1) : 0;
  }
  // 'default' pins nothing: dolphin's own value for the game stands, which is
  // its per-game setting when the game has one (chimera#820)
  const bool own = strcmp(value, "default") == 0;
  if (strcmp(name, "anisotropy") == 0)
    return own ? (s_opt.anisotropy = kUnset, 1) : pick(s_opt.anisotropy, {"1x", "2x", "4x", "8x", "16x"}, 0);
  if (strcmp(name, "texture_filtering") == 0)
    return own ? (s_opt.texture_filtering = kUnset, 1) : pick(s_opt.texture_filtering, {"nearest", "linear"}, 1);
  if (strcmp(name, "texture_cache") == 0)
  {
    if (own) return s_opt.texture_cache = kUnset, 1;
    // dolphin's Accuracy slider: Safe, Medium, Fast = 0, 512, 128 samples
    if (strcmp(value, "safe") == 0) return s_opt.texture_cache = 0, 1;
    if (strcmp(value, "medium") == 0) return s_opt.texture_cache = 512, 1;
    if (strcmp(value, "fast") == 0) return s_opt.texture_cache = 128, 1;
    return 0;
  }
  return 0;
}

void chimera_dolphin_set_memcard_a(int present)
{
  s_memcard_a = present != 0;
}

void chimera_dolphin_set_memcard_b(int present)
{
  s_memcard_b = present != 0;
}

int chimera_dolphin_memcard_enabled(int slot)
{
  if (Sys().IsWii() || Triforce())
    return 0;
  if (slot == 0)
    return s_memcard_a ? 1 : 0;
  if (slot == 1)
    return s_memcard_b ? 1 : 0;
  return 0;
}

int chimera_dolphin_memcard_pool_count(void)
{
  return (Sys().IsWii() || Triforce()) ? 0 : s_card_pool_count;
}

int chimera_dolphin_add_memcard(const char* name, const uint8_t* data, uint32_t size)
{
  if (!name || !name[0] || !data || size < (1024u * 8u * 16u) || s_card_pool_count >= kMaxMemcards)
    return 0;
  const int idx = s_card_pool_count++;
  const char* base = strrchr(name, '/');
  s_card_pool[idx].name = base ? base + 1 : name;
  s_card_pool[idx].data.assign(data, data + size);
  return 1;
}

void chimera_dolphin_set_memcard_probe(int on)
{
  s_memcard_probe = on != 0;
}

static int DriveKind(int32_t i)
{
  if (i < 0 || Triforce())
    return -1;
  int k = 0;
  if (s_disc_count > 0)
  {
    if (i == k)
      return 0;
    k++;
  }
  if (!Sys().IsWii())
  {
    if (s_memcard_a)
    {
      if (i == k)
        return 1;
      k++;
    }
    if (s_memcard_b)
    {
      if (i == k)
        return 2;
      k++;
    }
  }
  return -1;
}

int32_t chimera_dolphin_drive_count(void)
{
  if (Triforce())
    return 0;
  return (s_disc_count > 0 ? 1 : 0) +
         (!Sys().IsWii() ? ((s_memcard_a ? 1 : 0) + (s_memcard_b ? 1 : 0)) : 0);
}

const char* chimera_dolphin_drive_name(int32_t i)
{
  switch (DriveKind(i))
  {
  case 0:
    return "Disc";
  case 1:
    return "Memory Card A";
  case 2:
    return "Memory Card B";
  default:
    return nullptr;
  }
}

int32_t chimera_dolphin_drive_light(int32_t i)
{
  switch (DriveKind(i))
  {
  case 1:
    return s_card_activity_now[0];
  case 2:
    return s_card_activity_now[1];
  default:
    return 0;
  }
}

int32_t chimera_dolphin_drive_media_count(int32_t i)
{
  switch (DriveKind(i))
  {
  case 0:
    return s_disc_count;
  case 1:
  case 2:
    return s_card_pool_count;
  default:
    return 0;
  }
}

const char* chimera_dolphin_drive_media_name(int32_t i, int32_t m)
{
  switch (DriveKind(i))
  {
  case 0:
    return (m >= 0 && m < s_disc_count) ? s_discs[m] : nullptr;
  case 1:
  case 2:
    return (m >= 0 && m < s_card_pool_count) ? s_card_pool[m].name.c_str() : nullptr;
  default:
    return nullptr;
  }
}

int32_t chimera_dolphin_drive_media_selected(int32_t i)
{
  switch (DriveKind(i))
  {
  case 0:
    return s_disc_selected;
  case 1:
    return s_card_selected[0];
  case 2:
    return s_card_selected[1];
  default:
    return -1;
  }
}

int32_t chimera_dolphin_drive_media_inserted(int32_t i)
{
  switch (DriveKind(i))
  {
  case 0:
    return s_lid_up ? -1 : s_disc_inserted;
  case 1:
    return s_card_inserted[0];
  case 2:
    return s_card_inserted[1];
  default:
    return -1;
  }
}

void chimera_dolphin_set_port(int port, int present)
{
  if (port >= 0 && port < 4)
  {
    s_port_present[port] = present != 0;
    s_port_device[port] = present ? PortDevice::GameCube : PortDevice::None;
    s_sideways[port] = false;
  }
}

int chimera_dolphin_set_port_device(int port, const char* name)
{
  if (port < 0 || port >= 4 || !name)
    return 0;
  static const struct
  {
    const char* name;
    PortDevice device;
    bool sideways;
  } kDevices[] = {
      {"none", PortDevice::None, false},
      {"gc-controller", PortDevice::GameCube, false},
      {"wii-remote", PortDevice::WiiRemote, false},
      {"wii-remote-sideways", PortDevice::WiiRemote, true},
      {"wii-remote-nunchuk", PortDevice::WiiRemoteNunchuk, false},
      {"classic-controller", PortDevice::Classic, false},
  };
  for (const auto& d : kDevices)
  {
    if (strcmp(name, d.name) == 0)
    {
      s_port_device[port] = d.device;
      s_port_present[port] = d.device == PortDevice::GameCube;
      s_sideways[port] = d.sideways;
      return 1;
    }
  }
  return 0;
}

int chimera_dolphin_port_device(int port)
{
  return port >= 0 && port < 4 ? int(s_port_device[port]) : 0;
}

void chimera_dolphin_set_wii_button(int port, int index, int state)
{
  if (port >= 0 && port < 4 && index >= 0 && index < WB_COUNT)
    s_wii[port].button[index] = state ? 1 : 0;
}

void chimera_dolphin_set_wii_axis(int port, int index, int value)
{
  if (port >= 0 && port < 4 && index >= 0 && index < WA_COUNT)
    s_wii[port].axis[index] = value;
}

// -1..1 from a declared axis whose ends are -max and max
static ControlState Unit(int32_t value, int32_t max)
{
  const ControlState v = ControlState(value) / max;
  return v < -1 ? -1 : (v > 1 ? 1 : v);
}

// What the movie says of one of a Wii Remote's controls; nothing for a control
// it has no column for (the motion sensors, the speaker), which then reads
// as a Wii Remote lying still. Pointer Y is down the screen in the movie, as a
// mouse is, and up in Dolphin's pointer.
static std::optional<ControlState> RemoteOverride(int port, std::string_view group,
                                                  std::string_view control)
{
  const WiiWire& w = s_wii[port];
  const auto button = [&](int i) -> std::optional<ControlState> { return w.button[i] ? 1.0 : 0.0; };
  if (group == WiimoteEmu::Wiimote::BUTTONS_GROUP)
  {
    if (port == 0)
      s_input_read = true;
    if (control == WiimoteEmu::Wiimote::A_BUTTON) return button(WB_A);
    if (control == WiimoteEmu::Wiimote::B_BUTTON) return button(WB_B);
    if (control == WiimoteEmu::Wiimote::ONE_BUTTON) return button(WB_1);
    if (control == WiimoteEmu::Wiimote::TWO_BUTTON) return button(WB_2);
    if (control == WiimoteEmu::Wiimote::PLUS_BUTTON) return button(WB_PLUS);
    if (control == WiimoteEmu::Wiimote::MINUS_BUTTON) return button(WB_MINUS);
    if (control == WiimoteEmu::Wiimote::HOME_BUTTON) return button(WB_HOME);
  }
  else if (group == WiimoteEmu::Wiimote::DPAD_GROUP)
  {
    if (control == DIRECTION_UP) return button(WB_UP);
    if (control == DIRECTION_DOWN) return button(WB_DOWN);
    if (control == DIRECTION_LEFT) return button(WB_LEFT);
    if (control == DIRECTION_RIGHT) return button(WB_RIGHT);
  }
  else if (group == WiimoteEmu::Wiimote::IR_GROUP)
  {
    if (control == ControllerEmu::ReshapableInput::X_INPUT_OVERRIDE) return Unit(w.axis[WA_POINT_X], 32767);
    if (control == ControllerEmu::ReshapableInput::Y_INPUT_OVERRIDE) return -Unit(w.axis[WA_POINT_Y], 32767);
  }
  else if (group == "Shake")
  {
    // one button shakes it every way at once, which is what a game that
    // asks for a shake looks for
    return button(WB_SHAKE);
  }
  else if (group == "Tilt")
  {
    if (control == ControllerEmu::ReshapableInput::X_INPUT_OVERRIDE) return Unit(w.axis[WA_TILT_X], 127);
    if (control == ControllerEmu::ReshapableInput::Y_INPUT_OVERRIDE) return Unit(w.axis[WA_TILT_Y], 127);
  }
  return std::nullopt;
}

static std::optional<ControlState> NunchukOverride(int port, std::string_view group,
                                                   std::string_view control)
{
  const WiiWire& w = s_wii[port];
  if (group == WiimoteEmu::Nunchuk::BUTTONS_GROUP)
  {
    if (control == WiimoteEmu::Nunchuk::C_BUTTON) return w.button[WB_C] ? 1.0 : 0.0;
    if (control == WiimoteEmu::Nunchuk::Z_BUTTON) return w.button[WB_Z] ? 1.0 : 0.0;
  }
  else if (group == WiimoteEmu::Nunchuk::STICK_GROUP)
  {
    if (control == ControllerEmu::ReshapableInput::X_INPUT_OVERRIDE) return Unit(w.axis[WA_MAIN_X], 127);
    if (control == ControllerEmu::ReshapableInput::Y_INPUT_OVERRIDE) return Unit(w.axis[WA_MAIN_Y], 127);
  }
  return std::nullopt;
}

static std::optional<ControlState> ClassicOverride(int port, std::string_view group,
                                                   std::string_view control)
{
  const WiiWire& w = s_wii[port];
  const auto button = [&](int i) -> std::optional<ControlState> { return w.button[i] ? 1.0 : 0.0; };
  using WiimoteEmu::Classic;
  if (group == Classic::BUTTONS_GROUP)
  {
    if (port == 0)
      s_input_read = true;
    if (control == Classic::A_BUTTON) return button(WB_A);
    if (control == Classic::B_BUTTON) return button(WB_B);
    if (control == Classic::X_BUTTON) return button(WB_X);
    if (control == Classic::Y_BUTTON) return button(WB_Y);
    if (control == Classic::ZL_BUTTON) return button(WB_ZL);
    if (control == Classic::ZR_BUTTON) return button(WB_ZR);
    if (control == Classic::PLUS_BUTTON) return button(WB_PLUS);
    if (control == Classic::MINUS_BUTTON) return button(WB_MINUS);
    if (control == Classic::HOME_BUTTON) return button(WB_HOME);
  }
  else if (group == Classic::TRIGGERS_GROUP)
  {
    // the digital click is at the bottom of the travel, as on the GameCube's
    if (control == Classic::L_DIGITAL) return button(WB_L);
    if (control == Classic::R_DIGITAL) return button(WB_R);
    if (control == Classic::L_ANALOG) return w.button[WB_L] ? 1.0 : Unit(w.axis[WA_TRIGGER_L], 255);
    if (control == Classic::R_ANALOG) return w.button[WB_R] ? 1.0 : Unit(w.axis[WA_TRIGGER_R], 255);
  }
  else if (group == Classic::DPAD_GROUP)
  {
    if (control == DIRECTION_UP) return button(WB_UP);
    if (control == DIRECTION_DOWN) return button(WB_DOWN);
    if (control == DIRECTION_LEFT) return button(WB_LEFT);
    if (control == DIRECTION_RIGHT) return button(WB_RIGHT);
  }
  else if (group == Classic::LEFT_STICK_GROUP)
  {
    if (control == ControllerEmu::ReshapableInput::X_INPUT_OVERRIDE) return Unit(w.axis[WA_MAIN_X], 127);
    if (control == ControllerEmu::ReshapableInput::Y_INPUT_OVERRIDE) return Unit(w.axis[WA_MAIN_Y], 127);
  }
  else if (group == Classic::RIGHT_STICK_GROUP)
  {
    if (control == ControllerEmu::ReshapableInput::X_INPUT_OVERRIDE) return Unit(w.axis[WA_C_X], 127);
    if (control == ControllerEmu::ReshapableInput::Y_INPUT_OVERRIDE) return Unit(w.axis[WA_C_Y], 127);
  }
  return std::nullopt;
}

// Dolphin's "Sideways Wii Remote" option of one Wii Remote, set as the
// option's own setting is (Dolphin keeps no other handle on it). False if
// Dolphin has no such option, which the gate's sideways leg would show.
static bool SetSideways(WiimoteEmu::Wiimote* remote, bool sideways)
{
  auto* const options = remote->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Options);
  for (const auto& setting : options->numeric_settings)
  {
    if (strcmp(setting->GetININame(), WiimoteEmu::Wiimote::SIDEWAYS_OPTION) != 0 ||
        setting->GetType() != ControllerEmu::SettingType::Bool)
      continue;
    static_cast<ControllerEmu::NumericSetting<bool>*>(setting.get())->SetValue(sideways);
    return true;
  }
  return false;
}

// Each Wii port's Wii Remote: its extension, which way it is held, and the
// movie as its input. With a Classic Controller the Wii Remote's own buttons
// are not driven: the port's A, B, the d-pad and the rest are the Classic's.
static void SetUpWiiControllers()
{
  for (int i = 0; i < 4; i++)
  {
    if (!IsWiiDevice(s_port_device[i]))
      continue;
    auto* const remote = static_cast<WiimoteEmu::Wiimote*>(Wiimote::GetConfig()->GetController(i));
    auto* const attachments = static_cast<ControllerEmu::Attachments*>(
        remote->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Attachments));
    const WiimoteEmu::ExtensionNumber extension =
        s_port_device[i] == PortDevice::WiiRemoteNunchuk ? WiimoteEmu::ExtensionNumber::NUNCHUK :
        s_port_device[i] == PortDevice::Classic          ? WiimoteEmu::ExtensionNumber::CLASSIC :
                                                           WiimoteEmu::ExtensionNumber::NONE;
    attachments->SetSelectedAttachment(extension);
    remote->GetMotionPlusSetting().SetValue(false);
    if (!SetSideways(remote, s_sideways[i]) && s_sideways[i])
      fprintf(stderr, "[driver] this Dolphin has no \"%s\" option; port %d is held upright\n",
              WiimoteEmu::Wiimote::SIDEWAYS_OPTION, i + 1);
    if (s_port_device[i] == PortDevice::Classic)
      remote->SetInputOverrideFunction(
          [](std::string_view, std::string_view, ControlState) -> std::optional<ControlState> {
            return std::nullopt;
          });
    else
      remote->SetInputOverrideFunction([i](std::string_view g, std::string_view c, ControlState) {
        return RemoteOverride(i, g, c);
      });
    auto* const attached = attachments->GetAttachmentList()[extension].get();
    if (extension == WiimoteEmu::ExtensionNumber::NUNCHUK)
      attached->SetInputOverrideFunction([i](std::string_view g, std::string_view c, ControlState) {
        return NunchukOverride(i, g, c);
      });
    else if (extension == WiimoteEmu::ExtensionNumber::CLASSIC)
      attached->SetInputOverrideFunction([i](std::string_view g, std::string_view c, ControlState) {
        return ClassicOverride(i, g, c);
      });
  }
}

// The buttons a port's Wii Remote reports now, as Dolphin's emulated Wii Remote
// makes them from the movie (its d-pad turned when it is held sideways): the
// gate's proof of which way a port is held. Asking reads the movie's buttons
// once more; whether the frame read its controller is left as it was.
int chimera_dolphin_wii_remote_buttons(int port)
{
  if (port < 0 || port >= 4 || !IsWiiDevice(s_port_device[port]))
    return -1;
  const bool was_read = s_input_read;
  auto* const remote = static_cast<WiimoteEmu::Wiimote*>(Wiimote::GetConfig()->GetController(port));
  const int buttons = remote->GetCurrentlyPressedButtons().hex;
  s_input_read = was_read;
  return buttons;
}

int chimera_dolphin_port_present(int port)
{
  return port >= 0 && port < 4 && s_port_present[port];
}

void chimera_dolphin_set_renderer(const char* name)
{
  // "opengl-hw" is the package's declared value (-hw = draws on a real GPU,
  // the convention every core shares); plain "opengl" stays as the harness alias
  s_renderer_opengl = name && (strcmp(name, "opengl-hw") == 0 || strcmp(name, "opengl") == 0);
  s_renderer_vulkan = name && strcmp(name, "vulkan-hw") == 0;
}

// Why this machine cannot start with the renderer that was asked for, or null.
// "opengl-hw" without a card falls back to the software renderer and always
// has; "vulkan-hw" has nothing to fall back on that the project agreed to.
const char* chimera_dolphin_renderer_refusal(void)
{
  if (s_renderer_vulkan &&
      !(chimera_dolphin_vulkan_bridge_present && chimera_dolphin_vulkan_bridge_present()))
    return "error.no_vulkan_bridge";  // a key of languages/en.json
  return nullptr;
}

void chimera_dolphin_set_cpu_core(const char* name)
{
  if (!name)
    return;
  if (strcmp(name, "cached-interpreter") == 0)
    s_cpu_core = PowerPC::CPUCore::CachedInterpreter;
  else if (strcmp(name, "jit") == 0)
    s_cpu_core = PowerPC::CPUCore::JIT64;
  else
    s_cpu_core = PowerPC::CPUCore::Interpreter;
}

// A Wii's saves are its NAND's; the GameCube card slot a Wii also has is not
// where a Wii game saves, and exporting its blank image only confused (#147).
static int CardCount()
{
  if (Sys().IsWii() || Triforce())
    return 0;
  if (s_card_pool_count > 0)
    return s_card_pool_count;
  return (s_memcard[0].data ? 1 : 0) + (s_memcard[1].data ? 1 : 0);
}

int chimera_dolphin_savedata_count(void)
{
  s_nand_saves.clear();
  if (Sys().IsWii())
  {
    std::vector<std::pair<std::string, const std::vector<u8>*>> files;
    Chimera_ListNandSaves(files);
    for (auto& [path, data] : files)
      s_nand_saves.push_back({"nand/" + path, data});
  }
  else if (!Triforce() && s_card_pool_count > 0)
  {
    SyncMemcardPool();
  }
  return CardCount() + static_cast<int>(s_nand_saves.size());
}

static const NandSave* NandSaveAt(int i)
{
  i -= CardCount();
  return (i >= 0 && i < static_cast<int>(s_nand_saves.size())) ? &s_nand_saves[i] : nullptr;
}

static const MemcardReg* SavedataAt(int i)
{
  if (Sys().IsWii() || Triforce())
    return nullptr;
  for (int slot = 0; slot < 2; slot++)
  {
    if (!s_memcard[slot].data)
      continue;
    if (i == 0)
      return &s_memcard[slot];
    i--;
  }
  return nullptr;
}

const char* chimera_dolphin_savedata_name(int i)
{
  if (!Sys().IsWii() && !Triforce() && s_card_pool_count > 0)
    return (i >= 0 && i < s_card_pool_count) ? s_card_pool[i].name.c_str() : nullptr;
  if (const MemcardReg* r = SavedataAt(i))
    return r->name.c_str();
  const NandSave* n = NandSaveAt(i);
  return n ? n->name.c_str() : nullptr;
}

int64_t chimera_dolphin_savedata_size(int i)
{
  if (!Sys().IsWii() && !Triforce() && s_card_pool_count > 0)
    return (i >= 0 && i < s_card_pool_count) ? static_cast<int64_t>(s_card_pool[i].data.size()) : 0;
  if (const MemcardReg* r = SavedataAt(i))
    return r->size;
  const NandSave* n = NandSaveAt(i);
  return n ? static_cast<int64_t>(n->data->size()) : 0;
}

const uint8_t* chimera_dolphin_savedata_buffer(int i)
{
  if (!Sys().IsWii() && !Triforce() && s_card_pool_count > 0)
    return (i >= 0 && i < s_card_pool_count) ? s_card_pool[i].data.data() : nullptr;
  if (const MemcardReg* r = SavedataAt(i))
    return r->data;
  const NandSave* n = NandSaveAt(i);
  return n ? n->data->data() : nullptr;
}

uint8_t* chimera_dolphin_ram_ptr(void)
{
  return Sys().GetMemory().GetRAM();
}

int64_t chimera_dolphin_ram_size(void)
{
  return static_cast<int64_t>(Sys().GetMemory().GetRamSizeReal());
}

void chimera_dolphin_shutdown(void)
{
  Core::Stop(Sys());
  WaitForState(Core::State::Uninitialized);
  Core::Shutdown(Sys());
  UICommon::ShutdownControllers();
  UICommon::Shutdown();
}

}  // extern "C"
