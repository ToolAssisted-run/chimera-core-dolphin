// The chimera guest ABI layer: wraps dolphin-driver into the miniBox core
// ABI (the same export surface as the other chimera cores). Compiled ONLY
// for the guest; run-native.cpp is the native twin.
//
// M1 scope: boot + frame advance + the RAM domain. Video, audio, input,
// savedata and settings arrive with their milestones.
// SPDX-License-Identifier: MIT

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <strings.h>
#include <vector>

#include <sys/mman.h>

#include <emulibc.h>
#include <waterbox_settings.h>
#include <waterbox_slots.h>

#include "dolphin-driver.h"

/* this core's windows in Chimera's Emulator menu: miniBox's ready-made Export
 * Save Data, built on its exports (Chimera has no tool of its own for a core,
 * Chimera issue 610) */
#define WBX_WINDOWS_IMPLEMENTATION
#include <waterbox_windows.h>

/* A text a person reads is a key of languages/en.json, each of its
 * arguments after a TEXT_ARG (chimera docs/translations.md). TEXT_ARG is a
 * string of its own so the byte after it is never read as more of its hex. */
#define TEXT_ARG "\x1f"

static char g_loadError[512];

#ifdef CHIMERA_GL_BRIDGE
extern "C" void chimera_dolphin_install_gpu_bridge(uint64_t addr);
extern "C" void chimera_dolphin_install_vulkan_bridge(uint64_t addr);
#endif

