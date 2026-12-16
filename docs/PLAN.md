# Dolphin -> Chimera waterbox core: the plan

Written 2026-09-01 at the start of the effort; update as milestones land. The goal is a
working, deterministic, waterboxed Dolphin core package: GameCube first, Wii later.
Software renderer and PowerPC interpreter first, GPU bridge and JIT as later
optimisations, no unnecessary subsystems (no netplay, no achievements, no analytics,
no UI, no real audio device).

## What the survey found (2026-09-01, upstream @ a1e636d72c)

- **Scale**: the components in scope are ~400k lines (Core 204k, VideoCommon 61k,
  Common 57k, VideoBackends/Software+Null 34k total across backends, DiscIO 18k,
  AudioCommon 4k). PCSX2-sized, not bigger.
- **Language**: C++23 on paper, but upstream's own floor is GCC 12 - so it is the
  GCC-12 subset of C++23. The guest toolchain (host g++ 13.3 against the musl
  sysroot) clears it.
- **No copyrighted firmware needed for GameCube.** Dolphin HLEs the IPL, and
  `Data/Sys/GC/` ships free `dsp_rom.bin`/`dsp_coef.bin` and the IPL fonts under
  their own licences. A real IPL dump can become an optional firmware channel later.
- **Deterministic configuration exists upstream**: PowerPC interpreter (and cached
  interpreter), dual core OFF (no GPU thread), the Software video backend,
  DSP-HLE (no ROM needed), NullSoundStream + Mixer. Netplay forced Dolphin to take
  determinism seriously years ago; the knobs are real.
- **Thread model**: `Core::Init` spawns EmuThread; single-core mode keeps video and
  DSP on it. miniBox green threads (futex-backed, cooperative) carried QEMU's
  threads in xemu, so `std::thread` + condition_variable here is proven ground.
- **Homebrew boots directly**: BootParameters accepts `.dol`/`.elf` with no disc and
  no IPL - that is the gate content story (freely-licensed homebrew, or our own
  devkitPPC-built test dol, like padtest.elf on PS2).
- **Achievements** are already a compile-time option (just never define
  `USE_RETRO_ACHIEVEMENTS`). **NetPlay is not**: `NetPlayClient.cpp` (2.8k lines,
  wants enet) is referenced from Core.cpp/Movie.cpp. M0 decides between a stub TU
  for the query surface (`NetPlay::IsNetPlayRunning` and friends) and compiling it
  against stubbed sockets. Start with the stub TU; it keeps enet out entirely.
- **DolphinTool proves headlessness**: it links discio+uicommon with a trivial
  `ToolHeadlessPlatform.cpp`, and the `Host_*` interface is ~15 small functions.
  Our driver implements Host_* directly, the way headless PPSSPP implemented its
  System_* stubs.

## Architecture decisions

- **Upstream pin**: `extern/dolphin` = dolphin-emu/dolphin @ `a1e636d72c`
  (master, 2026-08; describe: 2606-344). Unmodified; local changes live in
  `patches/` (numbered, applied by `apply-patches.sh`), each a build option or a
  weak hook rather than a deletion, per the house rule. Prefer solving problems in
  the adapter over patching.
- **Upstream's CMake, run twice**: natively (`waterbox/build-native.sh`, the
  reference and debugging build) and for the guest (`waterbox/build-guest.sh`,
  the musl toolchain through `waterbox/guest-toolchain.cmake`), with the flags
  both share in `waterbox/configure-flags.sh`. Same sources, same defines. The
  first plan was a curated source list without CMake; it did not survive
  Dolphin's size.
- **CPU**: interpreter first (deterministic, no codegen), cached interpreter once
  the gate is green, Jit64 later still - miniBox hosts RWX pages (PCSX2's VIF
  generator and the scanline JIT already run there), so the JIT is an
  optimisation, not an architectural question.
- **GPU**: VideoBackends/Software for every equivalence gate. Rendered output that
  the game reads back (EFB copies) is machine state either way. The OGL backend
  through the glad bridge (xemu/pcsx2 pattern) is its own milestone, and softgpu
  stays the reference forever.
- **Audio**: DSP-HLE + Mixer into a buffer we drain per frame; NullSoundStream
  shape, no cubeb, no time stretcher. DSP-LLE on the free ROM is a later option if
  HLE accuracy disappoints.
- **Disc**: mounted host-side (`wbx_mount_file`, read-only, hash-bound), read lazily
  through the guest VFS - never slurped (discs are 1.4GB). Plain ISO/GCM first;
  RVZ works through the same DiscIO path if the compression externals earn their
  place. GC memory cards through the save-data channel, the PCSX2 fmemopen trick
  if GCMemcardRaw insists on a FILE.
- **Assets**: the needed slice of `Data/Sys` (GC fonts, dsp roms, GameSettings for
  the titles that need them) packed into one blob served by a File::IOFile-level
  hook or a VFS backend, like PPSSPP's memory-assets. No opendir in the box.
