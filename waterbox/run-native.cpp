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
#include <vector>

#include "Common/Align.h"
#include "Common/CommonTypes.h"
#include "Common/Crypto/AES.h"
#include "Common/Crypto/SHA1.h"
#include "Common/Swap.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"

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


/* --make-wad <out.wad> <title id, 16 hex digits> <file>...: a .wad for the
 * gate, made here so that no title is committed (chimera#820). Each file is
 * one content, the first the one a channel boots, encrypted the way a title's
 * contents are: with a title key of the gate's own, which the ticket holds
 * encrypted with the Wii's common key - which Dolphin's IOSC has, and this
 * borrows. Signed with zeros, as homebrew and Dolphin's own Install WAD
 * accept. A test tool: the core never makes a .wad. */
static int MakeWad(const char* out, const char* title_hex, char** files, int nfiles)
{
  const u64 title = strtoull(title_hex, nullptr, 16);
  std::vector<std::vector<u8>> plain;
  for (int i = 0; i < nfiles; i++)
  {
    FILE* f = fopen(files[i], "rb");
    if (!f)
    {
      fprintf(stderr, "--make-wad: cannot read %s\n", files[i]);
      return 2;
    }
    std::vector<u8> bytes;
    u8 buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
      bytes.insert(bytes.end(), buf, buf + n);
    fclose(f);
    plain.push_back(std::move(bytes));
  }
  const auto rsa2048 =
      IOS::SignatureType(Common::swap32(u32(IOS::SignatureType::RSA2048)));

  IOS::ES::Ticket ticket{};
  ticket.signature.type = rsa2048;
  snprintf(ticket.signature.issuer, sizeof ticket.signature.issuer, "Root-CA00000001-XS00000003");
  u8 title_key[16];
  for (int i = 0; i < 16; i++)
    title_key[i] = u8(0x5a ^ (i * 17) ^ (title >> (8 * (i % 8))));
  u8 iv[16] = {};
  const u64 title_be = Common::swap64(title);
  memcpy(iv, &title_be, 8);
  IOS::HLE::IOSC iosc;
  if (iosc.Encrypt(IOS::HLE::IOSC::HANDLE_COMMON_KEY, iv, title_key, 16, ticket.title_key,
                   IOS::PID_ES) != IOS::HLE::IPC_SUCCESS)
  {
    fprintf(stderr, "--make-wad: the common key would not encrypt\n");
    return 2;
  }
  ticket.ticket_id = Common::swap64(0x0001000000000000ull | (title & 0xffffffff));
  ticket.title_id = title_be;
  ticket.access_mask = 0xffff;
  memset(ticket.content_access_permissions, 0xff, sizeof ticket.content_access_permissions);

  std::vector<u8> tmd(sizeof(IOS::ES::TMDHeader) + plain.size() * sizeof(IOS::ES::Content));
  IOS::ES::TMDHeader header{};
  header.signature.type = rsa2048;
  snprintf(header.signature.issuer, sizeof header.signature.issuer, "Root-CA00000001-CP00000004");
  header.ios_id = Common::swap64(0x000000010000003aull);  // IOS58
  header.title_id = title_be;
  header.title_flags = Common::swap32(IOS::ES::TITLE_TYPE_DEFAULT);
  header.group_id = Common::swap16(0x3031);
  header.num_contents = Common::swap16(u16(plain.size()));
  memcpy(tmd.data(), &header, sizeof header);

  std::vector<u8> data;
  for (size_t i = 0; i < plain.size(); i++)
  {
    IOS::ES::Content content{};
    content.id = Common::swap32(u32(i));
    content.index = Common::swap16(u16(i));
    content.type = Common::swap16(1);
    content.size = Common::swap64(plain[i].size());
    content.sha1 = Common::SHA1::CalculateDigest(plain[i]);
    memcpy(tmd.data() + sizeof header + i * sizeof content, &content, sizeof content);
    // a content is padded to 64 bytes in a .wad, and encrypted with its index as the IV
    std::vector<u8> padded(plain[i]);
    padded.resize(Common::AlignUp(padded.size(), 0x40));
    u8 content_iv[16] = {};
    content_iv[0] = u8(i >> 8);
    content_iv[1] = u8(i);
    std::vector<u8> encrypted(padded.size());
    Common::AES::CreateContextEncrypt(title_key)->Crypt(content_iv, padded.data(), encrypted.data(),
                                                         padded.size());
    data.insert(data.end(), encrypted.begin(), encrypted.end());
  }

  // the header, then each part on a 64-byte boundary (wiibrew's WAD files)
  auto be32 = [](std::vector<u8>& v, u32 x) {
    for (int b = 3; b >= 0; b--)
      v.push_back(u8(x >> (8 * b)));
  };
  std::vector<u8> wad;
  be32(wad, 0x20);
  be32(wad, 0x49730000);  // "Is", version 0
  be32(wad, 0);           // no certificate chain
  be32(wad, 0);
  be32(wad, sizeof ticket);
  be32(wad, u32(tmd.size()));
  be32(wad, u32(data.size()));
  be32(wad, 0);
  auto part = [&](const u8* p, size_t n) {
    wad.resize(Common::AlignUp(wad.size(), 0x40));
    wad.insert(wad.end(), p, p + n);
  };
  part(reinterpret_cast<const u8*>(&ticket), sizeof ticket);
  part(tmd.data(), tmd.size());
  part(data.data(), data.size());
  wad.resize(Common::AlignUp(wad.size(), 0x40));
  FILE* f = fopen(out, "wb");
  if (!f || fwrite(wad.data(), 1, wad.size(), f) != wad.size())
  {
    fprintf(stderr, "--make-wad: cannot write %s\n", out);
    return 2;
  }
  fclose(f);
  printf("made %s: title %016llx, %zu content(s)\n", out, static_cast<unsigned long long>(title),
         plain.size());
  return 0;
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
  // --print-wii-buttons: after the boot, the buttons Wii Remote 1 reports
  // with each of the wire's d-pad directions held alone (no frame need run)
  bool print_wii_buttons = false;
  if (argc >= 4 && !strcmp(argv[1], "--make-wad"))
    return MakeWad(argv[2], argv[3], argv + 4, argc - 4);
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
    else if (!strcmp(argv[i], "--memcard-b"))
      chimera_dolphin_set_memcard_b(1);
    else if (!strcmp(argv[i], "--memcard-probe"))
      chimera_dolphin_set_memcard_probe(1);
    else if (!strcmp(argv[i], "--save") && i + 1 < argc)
    {
      const char* spec = argv[++i];
      const char* eq = strchr(spec, '=');
      if (!eq || eq == spec)
      {
        fprintf(stderr, "--save wants <name>=<path>\n");
        return 2;
      }
      std::string name(spec, static_cast<size_t>(eq - spec));
      FILE* sf = fopen(eq + 1, "rb");
      if (!sf)
      {
        fprintf(stderr, "--save: cannot open %s\n", eq + 1);
        return 2;
      }
      fseek(sf, 0, SEEK_END);
      const long sz = ftell(sf);
      fseek(sf, 0, SEEK_SET);
      std::vector<uint8_t> buf(sz > 0 ? static_cast<size_t>(sz) : 0);
      if (!buf.empty() && fread(buf.data(), 1, buf.size(), sf) == buf.size())
        chimera_dolphin_add_memcard(name.c_str(), buf.data(), static_cast<uint32_t>(buf.size()));
      fclose(sf);
    }
    else if (!strcmp(argv[i], "--segaboot") && i + 1 < argc)
      chimera_dolphin_set_sega_boot(argv[++i]);  // the Triforce's firmware
    else if (!strcmp(argv[i], "--print-options"))
      print_options = true;
    else if (!strcmp(argv[i], "--print-wii-buttons"))
      print_wii_buttons = true;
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
  if (print_wii_buttons)
  {
    static const char* const kDirection[4] = {"up", "down", "left", "right"};
    for (int d = 0; d < 4; d++)
    {
      chimera_dolphin_set_wii_button(0, 6 + d, 1);  // the wire's Up, Down, Left, Right
      printf("wiiremote %s %04x\n", kDirection[d], chimera_dolphin_wii_remote_buttons(0));
      chimera_dolphin_set_wii_button(0, 6 + d, 0);
    }
  }
  fflush(stdout);

  long lag = 0;
  for (long f = 1; f <= frames; f++)
  {
    for (int pi = 0; pi < presses; pi++)
    {
      // the wire order of the panel, as the sandbox's entry point reads it:
      // a GameCube pad's twelve buttons, or a Triforce cabinet's fifteen
      bool held = false;
      for (int pj = 0; pj < presses; pj++)
        if (press[pj].index == press[pi].index && f >= press[pj].first &&
            f < press[pj].first + press[pj].count)
          held = true;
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
