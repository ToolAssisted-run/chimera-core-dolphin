// First-light runner for the native reference: boot, step N fields, print a
// running FNV-1a digest of main RAM. Two invocations printing the same lines
// is the determinism check; the guest printing them too is M1.
// SPDX-License-Identifier: MIT

#include <sys/stat.h>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "dolphin-driver.h"

#ifdef CHIMERA_GL_BRIDGE
extern "C" {
int chimera_gl_host_init(char* err, int errlen);
const char* chimera_gl_host_description(void);
uintptr_t chimera_gl_host_dispatch(uintptr_t op, uintptr_t a, uintptr_t b, uintptr_t c,
                                   uintptr_t d, uintptr_t e);
void chimera_dolphin_install_gpu_bridge(uint64_t addr);
int chimera_dolphin_gpu_bridge_present(void);
unsigned long chimera_gl_host_unhandled(long* last_op);
}

// Every call the bridge shrugged at. In this single binary the OGL backend's
// calls land on gl-host.c's dispatcher exactly as the sandbox's do, so an
// opcode with no case is answered 0 here too - and 0 is a plausible answer to
// nearly every opcode, which is how GL_OP_CONTEXT_ID went unanswered in BOTH
// flavours for as long as it existed while the gpu leg compared them equal.
// Said out loud so the gate can fail on it instead of the log saying it to
// nobody.
static void gl_report_unhandled(void)
{
  long last = 0;
  const unsigned long n = chimera_gl_host_unhandled(&last);
  if (n == 0)
    return;
  fprintf(stderr,
          "gpu bridge: %lu call(s) to opcodes this host has no case for"
          " (last: opcode %ld); every one was answered 0\n",
          n, last);
  fflush(stderr);
}
#else
static void gl_report_unhandled(void)
{
}
#endif

#include <execinfo.h>
#include <pthread.h>
#include <csignal>
#include <thread>
#include <sys/time.h>
#include <unistd.h>

static void DumpHandler(int)
{
  void* frames[32];
  int n = backtrace(frames, 32);
  backtrace_symbols_fd(frames, n, 2);
  _exit(9);
}

static uint64_t fnv(const uint8_t* p, int64_t n)
{
  uint64_t h = 1469598103934665603ULL;
  for (int64_t i = 0; i < n; i++)
  {
    h ^= p[i];
    h *= 1099511628211ULL;
  }
  return h;
}


/* A save's name may be a path ("nand/title/..." for a Wii's NAND saves), so
 * its folders are made first, the way the engine's export makes them. */
static void MakeParents(char *path)
{
	for (char *p = path + 1; *p; p++)
		if (*p == '/') { *p = 0; mkdir(path, 0755); *p = '/'; }
}