- **Sandbox time**: the machine advances the clock, per frame, never per read - the
  PCSX2 rule, non-negotiable. Throttling/speed-limit code is bypassed; the frame
  boundary is the VI vertical blank (the flycast lesson: pick the machine's
  boundary, not the renderer's present).
- **Wii is deferred by design**: NAND, IOS/ES, crypto keys, Wiimote emulation - all
  real work, none of it needed to prove the core. The source list should simply
  not exclude it gratuitously, so the door stays open.

## Externals policy

In: fmt, zlib-ng, xxhash, lz4, zstd, LZO, bzip2, liblzma (DiscIO's format zoo),
picojson, pugixml (if GameSettings/SYSCONF paths demand it), mbedtls (DiscIO
hashes; Wii later), ed25519 (Wii, deferred), FatFs (Wii NAND, deferred).
Out: Qt, SDL, curl, enet, cubeb, OpenAL, discord-rpc, miniupnpc, imgui, implot,
glslang, spirv_cross, Vulkan*, MoltenVK, libusb, hidapi, sfml, cpp-ipc, mGBA,
rcheevos, watcher, gettext, Bochs_disasm (debugger only).
Each removal must be an exclusion in the source list or a config default, not a
patch, wherever upstream allows.

## Milestones

- **M0 native reference**: curated source list + `native.mk`; `run-native` boots a
  homebrew .dol, software renderer, DSP-HLE; deterministic video/audio/RAM hashes
  across two runs. Decides the NetPlay stub and the Sys-assets packing.
- **M1 guest**: same list under the musl toolchain -> `core.wbx`; native == sandbox
  byte-for-byte over N frames. The syscall stub inventory happens here.
- **M2 savestates**: save+load around every frame changes nothing (miniBox arena
  snapshot; every byte of mutable state must live in guest memory - no host-side
  caches with machine state in them).
- **M3 input + audio legs**: GC pad wired through the SI poll, lag = a frame nobody
  polled, scripted `--press` reaches the machine, audio leg native == sandbox.
- **M4 a real disc**: ISO mount, a commercial GC game (user-supplied, local only),
  memory card through the save-data channel, gate legs SKIP-with-reason when
  content is absent (the PCSX2 tiered gate).
- **M5 GPU bridge**: the OGL backend through glad + the miniBox master GL list,
  gl-host on the frontend side, native == sandbox on the same driver.
- **M6 package + frontend**: `dolphin.chimeraCore`, waterbox.config (buttons in
  packed-bit order, axes in SetAxis order), default_keybinds.json, file_slots,
  firmware channel (optional real IPL), licences manifest, frontend gate 3/3.
- **M7+ (explicitly deferred)**: Wii, Jit64/cached-interpreter speed work, DSP-LLE,
  dual core, RVZ/other disc formats as content appears.

## Risks, ranked

1. **MemArena/fastmem**: Dolphin reserves address space and maps guest RAM through
   shared memory views. The box has no shm; the non-fastmem MMU path exists (other
   platforms use it) but the memory map setup itself may need the PCSX2 patch-5
   treatment ("memory without shared memory").
2. **Hidden host state**: texture/vertex caches, DSP HLE ucode objects, the frame
   dumping path - anything cached outside guest memory that survives a savestate
   load breaks M2. The PPSSPP lesson says trust the arena, not DoState.
3. **NetPlay entanglement** beyond the query surface (Movie.cpp reaches into it).
4. **Timing code** with wall-clock reads sprinkled outside the throttle (Common::Timer
   users need an audit; a sandbox clock advanced per frame answers all of them).
5. **The Sys directory's breadth** - GameSettings inis change machine behavior per
   title; the blob must carry them or determinism differs from stock Dolphin.

## The frame-0 anchor was the one state that did not rebuild (2026-09-21)

Chimera issue #126, reported and fixed on PCSX2 first: a bridged core stores the
host's GL context id beside its GL objects and rebuilds when the stored id no
longer matches the live one, and the guard `if (stored != 0) rebuild` skips
exactly one state. This core had the same code and the same hole.

`chimera_dolphin_gl_frame_start` runs at the top of a frame advance, and
`s_saved_context` is a function-local static that starts at 0 and is first
written there. But `Init` boots the machine to a PAUSE without running a frame
(`bBootToPause`), and the video backend is up before `WaitForState(Paused)` can
return - so at the moment the engine takes the greenzone's **frame-0 anchor**,
right after Init, the OGL backend already holds real GL names and the stored id
is still 0. Loading that anchor read the 0 as "this machine has never held any
GL objects", and the backend went on using whatever the frames after the anchor
had left in the driver.

It reaches a person because TAStudio goes to a frame by loading the state BEFORE
it and emulating one forward, so frames 0 and 1 both load the anchor and frame 2
is the first that does not - which is exactly the boundary the reporter of #126
described (corrupt from frame 0 or 1, clean from frame 2).

The fix keeps the host's word instead of inferring it from the number: the
engine already tells every core when the machine's memory has been replaced, and
this core now implements that export. `StateLoaded` (wbx-entry.cpp) calls
`chimera_dolphin_state_loaded` (dolphin-driver.cpp), which sets the flag in
OGLGfx.cpp, and the guard became
`if (live != s_saved_context && (s_saved_context != 0 || after_load))`. The flag
is set AFTER the load, so the load cannot wipe it; a fresh boot has had no load
and still does not rebuild. Recording the id during Init instead would put it in
the SEALED baseline, where no state carries it as a delta, and the cross-session
rebuild would stop happening; a non-zero "never seen" sentinel fails
identically, because the anchor carries whatever the static's initial value is.

**Measured, not reasoned.** `chimera-run --gpu --greenzone 4096 --rewind-loop
N,1` on `swiss_r2092.dol` under `CHIMERA_GL_TRACE=1 CHIMERA_GL_STATEAUDIT=1`,
counting the calls that cross the bridge on the frame after the restore (an idle
frame of swiss is 167 to 200):

| restore to | before | after |
|---|---|---|
| frame 0 (the anchor) | **664 - no rebuild** | 2222 |
| frame 2 (an ordinary state) | 1624 | 1624 |

The rebuild also announces itself in the log, twice, as
`Failed to create shared context for shader compiling` - the shader cache coming
up again - and those two lines are present after the restore in every column
above except the first. `WARN_LOG_FMT(VIDEO, ...)`'s own "rebuilding" line does
not reach stderr in this build, which is why the leg counts calls rather than
grepping for it.

The leg is `gl:rebuild-at-zero` in `waterbox/run-gate.sh`, and it is the first
leg there that goes through the ENGINE rather than `run-wbx`. It had to be:
`run-wbx --rerecord` calls `wbx_load_state` directly, so it never calls
`StateLoaded` and never mints a new context id, and the native reference answers
context id 0. Neither could ever have witnessed this - which is why a gate with
a rewind leg, a rerecord leg and a GPU leg was green over it for as long as it
existed. NEGATIVE CONTROL: run against the package built before this change the
leg FAILS by name - "restoring the frame-0 anchor made 664 GL calls on the next
frame, against 1624 restoring frame 2: the backend was not rebuilt" - and passes
after. Whole gate: 13 ok, 0 failed, 2 skipped.

### A second hazard, closed on the way

`chimera_dolphin_frame` called the GL hook whenever the BRIDGE was present, not
when the OGL backend was actually chosen - and a project may ask for the
software renderer with a GPU bridge live, in which case `g_gfx` is an `SWGfx`
and `OGL::GetOGLGfx()`'s unchecked `static_cast` is a lie. Any state load in
that configuration therefore called `ChimeraRebuildGLObjects` on an SWGfx.
Nothing crashed here when it was tried (`--settings '{"renderer":"software"}'
--gpu --rewind-loop 0,1` survives both before and after), so this is a hazard
closed rather than a crash fixed, but it was reachable today and the `||
after_load` above would only have made it more so. The driver now gates on the
backend it actually selected (`s_gl_backend`), which is also what the comment in
OGLGfx.cpp had claimed all along.

### What the leg does not stand in for

chimera `docs/gates.md`, mode E. `swiss_r2092.dol` is a homebrew file manager
drawing a menu, not a game: its texture cache never holds much, and it never
reads its own rendered pixels back. llvmpipe is not a driver. What the leg
establishes is that the rebuild RUNS after every restore, not that a real game's
picture is right on real hardware - no wrong picture was reproduced here on any
core. And it is the only leg that needs an installed package, so it SKIPs when
there is none, naming what it would have proven.

## The gate's own GL host had no case for the context id (2026-09-21)

Found on rpcs3 (its b1b88fe) and checked here the same morning, with the same
result. `waterbox/gl-host.c` is the host half of the GPU bridge that THIS
repository's harness hands a guest - `run-wbx` under `CHIMERA_GPU=1`, and, in
this core alone, `run-native --renderer opengl` as well, since the single
binary installs the same dispatcher. It had no case for `GL_OP_CONTEXT_ID`,
the opcode that exists so `chimera_dolphin_gl_frame_start` can tell that the
GL names it holds belong to a context that is gone (chimera issue #43), for as
long as the opcode has existed. The default arm printed `opcode 4 has no case`
and returned 0, and 0 is the contract's "cannot tell": the backend concluded
nothing had moved and kept the names. Chimera's real host (gl_bridge.cpp)
answers the opcode, so the frontend was never affected; the harness that exists
to stand in for it was.

**Measured before anything was changed.** The gate's gpu leg, 60 frames of
swiss on llvmpipe: the line printed 60 times per run - once per frame, at the
top of every advance - in EACH flavour, and the leg PASSED, because two runs
shrugged at identically produce identical frame lines. With the case present
the frame lines of both flavours are byte-identical to the runs without it:
nothing was lost from the command stream, only the answer to the one question
that makes a restore safe. Absent was indistinguishable from working (chimera
docs/gates.md, mode C).

**The fix is rpcs3's, all three parts.** The case answers an id minted the way
the engine mints it (pid and a high-resolution counter carry the per-process
entropy; `time()` alone would hand two runs in the same second the SAME id);
the host mints again on every state load through `chimera_gl_host_state_loaded`,
which run-wbx calls at both of its load sites, because chimera's host does
(`ce_gl_state_loaded`; this core declares no `video.rebuildOnStateLoad`, so it
rebuilds) and a load in the runner was otherwise an easier test than a load in
Chimera. The default arm COUNTS as well as logs, caps its own chatter at eight
lines, and `chimera_gl_host_unhandled` hands the count to both runners, which
print it at the end. And `bridge_answered` in run-gate.sh fails the gpu leg
when either flavour's stderr carries the line - the sandbox's stderr used to go
to /dev/null there, so it is now kept.

**Proved by breaking it.** With the case label changed to a number nothing
sends and both runners rebuilt, the full gate said:

    FAIL: gpu leg - the GPU bridge had no case for opcode 4 and answered 0 (gpu-n.err)

With the case back: `PASS: gpu leg - the OGL backend drew, native == sandbox
on this driver, and every opcode the guest sent had a case`. Gate at the commit: 13 ok, 0 failed, 2 skipped (the two need discs); the
negative control was 12 ok, 1 failed, 2 skipped, the one failure being the
leg under test.

**Found on the way.** `obj-native/run-native` did not relink: `dolphin-driver.cpp`
references `chimera_dolphin_gl_state_loaded`, added to OGLGfx.cpp by 9498b50
this morning, and `build/native`'s archives predated it. An incremental
`make -C build/native` rebuilt `libvideoogl.a` and the link went through. The
native reference the 9498b50 gate ran was the Sep 20 binary, which is fine for
what that gate measured (the sandbox against the engine) but worth knowing.

**What this does not establish** (gates.md, E): swiss on llvmpipe is neither a
game nor a driver. The leg proves the dispatcher answered every opcode the
guest sent, not that a picture is right on real hardware.

## Emulation options a project pins (chimera#149, 2026-09-26)

The issue asked for dolphin's picture and accuracy options. Each was measured
before it was declared: native, OpenGL on the GTX 1060 box (WSL), each option
at a non-default value against the default, the same fields. "RAM" is the
console's 24 MiB; "picture" is what Chimera shows.

| Option | Pro Rally 2002 (GC, 600 fields) | MK Armageddon (Wii, 600) | Virtua Striker 2002 (Triforce, 3000, 3D) |
|---|---|---|---|
| internal_resolution 2x | RAM + picture from field 100 | RAM + picture from 100 | RAM + picture; lag 547 vs 585 at 3000 |
| msaa 4x, ssaa | RAM + picture from 100 | RAM + picture from 100 | (not run past 600) |
| anisotropy 16x | RAM + picture from 100 | RAM + picture from 100 | (not run past 600) |
| texture_filtering nearest / linear | RAM + picture from 100 / 400 | from 100 / none | (not run past 600) |
| widescreen_hack | none (no 3D in the fields run) | none | wider view, see below |
| mmu, texture_cache safe, gpu_texture_decoding | none | none | none (3000 fields) |
| any of them on the software renderer | none | none | none |

What that decided:

- **The picture options are part of the machine.** EFB and XFB copies land in
  the console's memory, and they are drawn with the option applied, so the
  game reads back a different picture. They are project settings, chosen
  once, like xemu's internal resolution in #122. All of them are
  `exposedWhen renderer = opengl-hw`: the software rasterizer has none of them.
- **Internal Resolution did not raise the picture's resolution** - Chimera
  showed the console's 640-wide framebuffer decoded from RAM (patch 0021). By
  the user's decision, above 1x the picture is now the crisp XFB copy the
  presenter fetched from VRAM (patch 0023 hands it to the driver, which reads
  it back): 1280x896 at 2x on a 640x448 game. The RAM at field 3000 is the
  same whether the picture comes from VRAM or not. The known cost, measured
  when patch 0021 was made: the crisp copy is not in a savestate, so after a
  state load the picture can differ from a run that never stopped. The
  machine does not, and a movie played from power-on is crisp throughout.
  Capacity grew to 2880x2304 (4x a 720x576 field).
- **The widescreen hack did nothing headless.** dolphin widens the projection
  by the picture's aspect over the aspect it is drawn at, and works that out
  only when presenting to a window, which this core never does. The driver
  now sets the two factors itself each field, from the VI's aspect (machine
  state) against a stated 16:9 screen - dolphin's own arithmetic on a
  constant, so the same view on every host. On Virtua Striker's attract demo
  the view is visibly wider. The picture stays 640 wide, squeezed.
- **MMU, texture cache accuracy and GPU texture decoding measured inert** on
  this content. Declared anyway, by the user's decision: MMU is known to
  matter for some games (the TASVideos thread in the issue); Safe texture
  cache matters for games that change textures in place. Their defaults are
  dolphin's (off, Fast, off), so an existing project is the same machine.
  Hard-coding Safe, as the issue suggested, would have changed every existing
  opengl-hw project with no measured fix.
  (Changed on 2026-12-14, chimera#820: Chimera hands the core every declared
  option, so these defaults were pinned over Dolphin's own settings for a
  game. See "Dolphin's own settings for a game reach the machine" below.)

Gate: `options:config` (native: every name reaches its knob in dolphin's own
config after boot, and unset they read as dolphin's defaults),
`options:names` (the sandbox refuses a bogus value for each declared name,
naming it), `options:crisp` (GPU: 2x doubles the picture, native ==
sandbox on this driver).

## A cabinet's memory, its network and its firmware (chimera#184, 2026-10-08)

Mario Kart Arcade GP stopped at "CAMERA CHECKING...", and three separate
things were between it and its title screen.

- **The network.** The media board gives a game sockets, and Dolphin maps
  them onto the host's own. The sandbox has none: the call itself ended the
  machine. The native reference has them, so it went looking for the
  cabinet's camera on whatever network the build machine is on. Neither does
  now (`Chimera_NoHostNetwork`, patch 0025): the game is told its socket
  could not be made, and draws "CAMERA ERROR - please call an attendant",
  pixel for pixel what it drew when the connection was refused instead.
- **The backup memory.** A cabinet keeps its settings in battery-backed
  memory on the baseboard and the media board, and Dolphin keeps each in a
  file under User/Triforce. Those files could never be created here, in
  either flavor, so every write went nowhere. They are memory now
  (`Chimera_MemoryFile`): named, sparse, alive for the life of the process so
  that a cabinet restarting itself finds what it wrote, and part of every
  whole-machine savestate. A new machine starts with them empty. One
  implementation over fopencookie for both flavors, not each libc's fmemopen,
  whose rules differ.
- **The firmware.** Dolphin ignores the TEST switch unless SegaBoot, the
  Triforce's own firmware, is there ("trying to access the test menu without
  SegaBoot present will cause a crash"), and the core had no way to be given
  it. It is firmware a project supplies, behind a setting that is off by
  default (user-decided, 2026-10-08): `triforce_segaboot`, file
  `segaboot.gcm`. Optional firmware does not exist in Chimera, so the
  condition is spelled.

With all three: TEST at the camera error says "CAMERA DISABLED", the Item
button walks on to the link check, and after its countdown the attract loop
runs - native and sandbox identical in picture, sound and memory at every
sampled frame (the `mkgp route` leg; `mkgp camera` holds the machine alive at
the error without the firmware). The native runner's `--press` now knows the
panel's Coin, Service and Test wires, which it sent to the pad's buttons.


## The rebuild after a load left the machine pointing at freed loaders (2026-10-08)

Found measuring what each GPU core draws after a load (chimera#190, on a GTX
1060): in Pro Rally 2002's demo race the core died on the first frame after
ANY load - a greenzone restore at two different frames, and a whole state
saved and loaded at the same frame. "VertexManager: Buffer not large enough
for all vertices! (2551574084 > 16777216)", then a jump into data. In the
intro film before it, nothing.

**Why.** A load mints a new GL context id and `ChimeraRebuildGLObjects`
(patch 0020) remakes everything the OGL backend holds. It called
`VertexLoaderManager::Clear()`, which frees every vertex loader and every
native vertex format - upstream's only use of it is shutdown. Three things
still pointed at what it freed: `g_main_vertex_loaders` and
`g_preprocess_vertex_loaders`, the loader of each vertex format group, looked
up again only when the group is marked dirty; and `s_current_vtx_fmt`. So the
first primitive after a load ran a freed loader. With one vertex format on
screen the freed memory was still as it had been and nothing showed, which is
why swiss and the film - and the rewind tests of 2026-09-15, which rewound in
the film - never saw it. In a 3D scene the heap had been reused: the stride
and the compiled code were whatever lay there.

The vertex manager also kept the pipeline it last drew with across
`g_shader_cache->Reload()`, which destroys every pipeline; upstream never
reloads without `InvalidatePipelineObject()` (VideoConfig.cpp).

**Patch 0026.** `VertexLoaderManager::ChimeraClearAndForget()`: Clear(), the
two loader tables and the current format set to null, everything marked for
refresh; and the rebuild invalidates the vertex manager's pipeline object.
Null on purpose: a loader that is not looked up again is then a null
dereference on the first draw in any scene, not a read of freed memory that
mostly works.

**Measured, GTX 1060, the same loads:** the race survives a greenzone restore
at frame 7800 and a whole-state load at 7500, and all twelve frames drawn
after each are the pictures they were (two of them differ in a few pixels by
4 levels at most). The film still has two black frames after a load (frames 2
and 3): the half-drawn EFB is not in a state. That is a picture, not a crash,
and is not touched here.

**The gate.** `gl:rebuild-at-zero` restores swiss through the engine and now
holds this too: with the marking taken out of the patch, its restore to frame
2 kills the core at address 0xfc; with it, the leg passes. Core gate 16 ok, 6
skipped (no discs), none failed.

## The frame being drawn outlives a load (chimera issue 190, 2026-10-09)

Measured on a GTX 1060 with Pro Rally 2002's intro film: the first frame
after a load was right, the next two were black, and the fourth was right.

**Why.** The EFB - the frame being drawn - is two textures on the card,
colour and depth. A game showing thirty pictures a second draws one over two
fields: into the EFB during the first, copied out to the XFB during the
second, and the XFB is in the machine's memory, which is where this core's
picture comes from (patch 0021). A state taken between the two holds the
machine and nothing of the EFB. The rebuild after a load
(`ChimeraRebuildGLObjects`) makes the EFB again, cleared, and the copy that
follows copied nothing. And one thing more went the same way: a state can be
taken with vertices queued and not yet drawn, and the rebuild abandons that
batch, because the stream buffer it was written into is gone.

**The answer** (patch 0027). The core answers the engine's `StateSaving`,
told before every state is taken:

- whatever the vertex manager has queued is drawn (`Flush`), and so are
  pending EFB pokes - they would have been drawn at the next state change
  anyway, into the same pixels;
- both EFB textures are read, band by band, into a block of the core's own
  memory (96 MiB of address space mapped during Init, with 4 MiB of scratch
  the state does not carry), each band compared and written only where it
  changed;
- after a load the rebuild puts them back into the new EFB.

Not into the machine's memory: nothing of the GameCube's holds an EFB. A
state taken after a load and before the next frame copies nothing - the GL
names it would read are the old context's, and the copy the load brought is
still right.

**Proved on the card.** The film, twelve frames after a load, each bit for
bit the picture it was: through the greenzone, on an even frame and an odd
one, from states of frames nobody read, at 1x and at 2x. With the core left
untold (`CHIMERA_NO_STATE_SAVING=1`) the second and third are black, as
before: the control. In the demo race, eight rewinds of 250 frames end on
the picture, the system RAM and the ARAM of a run that never took a state,
and a state on every frame leaves all three the same told and untold - which
is what says drawing the queued batch early changes nothing the machine can
see.

**What it costs.** At 1x the two textures are 2.7 MB. In the race a stored
state is about 2 MB larger and the history spaces itself to one state in
four frames where it kept every frame; the run itself is no slower (189 s
told, 202 s untold, 161 s with no history at all).

**What is still not right after a load, and is not this.** Both are the
texture cache's copies - of the EFB, and of the XFB - which are textures on
the card too, and which the rebuild throws away and lets be made again from
the machine's memory:

- In the demo race at 1x, the second and third frames after a load differ
  from a straight run in up to 0.47% of their pixels, by at most 9 levels,
  with and without this patch. A copy of the EFB the game was about to
  sample comes back at the precision the machine's memory keeps it in. (My
  reading of the size and the timing; the copy itself was not traced.)
- Above 1x, where the picture is the crisp XFB the presenter fetched (patch
  0023), the first frame after a load in the race is the machine's own XFB
  at 640x448 instead of the 1280x896 one. The content is right and the size
  is not. The film does not show it: it copies a new XFB in that frame.

Carrying the texture cache's copies the way the EFB is carried answers both:
the next section, done the same day.

**Not carried at all:** a multisampled EFB and a stereoscopic one, which come
back empty as every EFB used to.

**The gate:** `gl:picture-after-load`, swiss through llvmpipe: six frames
exact after a load, and wrong with the core left untold.


## The texture cache's copies outlive a load too (chimera issue 190, 2026-10-09)

User-decided, 2026-10-09 ("fix it now"), after the section above ended on two
things still wrong after a load. Patch 0028.

**What they were.** A copy the game makes of the EFB to sample later, and the
copy of the EFB that becomes the XFB, are textures on the card, kept in the
texture cache. The rebuild after a load emptied the cache
(`TextureCacheBase::Invalidate`) and each copy was made again, when next
asked for, by decoding the machine's memory - at the precision and the size
the machine keeps it in. Hence a 3D scene a few levels off for one drawn
frame, and above 1x - where the picture IS such a copy (patch 0023) - one
frame at 640 wide.

**And a third thing, which is the machine and not the picture.** Dolphin
defers writing a copy into the machine's memory (`DeferEFBCopies`, on by
default and left on: turning it off would move when those bytes land, and
with it every movie made so far). Until the game signals the end of its
drawing the bytes are in a staging texture - on the card. A state taken in
between held a machine whose memory was still to be written, and
`Invalidate` began by flushing: reading a staging texture of a context that
was gone, and writing whatever came back into the machine's memory. No run
here was seen to go wrong by it; it was found reading the code.

**The answer.** The block the EFB is copied into holds a table of records
now, and `StateSaving` adds to it:

- every copy in the cache worth a state's bytes - a copy of the EFB always;
  a copy of the XFB only above 1x, since at 1x the picture is the machine's
  own memory and the copy is never looked at - named by its cache entry, one
  layer of RGBA8;
- the bytes of every copy still waiting to be written to RAM, read out of
  its staging texture.

After a load, and BEFORE the rebuild makes anything in the new context
(`ChimeraLetGo`): nothing is flushed, every GL object the cache holds is
dropped at once rather than into the pool, and the entries a state carried
pixels for stay in the cache. After the rebuild each is given a new texture
and its pixels; a waiting copy gets a stand-in staging texture and its
bytes, and `FlushEFBCopy` writes those when it would have written the
texture's. An entry with nothing carried goes, as all of them used to.

The block is 512 MiB of address space, mapped during Init.

**Proved on the card.** The demo race, twelve frames after a load, each bit
for bit the picture it was: at 1x through the greenzone and by a whole
state and from states of frames nobody read, where the second and third
used to be off in up to 0.47% of their pixels; at 2x from the first frame,
where the first used to be the machine's own 640x448. With the core left
untold both are back, as before: the control. The film is exact as it was.
Eight rewinds of 250 frames end on the picture and the system RAM of a run
that never took a state, at 1x and at 2x, and a state on every frame leaves
picture, system RAM and ARAM the same as that run.

**Not carried:** copies of a stereoscopic EFB (two layers), and anything
past the block or the 1024 records, which are made again from the machine's
memory as before.

**The gate:** `gl:picture-after-load` runs at 2x as well, where the picture
is one of these copies: six frames exact, and the first two wrong with the
core left untold.

## The Vulkan renderer (user-decided, 2026-10-11, chimera#248)

The owner decided that every core whose emulator has a Vulkan renderer offers
it. Here that is a third value of the Renderer setting, `vulkan-hw`: Dolphin's
Vulkan backend, drawing on the computer's graphics card through Chimera's
Vulkan bridge. The default did not change. It has nothing to fall back on: on
a computer that hands no Vulkan over, Init refuses and says why. The
enhancement settings (internal resolution, anti-aliasing, filtering, the
widescreen hack, texture cache accuracy, GPU texture decoding) are shown for
it as for `opengl-hw`.

The renderer is part of the machine here, as it is with `opengl-hw`: a game
copies parts of its picture into its own memory, and two renderers do not
round every pixel alike. A movie made with one of the two may not play back
with the other.

What it took (patch 0029, 20 files of Dolphin, and the adapter):

- **The build.** `-DENABLE_VULKAN=ON` for both flavours. The shader compiler
  (glslang), the Vulkan headers and the memory allocator are Dolphin's own
  Externals. The guest toolchain gained `-DCHIMERA_GUEST_VK`, which every
  change below is under, and `-DZDICT_QSORT=0` (see docs/BUILDING.md).
- **The functions.** Upstream opens the Vulkan library. The bridge's guest
  half is linked into the core instead, and `VulkanLoader.cpp` asks it for
  each command by name. Every command Dolphin requires is on the bridge's
  list; the ones it lacks are for windows and debugging.
- **No window.** Nothing to do: upstream's backend has a headless mode, and
  the picture already reaches the core through Dolphin's own readback
  (patches 0021 and 0023).
- **Memory.** Through the bridge every mapped byte is a byte of the core's
  memory, copied when the mapping is made, and no memory type is coherent.
  Upstream flushes and invalidates already. Mapped buffers ask for cached
  memory, not write-combined; the stream buffers are 24, 2, 8 and 8 MiB and
  the upload buffer 8 MiB (upstream: 48, 8, 64, 16 and 32); the allocator's
  blocks are 16 MiB. No pipeline cache file is kept: its bytes are the
  driver's, and it is written when the backend lets go of a device that after
  a load is no longer there.
- **A load.** A load is a new Vulkan device. `VKGfx::ChimeraRebuild` lets go
  of everything made on the old one and makes it again, as the OpenGL
  backend does for a context that moved (patch 0020), and the order is in
  its comment: while the old objects go, no command crosses the bridge
  (`vk-shim.cpp`), and the shared video code's objects go before the command
  buffer manager that destroys them. What the machine knows is kept - the
  texture cache's entries for copies, the vertex loaders, the shader UIDs.
- **What is only on the card.** The frame being drawn and the texture
  cache's copies are copied into the core's memory before a state and given
  back after a load, in the same table and the same two blocks as for
  OpenGL (patches 0027 and 0028). Read through Dolphin's staging textures
  where the OpenGL backend asks the driver. The EFB's depth is read as the
  colour `ResolveEFBDepthTexture` makes of it and given back by drawing, the
  way upstream's own savestates do it (`DoLoadState`), because a Vulkan depth
  texture is neither read nor loaded directly.
- **Deferred destruction, upstream's.** `CommandBufferManager` destroys what
  it was handed "later": when a command buffer is waited for, the lists of
  every OTHER buffer are run. When the buffer waited for is the current one
  - a submit that waits, which every readback's flush is - its own list is
  passed over and then counted as done. With a window something else is
  always waited for sooner or later. Without one, a field that only fetches
  its picture submits once and waits, and nothing was ever destroyed. Each
  kept buffer is mapped, so each was the core's memory: Pro Rally 2002 at 2x
  used up all 2560 MiB of it during its first frame (a disc boots through
  about 300 fields before the first pause), and the picture then came back
  at 1x without a word. The Chimera build runs the waited buffer's own list.

The core's own sandbox runner (`run-wbx`) now tells the core before each
state and after each load (`StateSaving`, `StateLoaded`), as the frontend
does, hands over the Vulkan bridge, and can write a screenshot.

Measured on Mesa's lavapipe (2026-10-12), swiss:

- No pixel of frame 120 differs from OpenGL's by more than 8 levels of 255.
- A state saved and loaded around each of 120 frames is the straight run -
  memory, picture and sound - with no command refused, at 1x and at 2x. With
  the core left untold before each state, 119 of the 120 frames differ.
- Six frames drawn right after a load, through chimera-run, are bit for bit
  the frames first drawn, at 1x and at 2x.

Measured on a GeForce GTX 1060 (Windows, driver 581.42, Vulkan 1.4.312)
through chimera-run.exe, Pro Rally 2002 with no input, from power-on:

- 7900 frames (the demo race): 169.6 s with Vulkan, 161.3 s with OpenGL. At
  2x: 301.0 s against 280.8 s. Of the picture at frame 7899, 22 of 286,720
  pixels differ from OpenGL's by more than 8 levels at 1x, and 60 of
  1,146,880 at 2x. The machine's memory differs between the two renderers,
  as said above.
- Twelve frames drawn after a load, compared with the frames first drawn:
  all twelve exact in the film at frame 3600 and in the race at frame 7800,
  at 1x and at 2x. With the core left untold, two of the twelve are not
  exact in the film, three in the race, and two in the race at 2x.
- Eight times back from frame 7900 to 7650 and forward again: the last
  picture, System RAM and ARAM are the straight run's, byte for byte. It
  took 231.2 s against 207.2 s with OpenGL.

Not measured: a game played with input, a Wii or Triforce game, anti-aliasing
(a multisampled EFB is not carried across a load, as with OpenGL), anything
above 2x, and any card other than this one. The `vk:` checks in the test
script run on lavapipe, which is not a graphics card.

## 2026-10-14: the default bindings name keys Chimera sends

The Triforce panel's Coin and Service were on D5 and D9; they are on Number5
and Number9. Chimera hands a key to the bindings under one name: the name Chimera gives it ("Number1", "Enter", "Backtick",
"KeypadAdd") or else its own name ("Up"); and unless told otherwise it
reads the left and right Shift, Ctrl and Alt as one key each, "Shift", "Ctrl"
and "Alt". A default binding to
another name never fired, so those controls shipped unbound on the keyboard.
Checked on a virtual X display: with 1, Return, left Shift and Up held, Chimera reports
Number1, Enter, Shift and Up. Left and right names stay beside the merged one,
for a setup with the merging off.

## A game on several discs (2026-10-15, chimera#286)

The owner decided that a Dolphin project takes several discs, with the
controls the other cores with discs have (user-decided, 2026-10-15). The
Game slot takes up to eight files; the first is the one booted. After the
four pads, the GameCube and the Wii have three more controls: Previous Disc
and Next Disc move a selector over the project's discs and touch nothing,
and Disc Swap is the lid, up for as long as it is held and closing on the
selected disc, or on the next one when the selector was not moved. It is
DuckStation's design (its `machine-console.inc`), the same everywhere a
movie changes discs.

Up, the driver asks Dolphin's drive to eject (`EjectDisc`, as its own
"Eject Disc" does); released, it opens the selected file and puts it in
(`SetDisc`, which Dolphin's own change of disc ends with). A file that is no
disc leaves the lid up and says so. The selector, the lid and which disc is
in live in the driver's memory, so a savestate carries them. The selector
is a control only when the project has more than one disc, and the lid only
when it booted a disc (not a .dol, .elf or .wad): a project with one disc
gets one more column in its movie, Disc Swap, and a movie made before
reads it as released. Their keys out of the box are [ and ] for the
selector and \ for the lid, which nothing else in Chimera uses.

Measured on Pro Rally 2002, the one GameCube disc here, as both discs: the
lid up from frame 200 to 260 gives another machine at frame 400 than no
change, the same natively, in the sandbox and with a state around every
frame; a second file that is no disc gives a third one. No game on two
discs was played, and Dolphin's own automatic change of disc (when a game
stops the drive) is not used.