extern "C" {

ECL_EXPORT const char* GetLoadError(void)
{
  return g_loadError;
}

// a Wii project, whose wire is the Wii's (see kWiiButtons below)
static bool g_wii;

ECL_EXPORT int Init(void)
{
  g_loadError[0] = '\0';

  // The game to boot: the project mounts "slots" ({"game":["name"]}, the
  // file itself under that canonical name); a rom opened directly arrives
  // as "rom" with its real name in "rom.name" so extension detection still
  // works. See file_slots.json once it exists.
  char romName[256] = "game";
  if (!wbx_slot_first("game", romName, sizeof romName))
  {
    // No slot map: a directly-opened rom sits under the fixed mount "game"
    // with its true name in rom.name. Alias an extension-bearing path onto
    // the mount so dolphin's type detection has something to read.
    char realName[256] = "";
    FILE* f = fopen("rom.name", "rb");
    if (f)
    {
      size_t n = fread(realName, 1, sizeof realName - 1, f);
      while (n && (realName[n - 1] == '\n' || realName[n - 1] == '\r'))
        n--;
      realName[n] = '\0';
      fclose(f);
    }
    // The harness and the frontend both mount the file under its real
    // basename (with a leading slash) alongside the fixed "game" mount;
    // boot whichever answers, preferring the name that carries the
    // extension dolphin's type detection wants.
    char candidate[300];
    snprintf(candidate, sizeof candidate, "%s%s", realName[0] == '/' ? "" : "/", realName);
    FILE* probe = realName[0] ? fopen(candidate, "rb") : nullptr;
    if (!probe && realName[0])
      probe = fopen(realName, "rb"), snprintf(candidate, sizeof candidate, "%s", realName);
    if (probe)
    {
      fclose(probe);
      snprintf(romName, sizeof romName, "%s", candidate);
    }
  }

  char machine[16] = "";
  wbx_setting_str("machine", machine, sizeof machine);
  chimera_dolphin_set_machine(machine);
  g_wii = strcmp(machine, "wii") == 0;
  chimera_dolphin_set_memcard_a(wbx_setting_bool("memcard_a", 1));
  chimera_dolphin_set_memcard_b(wbx_setting_bool("memcard_b", 0));
  chimera_dolphin_set_memcard_probe(wbx_setting_bool("memcard_probe", 0));
  chimera_dolphin_set_widescreen(wbx_setting_bool("widescreen", 0));
  // The Triforce's firmware is mounted under its id when the project asked
  // for it; a cabinet that was given none has no test menu.
  if (wbx_setting_bool("triforce_segaboot", 0))
  {
    if (FILE* f = fopen("segaboot.gcm", "rb"))
    {
      fclose(f);
      chimera_dolphin_set_sega_boot("segaboot.gcm");
    }
  }
  // a Wii's saves arrive as a .zip in the Save data slot; a GameCube's are
  // raw memory card images (.raw) loaded into the live swap pool
  {
    const int nsd = wbx_slot_count("savedata");
    for (int i = 0; i < nsd; i++)
    {
      char sd[256] = "";
      if (!wbx_slot_name("savedata", i, sd, sizeof sd))
        continue;
      const size_t len = strlen(sd);
      char path[300] = "";
      const char* forms[] = {"%s", "/%s", "savedata/%s"};
      FILE* found = nullptr;
      for (const char* form : forms)
      {
        snprintf(path, sizeof path, form, sd);
        found = fopen(path, "rb");
        if (found)
          break;
      }
      if (!found)
        continue;
      if (len > 4 && strcasecmp(sd + len - 4, ".zip") == 0)
      {
        fclose(found);
        chimera_dolphin_set_wii_savedata(path);
      }
      else if (len > 4 && strcasecmp(sd + len - 4, ".raw") == 0)
      {
        fseek(found, 0, SEEK_END);
        const long sz = ftell(found);
        fseek(found, 0, SEEK_SET);
        if (sz > 0 && sz <= (16 << 20))
        {
          std::vector<uint8_t> buf(static_cast<size_t>(sz));
          if (fread(buf.data(), 1, buf.size(), found) == buf.size())
            chimera_dolphin_add_memcard(sd, buf.data(), static_cast<uint32_t>(buf.size()));
        }
        fclose(found);
      }
      else
      {
        fclose(found);
      }
    }
  }
  // the emulation options a project pins (chimera#149): absent = dolphin's default
  for (const char* key : {"mmu", "widescreen_hack", "internal_resolution", "msaa", "ssaa",
                          "anisotropy", "texture_filtering", "texture_cache",
                          "gpu_texture_decoding"})
  {
    char val[24];
    if (wbx_setting_str(key, val, sizeof val) > 0 && !chimera_dolphin_set_option(key, val))
    {
      snprintf(g_loadError, sizeof g_loadError, "error.bad_setting" TEXT_ARG "%s" TEXT_ARG "%s", key, val);
      return 0;
    }
  }
  char lagFrames[16] = "picture";
  wbx_setting_str("lag_frames", lagFrames, sizeof lagFrames);
  if (!chimera_dolphin_set_lag_frames(lagFrames))
  {
    snprintf(g_loadError, sizeof g_loadError, "error.bad_lag_frames" TEXT_ARG "%s", lagFrames);
    return 0;
  }
  char cpuCore[32] = "jit";
  wbx_setting_str("cpu_core", cpuCore, sizeof cpuCore);
  chimera_dolphin_set_cpu_core(cpuCore);
  char renderer[32] = "software";
  wbx_setting_str("renderer", renderer, sizeof renderer);
  chimera_dolphin_set_renderer(renderer);
  if (const char* refusal = chimera_dolphin_renderer_refusal())
  {
    snprintf(g_loadError, sizeof g_loadError, "%s", refusal);
    return 0;
  }
  for (int i = 0; i < 4; i++)
  {
    char key[8], val[24];
    snprintf(key, sizeof key, "port%d", i + 1);
    snprintf(val, sizeof val, "%s", i == 0 ? "auto" : "none");
    wbx_setting_str(key, val, sizeof val);
    // port 1's default: the controller the machine's games read - a GameCube
    // controller on a GameCube (and a Triforce), Wii Remote 1 on a Wii. Wii
    // games read a Wii Remote, and with a GameCube controller there most of
    // them see no controller at all (chimera#675). A project that chose a
    // device keeps it; one left at the default stores nothing and gets this.
    if (strcmp(val, "auto") == 0)
      snprintf(val, sizeof val, "%s", g_wii ? "wii-remote" : "gc-controller");
    if (!chimera_dolphin_set_port_device(i, val))
    {
      snprintf(g_loadError, sizeof g_loadError, "error.bad_setting" TEXT_ARG "%s" TEXT_ARG "%s", key, val);
      return 0;
    }
  }

  // Where the OGL backend copies the frame it is drawing before a state is
  // taken (chimera_dolphin_state_saving): a block of ordinary memory, which a
  // state carries, and a scratch one it does not. NOW and not on first use:
  // whether a page is mapped at all is part of every state, so memory taken
  // after the first state exists is unmapped again by loading it. Address
  // space, not memory - pages are committed as they are written, and under the
  // software renderer none ever is. Room for an EFB at four times the
  // machine's resolution, colour and depth, and for the copies of it the
  // texture cache holds.
  {
    static const size_t kEfbBlock = (size_t)512 << 20, kEfbScratch = (size_t)5 << 20;
    void* block = mmap(nullptr, kEfbBlock, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    void* scratch = alloc_invisible(kEfbScratch);
    if (block != MAP_FAILED && scratch)
      chimera_dolphin_efb_blocks(block, kEfbBlock, scratch, kEfbScratch);
  }

  // A game on several discs: the Game slot's later files, in order, are the
  // discs the lid can be closed on (chimera#286)
  for (int i = 1; i < wbx_slot_count("game"); i++)
  {
    char disc[256];
    if (wbx_slot_name("game", i, disc, sizeof disc))
      chimera_dolphin_add_disc(disc);
  }

  if (!chimera_dolphin_init("/user", "/sys", romName))
  {
    snprintf(g_loadError, sizeof g_loadError, "%s", chimera_dolphin_error());
    return 0;
  }
  return 1;
}

// A Wii project's wire (waterbox.config's Wii machine, chimera#285): a port
// is the GameCube controller's twelve buttons and six axes, then what only
// the Wii's controllers have - 1, 2, Plus, Minus, Home, Shake, C, ZL, ZR, and
// Pointer X and Y, Tilt X and Y. A GameCube project keeps its twelve and six.
static const int kWiiButtons = 21, kWiiAxes = 10;

// Which of a Wii port's controls the device plugged in has (the order of
// dolphin-driver.cpp's WiiButton and WiiAxis).
static bool WiiButtonLive(int device, int b)
{
  switch (device)
  {
  case 1:  // a GameCube controller
    return b < 12;
  case 2:  // a Wii Remote: A, B, the d-pad, 1, 2, Plus, Minus, Home, Shake
  case 3:  // ...and a Nunchuk's C and Z
    return b == 0 || b == 1 || (b >= 6 && b <= 9) || (b >= 12 && b <= 17) ||
           (device == 3 && (b == 4 || b == 18));
  case 4:  // a Classic Controller: a, b, x, y, the d-pad, L, R, Plus, Minus, Home, ZL, ZR
    return b <= 3 || (b >= 6 && b <= 11) || (b >= 14 && b <= 16) || b == 19 || b == 20;
  default:
    return false;
  }
}

static bool WiiAxisLive(int device, int a)
{
  switch (device)
  {
  case 1:  // the GameCube controller's sticks and triggers
  case 4:  // the Classic's sticks and analog triggers
    return a < 6;
  case 2:  // the pointer and the tilt
    return a >= 6;
  case 3:  // ...and the Nunchuk's stick
    return a >= 6 || a <= 1;
  default:
    return false;
  }
}

// Which of the declared controls this machine has: a control belongs to a
// port, and an empty port has none of them.
// A Triforce cabinet declares its own panel: two players of a GameCube pad's
// twelve buttons with Coin after Start, then Service and Test - fifteen each -
// and their six axes (chimera#148, chimera#337). Its two players are always
// there.
static const int kTriforceButtons = 15;

ECL_EXPORT int IsButtonActive(int32_t index)
{
  if (chimera_dolphin_triforce())
    return index >= 0 && index < 2 * kTriforceButtons;
  // after the pads the console's own controls: the selector when there is
  // more than one disc to choose from, the lid when there is a disc at all,
  // and on GameCube the live memory card swap controls for slots A and B
  const int pads = 4 * (g_wii ? kWiiButtons : 12);
  if (index == pads || index == pads + 1)
    return chimera_dolphin_disc_count() > 1;
  if (index == pads + 2)
    return chimera_dolphin_disc_count() > 0;
  if (!g_wii)
  {
    if (index == pads + 3 || index == pads + 4)
      return chimera_dolphin_memcard_enabled(0) && chimera_dolphin_memcard_pool_count() > 1;
    if (index == pads + 5)
      return chimera_dolphin_memcard_enabled(0);
    if (index == pads + 6 || index == pads + 7)
      return chimera_dolphin_memcard_enabled(1) && chimera_dolphin_memcard_pool_count() > 1;
    if (index == pads + 8)
      return chimera_dolphin_memcard_enabled(1);
  }
  if (g_wii)
    return index >= 0 && index < pads &&
           WiiButtonLive(chimera_dolphin_port_device(index / kWiiButtons), index % kWiiButtons);
  return index >= 0 && index < 48 && chimera_dolphin_port_present(index / 12);
}

ECL_EXPORT int IsAxisActive(int32_t index)
{
  if (chimera_dolphin_triforce())
    return index >= 0 && index < 12;
  if (g_wii)
    return index >= 0 && index < 4 * kWiiAxes &&
           WiiAxisLive(chimera_dolphin_port_device(index / kWiiAxes), index % kWiiAxes);
  return index >= 0 && index < 24 && chimera_dolphin_port_present(index / 6);
}

ECL_EXPORT void SetButton(int32_t index, int32_t state)
{
  if (chimera_dolphin_triforce())
  {
    chimera_dolphin_set_triforce_control(index / kTriforceButtons, index % kTriforceButtons, state);
    return;
  }
  if (g_wii)
  {
    const int port = index / kWiiButtons, b = index % kWiiButtons;
    if (index >= 4 * kWiiButtons)
      chimera_dolphin_set_console(index - 4 * kWiiButtons, state);
    else
    {
      // a GameCube controller on the port reads the first twelve as its own
      if (b < 12)
        chimera_dolphin_set_button(port, b, state);
      chimera_dolphin_set_wii_button(port, b, state);
    }
    return;
  }
  if (index >= 48)
    chimera_dolphin_set_console(index - 48, state);
  else
    chimera_dolphin_set_button(index / 12, index % 12, state);
}

ECL_EXPORT void SetAxis(int32_t index, int32_t value)
{
  // A stick: the frontend's signed axis (-128..127) onto the pad's biased byte.
  // A trigger (4 and 5 of each pad) is declared 0..255, released at 0, and
  // passes as it is. Biased too, a released trigger read half pressed - 128 of
  // travel on every frame the frontend sent its axes, which it always does
  // (chimera#157: F-Zero AX's gas and brake stood at 127 before a key was touched).
  if (g_wii)
  {
    const int port = index / kWiiAxes, a = index % kWiiAxes;
    if (a < 6)
      chimera_dolphin_set_axis(port, a, a >= 4 ? value : value + 128);
    chimera_dolphin_set_wii_axis(port, a, value);
    return;
  }
  const int axis = index % 6;
  chimera_dolphin_set_axis(index / 6, axis, axis >= 4 ? value : value + 128);
}

#ifdef CHIMERA_GL_BRIDGE
ECL_EXPORT void SetGpuBridge(uint64_t addr)
{
  chimera_dolphin_install_gpu_bridge(addr);
}

// The Vulkan bridge, handed over beside the OpenGL one; the Renderer setting
// decides which is used ("vulkan-hw").
ECL_EXPORT void SetVulkanBridge(uint64_t addr)
{
  chimera_dolphin_install_vulkan_bridge(addr);
}
#endif

ECL_EXPORT void FrameAdvance(uint64_t /*input*/)
{
  chimera_dolphin_frame();
}

// Optional export: the engine calls it after every load of the machine, with
// the machine stopped. See chimera_dolphin_state_loaded in dolphin-driver.cpp.
ECL_EXPORT void StateLoaded(void)
{
  chimera_dolphin_state_loaded();
}

// Optional export: the engine calls it before every state it takes. See
// chimera_dolphin_state_saving in dolphin-driver.cpp.
ECL_EXPORT void StateSaving(void)
{
  chimera_dolphin_state_saving();
}

ECL_EXPORT int InputWasRead(void)
{
  return chimera_dolphin_input_was_read();
}

// Only where the getters below put what they hand out, so in no savestate
// (ECL_INVISIBLE): Chimera asks for the picture only on frames it draws, and
// a state stored during a Turbo seek must be the same bytes as one stored on
// the same frames drawn.
ECL_INVISIBLE static int g_vw, g_vh, g_an;

ECL_EXPORT uint32_t* GetVideoBgra(void)
{
  return const_cast<uint32_t*>(chimera_dolphin_video(&g_vw, &g_vh));
}

ECL_EXPORT int GetVideoWidth(void)
{
  chimera_dolphin_video(&g_vw, &g_vh);
  return g_vw;
}

ECL_EXPORT int GetVideoHeight(void)
{
  chimera_dolphin_video(&g_vw, &g_vh);
  return g_vh;
}

ECL_EXPORT int16_t* GetAudio(void)
{
  return const_cast<int16_t*>(chimera_dolphin_audio(&g_an));
}

ECL_EXPORT int GetAudioSampleCount(void)
{
  chimera_dolphin_audio(&g_an);
  return g_an;
}

ECL_EXPORT int GetVsyncNumerator(void)
{
  return chimera_dolphin_vsync_numerator();
}

ECL_EXPORT int GetVsyncDenominator(void)
{
  return chimera_dolphin_vsync_denominator();
}

ECL_EXPORT int32_t GetSaveDataFileCount(void)
{
  return chimera_dolphin_savedata_count();
}

ECL_EXPORT const char* GetSaveDataFileName(int32_t i)
{
  return chimera_dolphin_savedata_name(i);
}

ECL_EXPORT int64_t GetSaveDataFileSize(int32_t i)
{
  return chimera_dolphin_savedata_size(i);
}

ECL_EXPORT const uint8_t* GetSaveDataFileBuffer(int32_t i)
{
  return chimera_dolphin_savedata_buffer(i);
}

ECL_EXPORT int GetMemoryDomainCount(void)
{
  return chimera_dolphin_domain_count();
}

ECL_EXPORT const char* GetMemoryDomainName(int i)
{
  return chimera_dolphin_domain_name(i);
}

ECL_EXPORT uint8_t* GetMemoryDomainPtr(int i)
{
  return chimera_dolphin_domain_ptr(i);
}

ECL_EXPORT int64_t GetMemoryDomainSize(int i)
{
  return chimera_dolphin_domain_size(i);
}

ECL_EXPORT int GetMemoryDomainWritable(int i)
{
  return i >= 0 && i < 3;
}

ECL_EXPORT int32_t GetDriveCount(void)
{
  return chimera_dolphin_drive_count();
}

ECL_EXPORT const char* GetDriveName(int32_t i)
{
  return chimera_dolphin_drive_name(i);
}

ECL_EXPORT int32_t GetDriveLight(int32_t i)
{
  return chimera_dolphin_drive_light(i);
}

ECL_EXPORT int32_t GetDriveMediaCount(int32_t i)
{
  return chimera_dolphin_drive_media_count(i);
}

ECL_EXPORT const char* GetDriveMediaName(int32_t i, int32_t m)
{
  return chimera_dolphin_drive_media_name(i, m);
}

ECL_EXPORT int32_t GetDriveMediaSelected(int32_t i)
{
  return chimera_dolphin_drive_media_selected(i);
}

ECL_EXPORT int32_t GetDriveMediaInserted(int32_t i)
{
  return chimera_dolphin_drive_media_inserted(i);
}

}  // extern "C"