int main(int argc, char** argv)
{
  const char* game = nullptr;
  const char* user = "work/user";
  const char* sys = nullptr;
  long frames = 60;
  long report = 10;
  const char* ram_out = nullptr;
  bool print_options = false;
  const char* savedata_out = nullptr;
  struct { long first, count; int index; } press[32];
  int presses = 0;
  // --axis I:V holds axis I at V, as the frontend sends its axes every frame
  struct { int index, value; } axis[16];
  int naxes = 0;
  bool wii = false;
  bool port1_given = false;
  for (int i = 1; i < argc; i++)
  {
    if (!strcmp(argv[i], "--frames") && i + 1 < argc)
      frames = atol(argv[++i]);
    else if (!strcmp(argv[i], "--report") && i + 1 < argc)
      report = atol(argv[++i]);
    else if (!strcmp(argv[i], "--user") && i + 1 < argc)
      user = argv[++i];
    else if (!strcmp(argv[i], "--sys") && i + 1 < argc)
      sys = argv[++i];
    else if (!strcmp(argv[i], "--ram-out") && i + 1 < argc)
      ram_out = argv[++i];
    else if (!strcmp(argv[i], "--savedata-out") && i + 1 < argc)
      savedata_out = argv[++i];
    else if (!strcmp(argv[i], "--cpu-core") && i + 1 < argc)
      chimera_dolphin_set_cpu_core(argv[++i]);
    // what a lag frame is, as the Lag Frames setting says: picture | controller
    else if (!strcmp(argv[i], "--lag-frames") && i + 1 < argc)
    {
      if (!chimera_dolphin_set_lag_frames(argv[++i]))
      {
        fprintf(stderr, "--lag-frames: picture or controller\n");
        return 2;
      }
    }
    else if (!strcmp(argv[i], "--machine") && i + 1 < argc)
    {
      wii = strcmp(argv[i + 1], "wii") == 0;
      chimera_dolphin_set_machine(argv[++i]);
    }
    // what a port holds, as the port settings say: --port 1=wii-remote-nunchuk
    else if (!strcmp(argv[i], "--port") && i + 1 < argc)
    {
      const char* spec = argv[++i];
      if (spec[0] < '1' || spec[0] > '4' || spec[1] != '=' || !chimera_dolphin_set_port_device(spec[0] - '1', spec + 2))
      {
        fprintf(stderr, "--port wants <1-4>=<device>, not %s\n", spec);
        return 2;
      }
      if (spec[0] == '1')
        port1_given = true;
    }
    else if (!strcmp(argv[i], "--axis") && i + 1 < argc && naxes < 16)
    {
      int a, v;
      if (sscanf(argv[++i], "%d:%d", &a, &v) == 2)
      {
        axis[naxes].index = a;
        axis[naxes].value = v;
        naxes++;
      }
    }
    else if (!strcmp(argv[i], "--ports") && i + 1 < argc)
    {
      const char* mask = argv[++i]; // e.g. "1010": port1 and port3
      for (int pi = 0; pi < 4 && mask[pi]; pi++)
        chimera_dolphin_set_port(pi, mask[pi] == '1');
    }
    else if (!strcmp(argv[i], "--wii-savedata") && i + 1 < argc)
      chimera_dolphin_set_wii_savedata(argv[++i]);
    else if (!strcmp(argv[i], "--segaboot") && i + 1 < argc)
      chimera_dolphin_set_sega_boot(argv[++i]);  // the Triforce's firmware
    else if (!strcmp(argv[i], "--print-options"))
      print_options = true;
    else if (!strcmp(argv[i], "--set") && i + 1 < argc)
    {
      // --set name=value: an emulation option, as a project spells it
      std::string kv = argv[++i];
      const size_t eq = kv.find('=');
      if (eq == std::string::npos ||
          !chimera_dolphin_set_option(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str()))
      {
        fprintf(stderr, "unknown option %s\n", kv.c_str());
        return 2;
      }
    }
    else if (!strcmp(argv[i], "--widescreen"))
      chimera_dolphin_set_widescreen(1);
    else if (!strcmp(argv[i], "--renderer") && i + 1 < argc)
    {
      const char* r = argv[++i];
      chimera_dolphin_set_renderer(r);
#ifdef CHIMERA_GL_BRIDGE
      if (!strcmp(r, "opengl"))
      {
        // Install BEFORE the host context loads its entry points: in this
        // single binary the guest install writes wrappers into the shared
        // glad table, and gladLoadGL afterwards puts the REAL driver
        // functions back - the host dispatch must call those, or every call
        // recurses through its own wrapper forever.
        chimera_dolphin_install_gpu_bridge(
            (uint64_t)(uintptr_t)&chimera_gl_host_dispatch);
        char glerr[256] = "";
        if (chimera_gl_host_init(glerr, sizeof glerr) != 0)
        {
          fprintf(stderr, "gpu bridge: no context (%s)\n", glerr);
        }
        else
        {
          fprintf(stderr, "gpu bridge: %s\n", chimera_gl_host_description());
          fprintf(stderr, "gpu bridge: installed=%d\n", chimera_dolphin_gpu_bridge_present());
        }
      }
#endif
    }
    // the game's next disc, as a project's Game slot lists it
    else if (!strcmp(argv[i], "--disc") && i + 1 < argc)
      chimera_dolphin_add_disc(argv[++i]);
    else if (!strcmp(argv[i], "--press") && i + 1 < argc && presses < 32)
    {
      long a, b;
      int c;
      if (sscanf(argv[++i], "%ld:%ld:%d", &a, &b, &c) == 3)
      {
        press[presses].first = a;
        press[presses].count = b;
        press[presses].index = c;
        presses++;
      }
    }
    else
      game = argv[i];
  }
  if (!game || !sys)
  {
    fprintf(stderr, "usage: run-native --sys <Data/Sys> [--user D] [--frames N] [--report N] <game.dol|iso>\n");
    return 2;
  }
  // port 1's default is "auto", as in the sandbox: a Wii Remote on a Wii
  // (chimera#675)
  if (wii && !port1_given)
    chimera_dolphin_set_port_device(0, "wii-remote");

  if (getenv("CHIMERA_WATCHDOG"))
  {
    signal(SIGPROF, DumpHandler);
    std::thread([] {
      sleep(15);
      // a profiling timer fires on whichever thread is burning CPU - the one
      // whose stack we want
      struct itimerval it = {{0, 0}, {0, 10000}};
      setitimer(ITIMER_PROF, &it, nullptr);
    }).detach();
  }
  if (!chimera_dolphin_init(user, sys, game))
  {
    fprintf(stderr, "init failed: %s\n", chimera_dolphin_error());
    return 1;
  }
  printf("booted paused; ram %" PRId64 " bytes\n", chimera_dolphin_ram_size());
  fflush(stdout);

  long lag = 0;
  for (long f = 1; f <= frames; f++)
  {
    for (int pi = 0; pi < presses; pi++)
    {
      // the wire order of the panel, as the sandbox's entry point reads it:
      // a GameCube pad's twelve buttons, or a Triforce cabinet's fifteen
      const bool held = f >= press[pi].first && f < press[pi].first + press[pi].count;
      if (chimera_dolphin_triforce())
      {
        chimera_dolphin_set_triforce_control(press[pi].index / 15, press[pi].index % 15, held);
        continue;
      }
      // a Wii project's wire, as the sandbox's entry point reads it: 21
      // buttons a port, then the console's own
      if (wii)
      {
        const int port = press[pi].index / 21, b = press[pi].index % 21;
        if (press[pi].index >= 84)
          chimera_dolphin_set_console(press[pi].index - 84, held);
        else
        {
          if (b < 12)
            chimera_dolphin_set_button(port, b, held);
          chimera_dolphin_set_wii_button(port, b, held);
        }
      }
      // after the four pads (48), the console's Previous Disc, Next Disc, Disc Swap
      else if (press[pi].index >= 48)
        chimera_dolphin_set_console(press[pi].index - 48, held);
      else if (press[pi].index < 12)
        chimera_dolphin_set_button(0, press[pi].index, held);
      else
        chimera_dolphin_set_switch(0, 14 - press[pi].index, held);
    }
    for (int ai = 0; ai < naxes; ai++)
    {
      const int index = axis[ai].index, value = axis[ai].value;
      if (wii)
      {
        const int port = index / 10, a = index % 10;
        if (a < 6)
          chimera_dolphin_set_axis(port, a, a >= 4 ? value : value + 128);
        chimera_dolphin_set_wii_axis(port, a, value);
      }
      else
        chimera_dolphin_set_axis(index / 6, index % 6, index % 6 >= 4 ? value : value + 128);
    }
    chimera_dolphin_frame();
    if (!chimera_dolphin_input_was_read())
      lag++;
    if (f % report == 0 || f == frames)
    {
      int vw, vh, an;
      const uint32_t* vid = chimera_dolphin_video(&vw, &vh);
      const int16_t* aud = chimera_dolphin_audio(&an);
      printf("frame %5ld ram %016" PRIx64 " vid %dx%d %016" PRIx64 " aud %d %016" PRIx64
             " lag %ld\n",
             f, fnv(chimera_dolphin_ram_ptr(), chimera_dolphin_ram_size()), vw, vh,
             fnv((const uint8_t*)vid, (int64_t)vw * vh * 4), an,
             fnv((const uint8_t*)aud, (int64_t)an * 4), lag);
      fflush(stdout);
    }
    const char* snapf = getenv("CHIMERA_SNAP_FRAME");
    if (snapf && atol(snapf) == f)
    {
      FILE* sf = fopen(getenv("CHIMERA_SNAP_OUT"), "wb");
      fwrite(chimera_dolphin_ram_ptr(), 1, chimera_dolphin_ram_size(), sf);
      fclose(sf);
    }
  }
  if (print_options)
  {
    char line[512];
    chimera_dolphin_options_report(line, sizeof line);
    printf("options %s\n", line);
  }
  if (ram_out)
  {
    FILE* f = fopen(ram_out, "wb");
    fwrite(chimera_dolphin_ram_ptr(), 1, chimera_dolphin_ram_size(), f);
    fclose(f);
  }
  if (savedata_out)
  {
    for (int i = 0; i < chimera_dolphin_savedata_count(); i++)
    {
      char path[1024];
      snprintf(path, sizeof path, "%s/%s", savedata_out, chimera_dolphin_savedata_name(i));
      MakeParents(path);
      FILE* f = fopen(path, "wb");
      if (!f)
      {
        fprintf(stderr, "cannot write %s\n", path);
        continue;
      }
      fwrite(chimera_dolphin_savedata_buffer(i), 1, (size_t)chimera_dolphin_savedata_size(i), f);
      fclose(f);
      printf("savedata %s %lld bytes\n", chimera_dolphin_savedata_name(i),
             (long long)chimera_dolphin_savedata_size(i));
    }
  }
  gl_report_unhandled();
  chimera_dolphin_shutdown();
  printf("done\n");
  return 0;
}