## The Wii's controllers (2026-10-15, chimera#285)

The owner decided which Wii controllers a project can use (user-decided,
2026-10-15): a port holds a Wii Remote, a Wii Remote with a Nunchuk, or a
Wii Remote with a Classic Controller, as well as a GameCube controller or
nothing; with buttons, sticks, the pointer as a pair of axes, and shake and
tilt as simple controls; no free motion and no MotionPlus.

- **One wire for every device.** On a Wii a port is the GameCube
  controller's twelve buttons and six axes, then 1, 2, Plus, Minus, Home,
  Shake, C, ZL and ZR, and Pointer X and Y, Tilt X and Y - 21 buttons and
  10 axes, and a name means the same on each device: A is the Wii Remote's
  A, the Classic's a or the GameCube's A, the main stick is the Nunchuk's
  or the Classic's left stick. The Wii machine's controller is called "Wii
  Controllers" now; a movie made before names the same twelve buttons and
  six axes, and reads the new columns as released. A GameCube project
  keeps its own layout. Which columns a port has follows its device.
- **How the values reach Dolphin.** Each Wii port has an emulated Wii
  Remote whose extension is set from the port setting, and the movie is its
  input through the input override Dolphin's own TAS input uses. Buttons,
  sticks, triggers and the pointer already honoured it; tilt and shake did
  not, so patch 0030 lets them (their state is read through the override,
  as a stick's is). Pointer X and Y are -32768 to 32767 across the screen
  and down it, so the mouse drives them out of the box; Shake shakes along
  all three axes at once; Tilt X is right and Tilt Y forward.
- With a Classic Controller the port's buttons are the Classic's, and the
  Wii Remote's own are not driven. A GameCube game refuses a Wii
  controller. A Wii Remote is polled 200 times a second whether the game
  reads it or not, so a frame with a Wii Remote in port 1 is never counted
  as lag.

Measured on Mortal Kombat: Armageddon (the one Wii disc here), 600 frames:
a Wii Remote, one with a Nunchuk and one with a Classic Controller are each
another machine than a GameCube controller; A, the Nunchuk's C and stick,
the Classic's a, the pointer, Shake and the tilt each change the machine;
native and sandbox agree, and a state saved and loaded around every frame
changes nothing. Not tried: playing a game that needs the pointer or a
gesture, the Classic's analog triggers, and more than one Wii Remote.

## Lag frames are frames with no new picture (user-decided, 2026-10-16, chimera#292)

The core reported a lag frame when the first controller was not read during
the frame. On a GameCube that almost never happens: once a game turns on the
serial chip's polling, the chip reads the controllers by itself every field,
whether the game looks at the answer or not. So the piano roll showed no lag
at all, which was the complaint.

Decided by the owner: a setting, Lag Frames, with "No new picture"
(`picture`, the default) and "Controller not read" (`controller`, the old
meaning). A frame has a new picture when the game copied its drawing to the
XFB, the buffer the screen shows, during the frame. Dolphin announces every
such copy as `after_frame_event` (`BPStructs.cpp`, the XFB branch of the
copy command, the only place it is triggered); the driver registers on it
and clears the flag before each frame. Every renderer goes through that
command, and with one CPU thread it runs inside the frame, so the count is
the same on every computer. Neither choice changes the machine: Pro Rally
2002 over 1200 frames has the same RAM, picture and sound under both, with
754 lag frames under "picture" (its loading, then every other frame at 30
pictures a second) and 0 under "controller". The labels use the new
`optionLabels` package field (chimera#293); an older Chimera shows the
values themselves.

The reporter pointed at BizHawk's Dolphin fork, whose "GPU Lag Frames"
setting marks a frame in which no new frame was presented. The idea is the
same; its code was not read or used.

## The GL rebuild after a load no longer leans on the old context (2026-10-19)

Chimera is to give a core a fresh GL context with every load that moves the
context id (owner's decision, 2026-10-19, as the Vulkan bridge already does):
the old context destroyed with every object in it. Until now the old context
lived on, and Dolphin's GL rebuild after a load leaned on it in six places.
Each worked only because something of the old context was still there.
Chimera's `CHIMERA_GL_STALE=1` (a name of the old context still used) found
the first four; comparing the GL state at the first draw after a load, with
the old context and with a fresh one, found the last two.

- The texture cache's own textures (the framebuffer an EFB copy to RAM is
  encoded in, its texture, and the decoding texture) were never made again:
  every EFB copy to RAM after a load drew into nothing. The GL rebuild now
  calls `ChimeraUtilityTextures(true)`, as the Vulkan rebuild does.
- The EFB's own pipelines were compiled before the shader cache's
  `Reload()`, so they were linked from the shader cache's old shaders. They
  come after it now, as at start-up and in the Vulkan rebuild.
- The context's own settings, made once at start-up, were not made again:
  `glClipControl`, depth clamp and the clip distances, primitive restart,
  program point size, the unpack alignment and the scissor test.
- The native vertex formats were freed (`ChimeraClearAndForget`) while the
  pipelines the shader cache makes again from their uids still pointed at
  them; a draw then bound whatever vertex array number the freed memory held.
  The formats are now kept, and each makes its own vertex array again on the
  new stream buffers (`ChimeraRemakeFormats`, `GLVertexFormat::ChimeraRemake`).
  This one is a use of freed memory under any Chimera.
- The uniform buffer is new after the rebuild, but nothing said the
  constants had to go up again, and uniform block 3 (bound only by utility
  draws and custom constants, declared by every shader) had nothing bound.
  The rebuild now does what a utility draw does (`UploadUtilityUniforms`):
  every block gets a range of the new buffer, and the constants are marked to
  go up.
- The viewport, the depth range and the scissor box were not set again. The
  renderer sets them only when the machine changes them, and a fresh context
  has a 0x0 viewport: every draw of the first frame after a load was clipped
  away (Swiss's second frame after a load drawn in part), and in Pro Rally
  the default depth range made 15 pixels of the race differ for as long as
  the game kept its viewport. The rebuild now sets them from the machine's
  registers (`BPFunctions::SetScissorAndViewport`), as the Vulkan rebuild
  does.

Patch 0031. Measured with a fresh context per load (a Chimera build not yet
published) and with the old context kept (today's Chimera): the gate 25 ok,
0 failed, 9 skipped, its picture-after-load leg 6 of 6 frames exact at 1x and
2x; on the GTX 1060, Pro Rally 2002 rewound 8 times from 7800 to 7500 ends
with System RAM, ARAM and the picture the same as a straight run, and the GPU
holds 122 MB less with the fresh context.

## A state loaded by a new process (chimera#367, 2026-10-24)

Mario Kart Arcade GP's grey "Please call an attendant" screen drew black,
with only its white text, the first time its project was opened again, and
stayed that way. Opening a project again reads its greenzone back from disk
into a new Chimera, so the machine comes back from a state another process
took.

- On every load the engine gives the core a fresh GL context and takes again
  every GL name the core holds, so that a new object cannot get a number the
  restored machine still uses. It knows those names by watching the core make
  and delete them, so a new process knows only the names made since it
  started, and none of the restored machine's.
- The rebuild remade each vertex format's vertex array and deleted the old
  array by its old name. In the new process the old name of one format was
  the new array of a format remade just before it: in Mario Kart's case the
  arrays of two formats with vertex colours were deleted, and those formats
  drew through arrays that were gone, their colours read as black. The grey
  screen is a flat quad with vertex colours.
- Patch 0032 leaves the old name alone. In the fresh context it names nothing
  of the core's, and it goes with the context.

How it was found: loaded in the same process the frames after a load were
exact (settle-probe, 20 of 20); loaded by a new process frame 2001 was
already black. The software renderer did not show it, and printing each
format's old and new array names in the rebuild showed the collision.

Measured: the reporter's project, the state of frame 2000 loaded by a new
process, frames 2001 and 2030 are grey as in the straight run, on the GTX
1060 through Mesa's D3D12 driver (WSL). The new gate leg
gl:load-in-new-process does the same with swiss on llvmpipe: frame 101
drawn by a new process from the state of frame 100 equals the straight run's
frame 101; with the published Development build bdca76c8 it does not.

Not fixed here: the engine reserves only the names it saw made, so any other
GL core whose rebuild deletes objects by their names from before the load
can meet the same collision when a project is opened again. That is put to
the owner (chimera#367).

## The GL names a state holds (chimera#367, 2026-10-24)

Built against miniBox 96762cf and later, whose generated GL wrappers keep
the highest name of each kind the driver has given the guest in the guest's
own memory, so every state holds it. After a load Chimera keeps every number
up to those marks from new objects, which covers a state taken by another
process too, such as a project opened again with its greenzone read back
from disk. Before, a rebuild deleting an object by its old number could
delete one it had just made (Dolphin's vertex arrays drew a grey screen
black). Nothing in this core's own code changed: its build generates the
wrappers from miniBox, so this note is the commit that rebuilds it. A test
runner's host half answers the new opcode with nothing (miniBox b7bc1a2).

## Port 1 defaults to a Wii Remote on a Wii (user-decided, 2026-11-29, chimera#675)

A Wii game started with the settings left alone had a GameCube controller
on port 1, so a game that wants a Wii Remote (New Super Mario Bros. Wii)
saw no controller and the Wii Remote buttons in the controller window did
nothing. Port 1 now has a new first choice, "auto", and it is the default:
a GameCube controller on a GameCube and Wii Remote 1 on a Wii. The other
choices are unchanged, so a project that names a device keeps it.

A Wii project made before this change with port 1 left at its default now
starts with a Wii Remote there instead of a GameCube controller, so a movie
recorded with GameCube buttons in such a project no longer plays the same.
GameCube projects are not changed.

The native test driver (run-native) takes the same default, so its runs
still match the sandbox's. The test script has a new check: a Wii disc run
with no port setting is the same machine as one with port 1 set to
"wii-remote".

## The picture size is in no savestate (Chimera's turbo states check, 2026-12-12)

Chimera's Turbo seek runs frames without drawing them and stores savestates
on the way. Each must be the same bytes as a state stored after the same
frames drawn, and Chimera's runner now checks that
(`chimera-run --check-turbo-states`, a run of the movie drawn and one not
drawn, from the same loaded state, compared byte for byte).

On the published package (nightly 2026-11-30) it found one difference:
`g_vh`, the picture height that `GetVideoBgra` stores for `GetVideoHeight`
to hand out. Chimera asks for the picture only on frames it draws, so on
an undrawn frame the height was the one from the last frame drawn. With
swiss and the software renderer, 2 bytes differed at frames 200, 400 and
600; game memory (System RAM, ARAM, L1 cache) did not. `g_vw`, `g_vh` and
`g_an` now live in invisible memory, which is in no savestate. Nothing in
the machine reads them: they are only what the getters hand out, and
Chimera reads them right after the picture.

The frontend test script has a new test, "turbo-states": swiss on the
software renderer, states at frames 60 and 120 checked. It runs on the
software renderer because with the GPU every state load makes the
renderer's GL objects again (Chimera renews the GL context on a load), so
two runs that each start from a load differ in those objects whether they
draw or not; that is not a Turbo difference.

## The GPU context id is in no savestate (Chimera's turbo states check on the GPU, 2026-12-12)

After every load Chimera gives a core that draws on the card a new context,
with a new id (`chimera_gl_context_id`, and for Vulkan the device's). The
OpenGL and Vulkan backends each keep the id their objects were made on
(`s_chimera_saved_context` in `OGLGfx.cpp` and `VKGfx.cpp`), to see when a
load has taken those objects away. Kept in a state, that id made two loads of
one state store different bytes, and Chimera's turbo states check, which
compares states stored after two loads, could not pass on the GPU. Chimera's
owner decided (2026-12-11) that every core that draws on the card keeps the
id out of its states; patch 0033 puts both variables in invisible memory
(the guest's `.ldata.invis` section, miniBox's `ECL_INVISIBLE`). After a
load in the same process the variable still holds the id from before the
load, which is never the new one, so the backend still makes its objects
again; in a fresh process it holds 0 or that process's own id, and the load
flag is set. A state stored after a load and before the next frame is still
told apart: the id there is the old one.

Measured with Chimera 99aae0d5 (the bridge gives the same GL names and
Vulkan handles after every load of one state), swiss, a movie of 120 frames
with nothing pressed, `chimera-run --gpu --check-turbo-states 60,120`, on
llvmpipe and lavapipe (Mesa 25.2.8, software; no real card):

- opengl-hw, package from main: differs, 72 bytes in 5 places
  (`s_chimera_saved_context` and four of 121 bytes); with patch 0033: 74
  bytes in 7 places, none of them the id.
- vulkan-hw, package from main: differs, 11 bytes in 2 places
  (`s_chimera_saved_context` and 3 bytes); with patch 0033: 3 bytes in 1
  place.

What is left is not Turbo's: with a copy of `chimera-run` that also compares
two drawn runs, every place but one 3-byte one differs between two drawn
runs as well (that one is of the same kind as two that do). The four places
of 121 bytes, and the 3-byte places on OpenGL, are GL fences Dolphin keeps
in its memory (the stream buffers' and the staging textures'). A fence's
number is one Chimera's GPU bridge makes from a slot and a count its process
keeps (`syncName`, `gl_bridge.cpp`), so it depends on what the process did
before the load, not on the state loaded. On Vulkan the one place is a
number in memory beside the Vulkan function table (8 bytes, of which 3
differ), also different between two drawn runs; what it is was not found.
So the frontend gate still checks only the software renderer; a `--gpu`
check can be added when the bridge gives fences the same numbers after each
load of one state, which is Chimera's to decide. (Chimera did, and the
Vulkan check passes since: see "The turbo states check on Vulkan" below.)

The rewind against a straight run (Chimera's docs/porting-a-core.md), with
patch 0033, opengl-hw and vulkan-hw, 120 frames: System RAM and the picture
after frame 120 are the same in a straight run, with a state every 50
frames, with one rewind to frame 60, and from the state after frame 60
loaded in a fresh process. (Measured first, the fresh process seemed to
differ in 19,561 bytes of System RAM, on the software renderer too: the
measurement ran one frame too many, because a state saved at frame 60 is
the machine after 61 frames.)

Tests with patch 0033 (jaffanator01, Chimera 99aae0d5, llvmpipe and
lavapipe): run-gate.sh 26 passed, 0 failed, 9 skipped (no disc), with the
legs that load a state on the GPU among those passed (a restore at frame 0
and frame 2 rebuilds the GL objects; a state loaded by a new process draws
the next frame as the straight run did; six frames drawn right after a load
are the same pictures, OpenGL and Vulkan, 1x and 2x); run-frontend.sh 3
passed, 0 failed, 3 skipped (no commercial disc); Chimera's test-packages
0 failed.

## The turbo states check on Vulkan (2026-12-12)

Chimera 414da0c9 (miniBox 133ea2c6) keeps more of the host process out of
the guest's memory: the GL fence names are counted from a mark the guest
keeps, and the Vulkan bridge writes again, member by member over zeros, the
structures the driver fills in (lavapipe left host addresses in their
padding) and answers `VK_EXT_memory_budget` with the guest's own figures.
This core makes its bridge files when it is built (`waterbox/build-core.sh`
runs miniBox's generators into `waterbox/generated-gl` and
`waterbox/generated-vk`), so a build against that miniBox picks all of it
up, and nothing in this repository had to change for it.

Measured on jaffanator01 with Chimera 414da0c9, a package built from
13b102e against its miniBox, lavapipe and llvmpipe (Mesa 25.2.8, no real
card), swiss, a movie of 130 frames with nothing pressed:

- vulkan-hw, `chimera-run --gpu --check-turbo-states 60,120`: the same at
  both frames (68,823,820 and 76,278,540 bytes; 4 runs of 120 frames in
  12 s). Before, with Chimera 99aae0d5: 3 bytes in 1 place. Two runs in two
  processes, every frame drawn: the states at frames 60 and 120 are the
  same. The log shows the Vulkan backend on lavapipe and no error.
- opengl-hw, the same check: still differs, 9 bytes in 3 places at both
  frames (before: 74 bytes in 7 places, the fences among them). Two runs in
  two processes differ in 13 bytes at both frames. All of them are three
  host pointers: Dolphin's staging textures (`OGLStagingTexture`) map their
  buffers once, persistently (`GL_MAP_PERSISTENT_BIT`, for reading back, and
  for reading and writing), and keep the pointer `glMapBufferRange` gave
  them. The bridge copies a mapping into the guest's own memory only when
  it can tell when the bytes move (a map that is unmapped, or a persistent
  one written and flushed range by range); these it answers with the
  driver's pointer, which is a different address in every process. Seen
  with `CHIMERA_GL_POOL_TRACE=1`: the three pointers the bridge gave for
  `GL_PIXEL_PACK_BUFFER` (read) and `GL_PIXEL_UNPACK_BUFFER` (read and
  write) are each found once in the state at frame 60, and the bytes that
  differ are theirs. Nothing in the machine reads them, so it is not a
  desync, but the check cannot pass on OpenGL until either the staging
  textures map in a way the bridge copies, or the bridge gives such a
  mapping an address that does not depend on the process. Not changed
  here.

The frontend gate has a new test, `turbo-states:vulkan`: the check on
vulkan-hw with `--gpu`, at frames 60 and 120 of swiss. It fails when no
Vulkan device was made and says SKIP only when no Vulkan driver is
installed at all. The workflow's frontend job now installs Mesa's software
Vulkan (`libvulkan1`, `mesa-vulkan-drivers`) for it.

Tested: run-frontend.sh 4 passed, 0 failed, 3 skipped (no commercial
disc), `turbo-states:vulkan` among the passed, 240 s; with the published
package (nightly 2026-11-30) the new test fails and names
`s_chimera_saved_context` and `g_vh`. Chimera's test-packages: 0 failed.
run-gate.sh was not run: nothing it runs changed. Not proved: no real card,
only lavapipe and llvmpipe; not Windows or macOS; no commercial disc.

## A staging texture's mapping is in no savestate (Chimera's turbo states check on OpenGL, 2026-12-13)

Dolphin's OpenGL backend reads pictures back from the card, and writes them
to it, through staging textures (`OGLStagingTexture`). Each maps its buffer
once, persistently (`GL_MAP_PERSISTENT_BIT`), and keeps the pointer it got
for as long as it lives. Through Chimera's GPU bridge that pointer is the GL
driver's own: the bridge copies a mapping into the guest's own memory only
when it can tell when the bytes move, and for these mappings it cannot. So
the pointer was another address in every process, a state held it, and two
processes that played the same frames stored states 3 pointers apart.
Chimera's turbo states check, which compares two such states, could not
pass on `opengl-hw`.

Two ways out were weighed:

- Not mapping persistently. Upstream has the path (`UsePersistentStagingBuffers()`
  false, as on GLES 3.0 and macOS): a staging texture maps its buffer for
  each copy and unmaps it after. Not taken: the bridge gives such a mapping
  a copy in the guest's memory, and one left mapped when a state is stored
  is, after the state is loaded, a copy the bridge no longer knows, which
  the guest never gets back. Every copy also costs two whole-buffer copies
  across the bridge.
- Keeping the pointer out of states. Taken: patch 0034. A staging texture's
  `m_map_pointer` is now a small class (`MapPointer`,
  `AbstractStagingTexture.h`). The OpenGL backend asks it to keep the
  mapping out of states (`KeepOutOfStates`), and from then on the pointer
  lives in a table in memory no state holds (miniBox's `ECL_INVISIBLE`),
  found by the address of the member. That address is a guest address, the
  same in every run of the same frames. The other backends (Vulkan,
  software, null) keep the pointer in the object as before: on Vulkan it is
  the guest's own memory already.

The table has 4096 slots, open addressing with linear probing. A slot is
freed when the texture unmaps or is destroyed, by moving back the entries
after it (backward shift), so a lookup never stops at a hole. After a load
the OpenGL backend makes all its GL objects again (see "The GL rebuild
after a load no longer leans on the old context" above); it now empties the
table first, BEFORE it lets go of the texture cache, so the teardown of the
loaded state's textures unmaps nothing of the old context and finds nothing
another object left at the same address. If the table were ever full the
emulator stops with an error that names it rather than give a texture
another texture's mapping. After each rebuild a line on standard error says
how many mappings were forgotten, how many there are now and the most there
have been (`chimera: staging texture mappings: ...`); it is put together in
invisible memory and written with `write`, because `printf` leaves its
digits on the stack, which a state holds.

Measured on jaffanator01 with Chimera 414da0c9, llvmpipe (Mesa 25.2.8, no
real card), swiss, a movie of 130 frames with nothing pressed,
`chimera-run --gpu --check-turbo-states 60,120` on `opengl-hw`:

- package from main (cc0a3fd): differs, 9 bytes in 3 places at both frames;
  4 runs of 120 frames in 34.5 s. Two processes, every frame drawn: the
  states at frame 60 are 15 bytes apart, at frame 120 15 bytes.
- with patch 0034: the same at both frames (48,269,772 and 58,522,060
  bytes); 4 runs of 120 frames in 36.5 s. Two processes: 0 bytes apart at
  frames 60 and 120. The log shows the OpenGL backend on llvmpipe, 3
  rebuilds (3 mappings forgotten, 2 after each, 3 at most) and no alert
  but the warning every start gives (no shared context for a shader
  compiling thread).
- Speed, the same packages, three rounds each, alternating: 130 frames
  played drawn in 4.5 to 4.8 s before and 4.8 to 4.9 s after; the check's
  4 runs of 120 frames in 10.5 to 11.5 s before and 10.9 to 11.8 s after.
  (The first measurement above, 34.5 and 36.5 s, ran while the machine was
  busy with other work.) No difference to speak of: the table is looked
  into once per read or write of a staging texture, not per byte.

A stress run, with a copy of `chimera-run` that keeps a state every 20
frames and then loads 400 of them at random, each followed by two frames
drawn, then the earliest and the movie to the end (swiss, 300 frames,
`opengl-hw`): 401 rebuilds, 2 mappings after each and 3 at most, no alert,
and the machine's memory at frame 300 (System RAM, ARAM, L1 Cache) the
same as a straight run's. The whole state at frame 300 is the same, to the
byte, as that of a run that loads the earliest state once; the process's
peak memory is 1,640,012 KiB against 1,629,384 KiB (the kept states are
most of both). A run with a load differs from one with none by 8 MB of the
guest's memory, the renderer's objects made again; the machine's memory is
the same.

The same stress run on a commercial GameCube disc kept outside the
repository (Pro Rally 2002, 900 frames with nothing pressed, Internal
Resolution 2x, a state every 30 frames, 400 loads): 401 rebuilds, 2 mappings after each and
4 at most, no alert, and System RAM, ARAM and L1 Cache at frame 900 the
same as a straight run's. Against the run that loads once, the state at
frame 900 differs in 32 bytes in 3 places: musl's allocator's bins (`mal`)
and two blocks on the heap. The package from main differs from its
one-load run in the same 3 places (and in the pointers); so that is not
this change. It was not looked into further.

The frontend gate has a new test, `turbo-states:opengl`: the check on
`opengl-hw` with `--gpu`, at frames 60 and 120 of swiss. It fails when no GL
context reached the OpenGL backend, and when the renderer stopped on an
alert. Broken on purpose (the OpenGL backend no longer asks to keep its
mapping out of states), the test fails and names the three places:
`turbo-states:opengl FAIL 0 of 2 the same; differs: 0x36f036773b9, 3 bytes,
...`, and two processes store states 15 bytes apart at frames 60 and 120.
With `CHIMERA_NO_GPU=1` it fails as `no GL context reached the OpenGL
backend: chimera gl: refused by CHIMERA_NO_GPU`. The alert branch was not
seen to fail: no renderer stopped in any run here.

Tested (jaffanator01, Chimera 414da0c9, llvmpipe and lavapipe): run-frontend.sh
5 passed, 0 failed, 3 skipped (no commercial disc), `turbo-states:opengl`
among the passed; run-gate.sh 26 passed, 0 failed, 9 skipped (no disc),
the GL legs that load a state among the passed, with 2 mappings after each
rebuild and 4 at most; Chimera's test-packages 0 failed. Not proved: no
real card, only llvmpipe; not Windows or macOS; a full table was never
made on purpose (it would need another build); the stress runs on swiss
and one GameCube disc only.

## The stress run's 32 bytes were not seen again (2026-12-13)

On 2026-12-12, in the stress run made for the section above (Pro Rally
2002, 900 frames with nothing pressed, Internal Resolution 2x, a state
every 30 frames, 400 loads at random, each followed by two frames drawn,
then the earliest state and the movie to the end), the state at frame 900
differed from that of a run with one load in 32 bytes in 3 places: musl's
allocator's bins (`mal`) and two blocks on the heap. The package from
before 5a7ac38 differed in the same 3 places. A load puts back all of the
guest's memory that a state holds, so a difference like this could only
come from what a state does not hold (the guest's invisible memory, the
host's side of Chimera's GPU bridge) or from timing.

**Not reproduced.** The same method was run again with a new copy of
`chimera-run` that does the loop: a state kept at frame 0 and every 30
frames, loads at random with a fixed seed, two frames drawn after each,
then the earliest state, the movie to frame 900, and the state at frame
900 written out. The package was 5a7ac38 built in chimera-dev (sha1
690714feadbd41b44743802fbe72036e79c82a4b), Chimera the shared build at
414da0c9, `opengl-hw` with `--gpu` on llvmpipe, on jaffanator01. Each
run's state at frame 900 was compared with that of a run with one load,
with `cmp` and with Chimera's state difference, which names every place
that differs. Six runs of 400 loads:

| States kept from | Seed | Computer | State at frame 900 | Rebuilds | Bytes apart |
|---|---|---|---|---|---|
| frame 0 | 7 | idle | 79,763,948 bytes | 401 | 0 |
| frame 0 | 1 | idle | 79,763,948 bytes | 401 | 0 |
| frame 0 | 2 | idle | 79,763,948 bytes | 401 | 0 |
| frame 0 | 3 | idle | 79,763,948 bytes | 401 | 0 |
| frame 30 (none at 0) | 7 | idle | 84,953,580 bytes | 401 | 0 |
| frame 0 | 4 | busy | 79,763,948 bytes | 401 | 0 |

"Rebuilds" are the renderer's GL objects made again after a load: one per
load, and one for the last load of the earliest state. "Busy" is the run
held to 4 processor cores with 8 endless loops on the same 4; it took 724 s
against 247 to 305 s for the idle runs whose times were kept. The run from frame 30 was compared with its own
one-load run. Four more one-load runs were the same bytes as the first:
one repeated as it was, one with llvmpipe drawing on the calling thread
(`LP_NUM_THREADS=0`), one with 2 drawing threads (`LP_NUM_THREADS=2`), and
one on the 4 busy cores. In the first run of 400 loads every rebuild
printed the same line, "staging texture mappings: 3 of the old context
forgotten, 2 now, 4 at most", and no run raised an alert but the warning
every start gives (no shared context for compiling shaders).

**Ruled out:**

- The GL context ids that the rebuild names in its warning (`WARN_LOG_FMT`
  in `OGLGfx.cpp`). Dolphin formats a log line only when its type is on;
  the types are off and the core logs at LINFO, so the line is never made
  and nothing of it reaches the heap.
- The GPU bridge's copies of mapped buffers in the guest's memory: the
  bridge drops them when a load brings a new GL context.
- llvmpipe's drawing threads and a busy computer: the runs above with 0
  and 2 threads and on busy cores gave the same bytes.

Not looked at: a real graphics card, Vulkan, and the package from before
5a7ac38 (the earlier run had it show the same 3 places).

**What could not be done.** The earlier copy of `chimera-run` and the
states it wrote no longer exist: its folder was removed once 5a7ac38 was
pushed. So the 3 places could not be looked at again, and the two copies
could not be compared. A difference between the two copies, or in what
else the computer was doing, is the likeliest cause left; that was not
shown. The copy used here is not kept either.


## A Wii Remote held sideways, and a channel's other .wad files (chimera#820, 2026-12-13)

Issue 820: Mega Man 9, a WiiWare game, with its downloadable content (DLC)
as a second .wad in the project's Game slot. Its directions were wrong and
its DLC was not there. Both changes below are the contributor's choice
(chimera#820), not the owner's; the owner reviews them.

**A Wii Remote held sideways.** Mega Man 9 is played with the Wii Remote
held sideways, and reads its d-pad turned a quarter: the button the player
sees as up is the Wii Remote's own Right. Dolphin's emulated Wii Remote has
an option for this, "Sideways Wii Remote" (`WiimoteEmu.cpp`: with it the
d-pad's Up, Down, Left and Right give the Wii Remote's Right, Left, Up and
Down, and the remote's orientation, so its tilt, turns a quarter too). The
core never set it. The port settings have a new value,
`wii-remote-sideways`: the same Wii Remote with that option on. Its movie
columns are those of `wii-remote`, and Up in the movie is up as the player
sees it. `auto` and every other value are unchanged, and the option is set
off on every other Wii Remote, which is Dolphin's default, so a project made
before is the same machine (measured below against the published package).
The help texts of the four port settings say so in the 26 languages; the
values have no labels of their own (none of the port values has one), so
none was added.

**A channel's other .wad files.** When the first file of the Game slot is a
.wad, Dolphin installs it into the Wii's NAND for the session and starts it.
The slot's further files were taken as discs to swap, and a program that is
no disc has none, so they were not used at all. A game's DLC is a title of
its own (type 00010005), which the game finds only in the NAND. Now, when a
.wad is started, the slot's other .wad files are installed into the NAND
first, in the slot's order, each the way Dolphin's own Tools > Install WAD
does it (`WiiUtils::InstallWAD` through an IOS of its own, a permanent
install, which also writes the two Wii Shop log files Mega Man 9 looks for
before it loads DLC). Then the started .wad is installed and launched as
before. This is all before the machine is built, the NAND is the core's
memory (`ram-nand.cpp`), so the titles are in every state from the first
one. After the boot the driver asks the machine's own ES for each title's
ticket and contents and logs what it found; a title it cannot find, a file
Dolphin cannot read as a .wad, or a failed install is a load error with its
own text. Dolphin reads a .wad that is cut short as zeros past its end and
would install that as title 0, so a .wad must hold a title and every byte
of its contents to be installed. A project with one .wad installs nothing
more. A further file that is no .wad is still not used, as before; it is
now said in the log. A .wad after a disc is still a disc to swap (as
before: the lid stays up on it); only a started .wad installs the others.

The core gate makes its own two titles, so nothing is committed:
`run-native --make-wad` writes a .wad from files, each one content, the
title key encrypted with the Wii's common key that Dolphin's IOSC holds, and
the whole signed with zeros, as Dolphin's Install WAD accepts. One is a
channel whose content is a Wii program of three instructions the test
script writes; the other a title of type 00010005 with two contents.

**Tested** (jaffanator01, chimera-dev container, the core's gate script
with the local Mortal Kombat Armageddon, Cruise Party and Pro Rally 2002;
none of them is in the repository):

- sideways leg: the gate's Wii program, booted with `--frames 0`, and
  Dolphin's emulated Wii Remote asked what it reports with each direction
  held. Upright: Up 0008, Down 0004, Left 0001, Right 0002 (Dolphin's own
  bits). Sideways: Up 0002 (Right), Down 0001 (Left), Left 0008 (Up),
  Right 0004 (Down). The sandbox takes `wii-remote-sideways` and refuses
  `wii-remote-upside-down` as a bad setting. With the option's `SetValue`
  taken out of the driver, the leg fails: the sideways Wii Remote reported
  the upright bits.
- wads leg: the content's ticket and 2 of 2 contents are found by ES after
  the boot, natively and in the sandbox. With `InstallOtherWads` made to
  return at once, the leg fails ("natively the content is not in the NAND
  after the boot"). The first run of the leg also failed on a .wad cut to
  its first 1000 bytes, which Dolphin installed as title 0 (the check
  above was added for it).
- the Wii controllers leg (MK Armageddon) has two more cases,
  `wii-remote-sideways` alone and with Up held: native == sandbox, and Up
  held changes the run.
- wad+content leg: Cruise Party with the gate's content .wad after it,
  300 frames: native == sandbox == a state saved and loaded around every
  frame, and ES finds the content after the boot.
- Existing projects are the same machine: the published package (nightly
  2026-12-13, f7912a93) and this one, each `core.wbx` run by the same
  `run-wbx`, RAM, picture, sound and lag compared every frame, with
  presses on several columns, were the same in all 8 runs: the swiss
  homebrew program with one GameCube controller and with two (600 frames
  each), MK Armageddon with `port1` at `auto`, `wii-remote`,
  `wii-remote-nunchuk`, `classic-controller` and `gc-controller` (900
  frames each, with some of the Wii Remote's and the Nunchuk's axes
  moved too), and Cruise Party alone (900 frames). This was measured on
  the build before the check for a cut-short .wad was added; that check
  runs only when a .wad is started with other .wad files after it.

**Is a Wii Remote's press later than a GameCube controller's?** The issue
also said the Wii Remote felt late. Mega Man 9 is not here, so MK
Armageddon was used, natively: a press of A or of Start, held 3 frames, at
frame P, with a GameCube controller and with a Wii Remote, each against a
run of its own with nothing pressed. With both controllers, Start at
frames 2000, 2100, 2150 and 2210 changes the RAM in the frame it is
pressed and the picture 56 frames later, for both alike. Before frame 1800
the game does not read the GameCube controller at all (no change); a Wii
Remote's A at frame 600 changes the RAM at once and the picture 3 frames
later. So in this game neither reaches the game later, and the core's
input timing is not changed. Not measured: Mega Man 9 itself, and whether
the wrong directions (above) are what felt late.

**The 64 GiB the log asks for.** The issue's miniBox log shows `[mmap]
65536 MiB wanted; arena 2560 MiB` refused, four times. It is Dolphin's
JIT: `JitBaseBlockCache::Init` reserves a 64 GiB table of entry points
(`FAST_BLOCK_MAP_SIZE`, `Config::MAIN_LARGE_ENTRY_POINTS_MAP`, on by
default) for the `jit` and `cached-interpreter` CPU cores (`interpreter`
asks for nothing: measured, one refused request per start with the first
two, none with the third). Dolphin handles the refusal: the table stays
unmade, and the JIT looks blocks up in its small table of 64K entries
instead, with the dispatcher that goes with it. So it costs nothing to the
machine, which is the same either way (the gate's native == sandbox legs),
only a little speed; outside the sandbox the 64 GiB reservation succeeds,
so the native runner uses the large table. It is a log line, not a fault,
and the core is not changed for it.

To see what the large table is worth, a native runner with it turned on
and off by a variable ran MK Armageddon for 1800 frames twice each way
(the JIT, nothing pressed): off 263.8 s and 197.8 s, on 209.3 s and
252.0 s, the same machine at frame 1800 every time. The computer was
busy with other work (a load near 130), so the difference, if any, is
smaller than the noise; it was not measured on a quiet computer or in
the sandbox. Turning the table off in the core
(`MAIN_LARGE_ENTRY_POINTS_MAP` in its config layer) would only end the
log line; that is left for the owner to decide.


## Dolphin's own settings for a game reach the machine (chimera#820, 2026-12-14)

After the two fixes above, the reporter of issue 820 wrote that Mega Man 9
worked, but that the box showing the player's name did not update at once.

**What was wrong.** Dolphin keeps a list of settings for the games that need
them: `Data/Sys/GameSettings`, 1880 files at this pin, which the package
carries. For Mega Man 9 (`WR9.ini`) it sets
`SafeTextureCacheColorSamples = 512`: the texture cache looks at 512 samples
of a texture to see whether the game changed it, where Dolphin's default is
128, which misses small changes such as one more letter of a name. The
driver puts a project's nine emulation options (chimera#149) in a config
layer above that list, so that nothing undoes them. It took an option it was
not handed as "nothing chosen", and the section on those options above says
that their declared defaults are Dolphin's own, so that nothing changes for
a project that chose nothing. But Chimera hands the core every declared
option, the ones nobody chose too (the settings file holds the package's
defaults with the project's choices over them, and a new project records
every setting it shows). So the declared default `fast` (128 samples) was
pinned for every game, and overrode the list. The same happened to
`mmu: false`, which the list turns on for 32 games.

Measured on the build before this change (main at ea99b60), natively, with
two channels made by `run-native --make-wad` that hold the gate's Wii program
of three instructions and nothing of any game:

| Channel | With the package's defaults handed over | With nothing handed over (Dolphin alone) |
| --- | --- | --- |
| id WR9E, Mega Man 9's | texture cache 128 samples | 512 samples |
| id HCLE, on the list for the MMU | MMU off | MMU on |

The list has an entry for the texture cache in 355 files. Eight of them are
for a whole system each (`C.ini`, `E.ini`, `F.ini`, `J.ini`, `L.ini`,
`M.ini`, `P.ini`, `Q.ini`): every Virtual Console game of the Commodore 64,
the arcade and Neo Geo, the NES, the SNES, the Master System, the Mega
Drive, the TurboGrafx 16 and the TurboGrafx CD.

**What changed.** What a person did not choose pins nothing now:

- Texture Cache Accuracy has a new first choice, `default`, and it is the
  declared default. It pins nothing, so the game runs with Dolphin's own
  value: 128 samples, or the list's value for a game on it. `safe`, `medium`
  and `fast` pin their values as before. This is the contributor's choice,
  not the owner's.
- `default` of Anisotropic Filtering and of Texture Filtering pins nothing
  either. Before, each pinned Dolphin's value named "default", which is what
  the list's 71 entries for these two say at this pin, so no game runs
  differently today.
- Enable MMU left off pins nothing, so Dolphin's list turns the MMU on for
  the games it names. On pins it on (user-decided, 2026-12-14: asked
  whether off should mean that Dolphin decides, the owner said yes).
- The other five options (Internal Resolution, MSAA, SSAA, the widescreen
  hack, GPU texture decoding) still pin their declared defaults. The list
  has no entry for them that says anything else at this pin: 7 entries for
  MSAA, all of which mean no multisampling, and none for the other four.
- The driver says once, after the boot, what the machine got:
  `[driver] game WR9E01 runs with mmu=0 texture_cache=512`.
- The help texts of the two settings say this in the 26 languages. The
  German text of Enable MMU also said "a switched-on device is slower" for
  "On is slower", which is put right.

**What it means for a project made before.** A project on a graphics card
renderer recorded `texture_cache: fast`, and `fast` still pins 128 samples,
so it is the same machine as before, and its movie plays back as it did.
To get Dolphin's own value for the game, make a new project, or choose
`default` in the old one, which is a change of machine like any other
change of a setting. A project on the software renderer records no texture
cache, and that renderer has no texture cache to check. Every project
recorded `mmu: false`. For the 32 games Dolphin's list turns the MMU on for,
such a project now runs with the MMU, which is the machine Dolphin itself
runs them on, and its movie may not play back as before; for every other
game nothing changes. That is what the owner decided.

**The tests.** Two were added to the core gate.

- `game list check` (`waterbox/tests/check-game-list.py`) reads the
  package's declared defaults and the list, and fails when a default would
  override an entry of the list with another value. It follows the package
  and the pin, so a new default, or a new entry in a later Dolphin, is
  caught. With the package before this change it fails in 355 places.
- `game list` makes the two channels above and boots them with the nine
  options at the defaults the package declares
  (`waterbox/tests/declared-options.py` reads them from `waterbox.config`).
  The channel with Mega Man 9's id must run with 512 samples and the one on
  the MMU list with the MMU, natively and in the sandbox. A texture cache
  the project chose (`fast`) must still win, which is what keeps a project
  made before the same machine. Swiss, which the list does not name, must
  have Dolphin's defaults.

**Measured** (2026-12-14, in a container on a Linux computer; the
`opengl-hw` renderer ran on Mesa's llvmpipe, a software OpenGL, so nothing
below is said of a real graphics card).

- What the machine runs with, read from the machine after the boot (the
  `game list` test, natively and in the sandbox): the channel with Mega Man
  9's id `mmu=0 texture_cache=512`; the channel on the MMU list
  `mmu=1 texture_cache=128`; with `texture_cache: fast` chosen, Mega Man 9's
  id `texture_cache=128`; Swiss `mmu=0 texture_cache=128`.
- Through Chimera (`chimera-run --new-project` with only the machine and the
  renderer chosen, then `--project`). With this package the project records
  `texture_cache: default`, and the channel with Mega Man 9's id runs with
  512 samples, on `opengl-hw` and on `software`; the channel on the MMU list
  runs with the MMU. A project made with the published package (the nightly
  of 2026-12-13, f7912a93, which records `texture_cache: fast` and
  `mmu: false`) and opened with this package runs Mega Man 9's id with 128
  samples, as it did, and the channel on the MMU list with the MMU.
- A project made before is the same machine. The sandbox core before this
  change (ea99b60) and after it were run with the settings such a project
  recorded, and the digests of every frame's RAM, picture, sound and lag
  compared: Swiss (software, 600 frames; `opengl-hw`, 300), Pro Rally 2002
  (`opengl-hw`, 600), Mortal Kombat: Armageddon (software and `opengl-hw`,
  600 each) and Cruise Party, a WiiWare channel (`opengl-hw`, 600). All six
  are the same, frame for frame. With `texture_cache: default` in place of
  `fast` they are the same too: none of them is on the list.
- Each new test was broken on purpose once, natively. With `default` made
  to pin 128 samples, as `fast` did, the `game list` test fails
  (`WR9E01 mmu=0 texture_cache=128`). With MMU left off pinned off, as
  before, it fails (`HCLE01 mmu=0 texture_cache=128`). With the declared
  default of `texture_cache` put back to `fast`, the `game list check`
  fails in 355 places. With the driver put back, the program built is the
  tested one byte for byte, and both tests pass.
- The core's whole test script (`waterbox/run-gate.sh`, with a GameCube
  disc, a Wii disc, a WiiWare channel and two Triforce images given): 49
  passed, 0 failed, 1 skipped (the Mario Kart Arcade GP tests, whose files
  were not given). The tests through Chimera
  (`waterbox/tests/run-frontend.sh`): 8 passed, 0 failed, 0 skipped.

**Not proved.** Mega Man 9 itself was not run: it is not among the test
content, so the name box was not seen. No game on hand is on the list for
the texture cache or for the MMU, so what was measured is the value the
machine runs with, not a game's picture. Nothing was tried on a real
graphics card, on Windows or on macOS.

**Found and left for the owner.** The driver turns on Dolphin's high-level
DSP emulation (`MAIN_DSP_HLE`) for every game, in the same layer, and
Dolphin's list turns it off in 79 files (`DSPHLE = False`: those games want
the sound processor emulated at low level). Following the list there would
change those games' machines and make them slower, so it is not changed
here. (2026-12-15: done, by Chimera's rule of that day; see the next
section.)

## The sound processor is left to Dolphin's list too (2026-12-15)

Chimera's rule since 2026-12-15 (the owner accepted it with other
recommended answers that day; Chimera's `docs/design-principles.md`, "A
declared default must not override an emulator's own settings for a
game"): a core over an emulator with settings of its own for some games
leaves those settings to the emulator unless a project chose otherwise. A
value the core forces without declaring a setting overrides the list in the
same way, and is left to the emulator too unless the run cannot be the same
every time without it; the decision named this case.

The case here was found on 2026-12-14 and left (see "Found and left for the
owner" above). The driver set `MAIN_DSP_HLE` true and `MAIN_DSP_JIT` false
for every game, and Dolphin's list turns the high-level emulation of the
sound processor off in 79 files (`[Core] DSPHLE = False`, with
`[DSP] EnableJIT = True`): 76 Neo Geo games of the Wii's Virtual Console
(ids EAx, EBx, ECx, such as EA2 Metal Slug 2) and the Game Boy Interface
program (three files). Those games run the sound processor's own code at
low level instead. Nothing new from Chimera is needed for it: the package
already carries the free replacement of the sound processor's ROM that
Dolphin ships (`Data/Sys/GC/dsp_rom.bin` and `dsp_coef.bin`).

What changed. The driver no longer sets `MAIN_DSP_HLE` or `MAIN_DSP_JIT`:
Dolphin's own defaults (high level) stand for every game the list does not
name, and the list's values for the 79. It still pins `MAIN_DSP_THREAD`
off, Dolphin's default, which no entry of the list sets: the low-level
sound processor on its own thread would not be the same every run. The
start-up line now says which the machine got, read from the running machine
(`[driver] game EA2E01 runs with mmu=0 texture_cache=0 dsp=lle`: the
texture cache of 0 samples, the safe one, is the list's too, from `E.ini`,
which every Neo Geo game of the Virtual Console reads).

A project of one of those 79 games made before this runs another machine
now (low level in place of high level), and its movie may not play back.
None of the owner's games is on the list.

Two tests. The `game list` test makes a third channel, under EA2E (Metal
Slug 2's id), and checks it runs with `dsp=lle` and the safe texture cache,
natively and in the sandbox, while the other channels and Swiss keep
`dsp=hle`. The new
`dsp:lle-game` test gives the GameCube disc of the test content the list's
entry in a copy of the package's `Sys` folder, and runs 600 frames with the
low-level sound processor: the same twice, natively, in the sandbox and with
a state saved and loaded around every frame.

**Measured.** MEASURED

**Not proved.** None of the 79 games was run: none is among the test
content. The test channel holds a homebrew program, not a Neo Geo game, and
the disc is a game the list does not name, given the entry by the test.
Nothing was tried on a real graphics card, on Windows or on macOS.

## Held OpenGL names deleted before rebuild and presenter XFB dropped (2026-12-16)

Following Chimera's rule for OpenGL cores (2026-12-15, PR #845 and miniBox
`c655054`), when Chimera's GPU bridge gives Dolphin a fresh OpenGL context
after a savestate load, restored guest memory keeps its old names up to the
highest live name of each kind until teardown deletes them. Without deleting
those stand-ins first, new objects took higher numbers every load.

- **Patch 0035** (`patches/0035-chimera-the-gl-rebuild-deletes-the-names-it-held-first.patch`):
  deletes old vertex arrays and bounding-box buffers at the top of
  `OGLGfx::ChimeraRebuildGLObjects()`, resets `g_sampler_cache` and
  `g_perf_query` before recreating them, destroys EFB pipelines
  (`FramebufferManager::DestroyShaders()`, including
  `m_efb_restore_pipeline` and `m_efb_color_resolve_pipeline`) before
  `ShaderCache::Reload()`, and removes stale-name skipping from
  `GLVertexFormat`. Reclaimed dead holes for temp shaders and deleted
  names come from miniBox `c655054`'s guest live-name bitsets.
- **Patch 0036** (`patches/0036-chimera-drop-presenter-xfb-texture-on-rebuild.patch`):
  adds `Presenter::ChimeraDropXFB()` and calls it from
  `TextureCacheBase::ChimeraLetGo()` before `m_texture_pool.clear()`.
  Releasing `g_presenter->m_xfb_entry`'s framebuffer and texture while
  tearing down prevents an evicted XFB entry held only by the presenter (such
  as under 2x internal resolution) from returning to the next device's
  texture pool and crashing `vmaDestroyImage` on a later Vulkan device
  rebuild (`vk:internal-resolution` crashed on frame 3 without this fix, and
  passed all 60 frames with 0 differences after it).

**Tested** on Linux x86-64 with Chimera (`fc46f70d` + measurement patch)
and miniBox `c655054`:

- **NVIDIA GeForce GTX 1060 6GB, 100 chained savestate loads (30 drawn
  frames each) after frame 600 on a GameCube disc:** all seven OpenGL name
  kinds stayed flat from load 1 to load 100 (`texture=32->31`, `buffer=9->9`,
  `framebuffer=11->11`, `sampler=5->4`, `query=512->512`,
  `vertexarray=8->8`, `program=46->47`; `reserveNames` mean 0.120 ms,
  max 1.050 ms). Post-load settle probe matched straight run pixels
  (0.00% difference across 20 drawn frames) and matched frames 1..4 of the
  prior published package bit-for-bit.
- **Second title (WiiWare channel, 100 chained loads after frame 600):**
  marks stayed flat once the scene settled from load 75 to load 100
  (`texture=119`, `buffer=9`, `framebuffer=11`, `sampler=14`, `query=512`,
  `vertexarray=10`, `program=57`; `reserveNames` mean 0.133 ms, max
  0.818 ms).
- **Test scripts:** `waterbox/tests/run-frontend.sh` passed 5 ok, 0 failed,
  3 skipped (`disc:frontend`, `lag:frontend`, `settings:memcard` skipped
  without commercial discs in `tests/roms-local`); `waterbox/run-gate.sh`
  passed 30 ok, 0 failed, 10 skipped (commercial disc, Wii, Triforce, F-Zero,
  MKGP, WAD, and `vk:disc-2x` checks skipped without external discs).

**Not proved.** Commercial titles were not run on Windows or macOS, and the
GTX 1060 measurements used the measurement harness around `fc46f70d`.
