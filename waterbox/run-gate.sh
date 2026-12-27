#!/bin/sh
# The dolphin core gate. Tiered like the pcsx2 gate: every leg that cannot
# run SKIPs with what it would have proven. Usage: ./run-gate.sh [frames]
#
# Tier 1 needs nothing beyond the repo (swiss is committed, GPL).
# Tier 2 needs a commercial GC disc in tests/roms-local (user-supplied).
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
frames="${1:-120}"
sys="$root/extern/dolphin/Data/Sys"
swiss="$root/tests/roms/swiss_r2092.dol"
disc="${DOLPHIN_DISC:-$root/tests/roms-local/Mortal Kombat - Deadly Alliance.iso}"
wiidisc="${DOLPHIN_WII_DISC:-$root/tests/roms-local/Dragon Ball Z - Budokai Tenkaichi 3 (USA) (Rev 1).iso}"
work="$here/tests/work"
# A game runs only in a project (Chimera, 2026-10-26): crun_game <package>
# <game> <movie> [chimera-run's options] makes one of the game and the movie,
# with any --settings and --firmware given, and runs it with the rest
# (each run under CRUN_TIMEOUT seconds when it is set).
crun_quote() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }
crun_game() {
	cg_pkg="$1" cg_game="$2" cg_movie="$3" cg_made=""
	shift 3
	cg_n=$#
	while [ "$cg_n" -gt 0 ]; do
		case "$1" in
			--settings) cg_made="$cg_made --settings $(crun_quote "$2")"; shift 2; cg_n=$((cg_n - 2)); continue ;;
			--settings=*) cg_made="$cg_made --settings $(crun_quote "${1#--settings=}")"; shift; cg_n=$((cg_n - 1)); continue ;;
			--firmware) cg_made="$cg_made --firmware $(crun_quote "$2")"; set -- "$@" "$1" "$2"; shift 2; cg_n=$((cg_n - 2)); continue ;;
			--firmware=*) cg_made="$cg_made --firmware $(crun_quote "${1#--firmware=}")"; set -- "$@" "$1"; shift; cg_n=$((cg_n - 1)); continue ;;
		esac
		set -- "$@" "$1"; shift; cg_n=$((cg_n - 1))
	done
	cg_dir="$(mktemp -d "$work/project.XXXXXX")"
	eval "timeout \"\${CRUN_TIMEOUT:-0}\" \"\$crun\" --new-project \"\$cg_dir/game.chimeraProject\" \"\$cg_pkg\" \"\$cg_game\" \"\$cg_movie\" $cg_made" \
		> "$cg_dir/make.log" 2>&1 || { echo "chimera-run: no project made: $(tail -1 "$cg_dir/make.log")" >&2; return 2; }
	timeout "${CRUN_TIMEOUT:-0}" "$crun" --project "$cg_dir/game.chimeraProject" "$cg_pkg" --files "$(dirname "$cg_game")" "$@"
}
pass=0; fail=0; skip=0

say() { printf '%s\n' "$*"; }
PASS() { say "PASS: $*"; pass=$((pass+1)); }
FAIL() { say "FAIL: $*"; fail=$((fail+1)); }
SKIP() { say "SKIP: $*"; skip=$((skip+1)); }

# bridge_answered FILE...: did the GPU bridge have a case for every opcode the
# guest sent it? gl-host.c's default arm logs and returns 0, and 0 is a
# perfectly plausible answer to nearly every question the bridge carries - so a
# guest that was answered and a guest that was shrugged at look the same, and
# two flavours that were both shrugged at compare EQUAL.
#
# That is not a worry, it is a measurement: GL_OP_CONTEXT_ID (chimera issue
# #43, the opcode that lets the renderer notice its GL objects belong to a
# context that is gone) had no case in gl-host.c for as long as the opcode
# existed, and this gate was green over it. Absent was indistinguishable from
# working (~/chimera/docs/gates.md, mode C). So no gpu leg may go green over
# that line: every one runs this first, on each flavour's stderr that went
# through gl-host.c, and the message names the opcodes.
bridge_gap=""
bridge_answered() {
	bridge_gap=""
	for f in "$@"; do
		[ -f "$f" ] || continue
		grep -q 'has no case' "$f" || continue
		bridge_gap="the GPU bridge had no case for $(grep -o 'opcode [0-9]*' "$f" | sort -u | tr '\n' ',' | sed 's/,$//; s/,/, /g') and answered 0 ($(basename "$f"))"
		return 1
	done
	return 0
}

rm -rf "$work"; mkdir -p "$work"

# ---- default bindings -----------------------------------------------------
# chimera#284: every default binding was named without its port ("A", "Main
# Stick X") while the controls are "P1 A", "P1 Main Stick X"; the frontend
# matches by exact name, so none applied. Needs nothing built.
if out="$(python3 "$here/check-keybinds.py" "$here/default_keybinds.json" "$here/waterbox.config" 2>&1)"; then
	PASS "$out"
else
	FAIL "$out"
fi

[ -x "$here/obj-native/run-native" ] || { say "run-native missing - make -f native.mk"; exit 2; }
[ -x "$here/bin/run-wbx" ] || { say "run-wbx missing - ./build-core.sh"; exit 2; }

nat() { d="$1"; shift; rm -rf "$work/$d"; "$here/obj-native/run-native" --sys "$sys" --user "$work/$d" "$@" 2>/dev/null | grep '^frame'; }
wbx() { "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" "$@" 2>/dev/null | grep '^frame'; }

# ---- tier 1: swiss ---------------------------------------------------------
# -s before every cmp. nat() and wbx() pipe through `grep '^frame'` and drop
# stderr, so a runner that dies on its first instruction leaves an EMPTY file -
# and two empty files are byte-identical. Without the -s these two legs read
# "native deterministic" and "native == sandbox" off a core that never ran.
nat n1 --frames "$frames" --report 1 "$swiss" > "$work/n1.txt"
nat n2 --frames "$frames" --report 1 "$swiss" > "$work/n2.txt"
if [ ! -s "$work/n1.txt" ]; then FAIL "native run produced no frames at all"
elif cmp -s "$work/n1.txt" "$work/n2.txt"; then PASS "native deterministic at $frames frames"
else FAIL "native deterministic at $frames frames"; fi

wbx --frames "$frames" --report 1 "$swiss" > "$work/g1.txt"
if [ ! -s "$work/g1.txt" ]; then FAIL "the sandbox run produced no frames at all"
elif cmp -s "$work/n1.txt" "$work/g1.txt"; then PASS "native == sandbox at $frames frames (ram, video, audio, lag)"
else FAIL "native == sandbox at $frames frames"; fi

if "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 60 --rewind "$swiss" 2>/dev/null | grep -q "EQUAL"; then
	PASS "rewind leg - load of a mid-run state replays identically"
else FAIL "rewind leg"; fi

wbx --frames 60 --report 1 --rerecord "$swiss" > "$work/rr.txt"
wbx --frames 60 --report 1 "$swiss" > "$work/pl.txt"
if [ -s "$work/pl.txt" ] && cmp -s "$work/rr.txt" "$work/pl.txt"; then PASS "rerecord leg - save+load around every frame changes nothing"
else FAIL "rerecord leg"; fi

nat np --frames 80 --report 1 --press 20:30:7 "$swiss" > "$work/np.txt"
head -80 "$work/n1.txt" > "$work/n80.txt"
if cmp -s "$work/np.txt" "$work/n80.txt"; then FAIL "input leg - a press left the machine unchanged"
else
	wbx --frames 80 --report 1 --press 20:30:7 "$swiss" > "$work/gp.txt"
	if cmp -s "$work/np.txt" "$work/gp.txt"; then PASS "input leg - the press reached the machine, native == sandbox"
	else FAIL "input leg - press runs differ between flavors"; fi
fi

# ---- lag frames (chimera#292) ------------------------------------------------
# "controller": the serial chip reads the pad by itself every field, so no
# frame is lag - which is why "picture" (no new picture) is the default. Swiss
# copies a picture to the XFB every field too, so it can only show that the
# setting reaches the sandbox; the disc legs below show a game's lag.
nat lc --lag-frames controller --frames "$frames" --report 1 "$swiss" > "$work/lc.txt"
if [ -s "$work/lc.txt" ] && grep -q "lag 0$" "$work/lc.txt"; then PASS "lag leg (controller) - the machine reads the pad every frame"
else FAIL "lag leg (controller) - unread frames counted"; fi
wbx --settings '{"lag_frames":"controller"}' --frames "$frames" --report 1 "$swiss" > "$work/lcg.txt"
if [ -s "$work/lcg.txt" ] && cmp -s "$work/lc.txt" "$work/lcg.txt"; then PASS "lag leg - the Lag Frames setting reaches the sandbox, native == sandbox"
else FAIL "lag leg - the sandbox run with lag_frames differs from the native one"; fi

# ---- the other cpu cores: each deterministic and flavor-equal --------------
# The default (jit) is what every leg above ran; each alternative is a
# DIFFERENT machine (instruction- vs block-granular timing), so each is
# proven on its own: native == sandbox, and a save+load round trip per
# frame changes nothing.
for core in interpreter cached-interpreter; do
	nat "cc-$core" --cpu-core "$core" --frames 120 --report 1 "$swiss" > "$work/cc-n.txt"
	wbx --settings "{\"cpu_core\":\"$core\"}" --frames 120 --report 1 "$swiss" > "$work/cc-g.txt"
	if [ -s "$work/cc-n.txt" ] && cmp -s "$work/cc-n.txt" "$work/cc-g.txt"; then PASS "cpu core '$core' - native == sandbox at 120 frames"
	else FAIL "cpu core '$core' - flavors differ"; fi
	wbx --settings "{\"cpu_core\":\"$core\"}" --frames 60 --report 1 --rerecord "$swiss" > "$work/cc-rr.txt"
	wbx --settings "{\"cpu_core\":\"$core\"}" --frames 60 --report 1 "$swiss" > "$work/cc-pl.txt"
	if [ -s "$work/cc-pl.txt" ] && cmp -s "$work/cc-rr.txt" "$work/cc-pl.txt"; then PASS "cpu core '$core' - rerecord changes nothing"
	else FAIL "cpu core '$core' - rerecord leg"; fi
done

# ---- the ports are the machine: a second pad changes it, identically -------
nat pp --ports 1100 --frames 60 --report 1 "$swiss" > "$work/pp-n.txt"
wbx --settings '{"port2":"gc-controller"}' --frames 60 --report 1 "$swiss" > "$work/pp-g.txt"
head -60 "$work/n1.txt" > "$work/n1-60.txt"
if cmp -s "$work/pp-n.txt" "$work/pp-g.txt" && ! cmp -s "$work/pp-n.txt" "$work/n1-60.txt"; then
	PASS "ports leg - a second controller is a different machine, equal across flavors"
else FAIL "ports leg"; fi

# ---- live memory card eject, reinsert and multi-card swap (chimera#886) ----
# Wires after the 4 GameCube pads (0..47) and 3 disc controls (48..50):
#   51 Prev MCA, 52 Next MCA, 53 MCA Swap, 54 Prev MCB, 55 Next MCB, 56 MCB Swap.
# Uses 3 distinct 512 KiB raw GameCube cards (cardA, cardB, cardC) and probes
# live EXI Slot A and Slot B presence and card bytes across frame-0 unplug,
# reinsert, multi-card swap, collision guard, rerecord and 3-card export.
mc="$work/mcswap"
mkdir -p "$mc" "$mc/exp"
python3 - "$mc/cardA.raw" "$mc/cardB.raw" "$mc/cardC.raw" <<'PYGC3'
import sys
size = 4 * 1024 * 8 * 16  # 4 Mbit (512 KiB, 59 blocks)
for path, tag in [(sys.argv[1], b"GC_CARD_A_SLOT01"), (sys.argv[2], b"GC_CARD_B_SLOT02"), (sys.argv[3], b"GC_CARD_C_SLOT03")]:
    d = bytearray(b"\xff" * size)
    d[0x20:0x30] = tag
    open(path, "wb").write(d)
PYGC3
# Frame 1..3: MCA unplugged (53 held); Frame 4: MCA released (reinserts cardA);
# Frame 5..6: MCA unplugged + Prev MCA (51) -> selects cardC; Frame 7: MCA released -> inserts cardC;
# Frame 8..9: MCB unplugged (56) + Next MCB (55) -> selects cardC (in slot A); Frame 10: MCB released -> collision guard keeps slot B absent;
# Frame 11: MCB unplugged + Next MCB (55) -> selects cardA; Frame 12: MCB released -> inserts cardA.
mc_press="--press 1:3:53 --press 5:2:53 --press 5:1:51 --press 8:2:56 --press 8:1:55 --press 11:1:56 --press 11:1:55"
# shellcheck disable=SC2086
"$here/obj-native/run-native" --sys "$sys" --user "$mc/u" --memcard-b --memcard-probe \
	--save "cardA.raw=$mc/cardA.raw" --save "cardB.raw=$mc/cardB.raw" --save "cardC.raw=$mc/cardC.raw" \
	--frames 13 --report 1 $mc_press "$swiss" 2> "$mc/n.err" | grep '^frame' > "$mc/n.txt"
# shellcheck disable=SC2086
"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" \
	--settings '{"memcard_a":true,"memcard_b":true,"memcard_probe":true}' \
	--save "cardA.raw=$mc/cardA.raw" --save "cardB.raw=$mc/cardB.raw" --save "cardC.raw=$mc/cardC.raw" \
	--frames 13 --report 1 $mc_press --savedata-out "$mc/exp" "$swiss" 2> "$mc/w.err" | grep '^frame' > "$mc/w.txt"
# shellcheck disable=SC2086
"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" \
	--settings '{"memcard_a":true,"memcard_b":true,"memcard_probe":true}' \
	--save "cardA.raw=$mc/cardA.raw" --save "cardB.raw=$mc/cardB.raw" --save "cardC.raw=$mc/cardC.raw" \
	--frames 13 --report 1 $mc_press --rerecord "$swiss" 2> "$mc/rr.err" | grep '^frame' > "$mc/rr.txt"
grep '^Memcard probe ' "$mc/n.err" > "$mc/p.n"
grep '^Memcard probe ' "$mc/w.err" > "$mc/p.w"
grep '^Memcard probe ' "$mc/rr.err" > "$mc/p.rr"
mc_why=""
[ -s "$mc/n.txt" ] && cmp -s "$mc/n.txt" "$mc/w.txt" || mc_why="$mc_why native!=sandbox frames;"
cmp -s "$mc/w.txt" "$mc/rr.txt" || mc_why="$mc_why rerecord frames differed;"
cmp -s "$mc/p.n" "$mc/p.w" || mc_why="$mc_why native!=sandbox probe;"
cmp -s "$mc/p.w" "$mc/p.rr" || mc_why="$mc_why rerecord probe differed;"
grep -q '^Memcard probe f=0 sA=0:0:ABSENT sB=1:524288:GC_CARD_B_SLOT02$' "$mc/p.n" || mc_why="$mc_why f=0 unplug failed;"
grep -q '^Memcard probe f=3 sA=1:524288:GC_CARD_A_SLOT01 sB=1:524288:GC_CARD_B_SLOT02$' "$mc/p.n" || mc_why="$mc_why f=3 reinsert failed;"
grep -q '^Memcard probe f=6 sA=1:524288:GC_CARD_C_SLOT03 sB=1:524288:GC_CARD_B_SLOT02$' "$mc/p.n" || mc_why="$mc_why f=6 swap-to-C failed;"
grep -q '^Memcard probe f=9 sA=1:524288:GC_CARD_C_SLOT03 sB=0:0:ABSENT$' "$mc/p.n" || mc_why="$mc_why f=9 collision guard failed;"
grep -q '^Memcard probe f=11 sA=1:524288:GC_CARD_C_SLOT03 sB=1:524288:GC_CARD_A_SLOT01$' "$mc/p.n" || mc_why="$mc_why f=11 slotB swap-to-A failed;"
if ! cmp -s "$mc/cardA.raw" "$mc/exp/cardA.raw" || ! cmp -s "$mc/cardB.raw" "$mc/exp/cardB.raw" || ! cmp -s "$mc/cardC.raw" "$mc/exp/cardC.raw"; then
	mc_why="$mc_why 3-card export mismatch;"
fi
if [ -z "$mc_why" ]; then
	PASS "memcard:swap leg - frame-0 unplug, reinsert, multi-card swap on Slots A and B, collision guard, rerecord and 3-card export: native == sandbox"
else
	FAIL "memcard:swap leg - ${mc_why# } ($(tr '\n' ';' < "$mc/p.n" | cut -c1-160))"
fi

# ---- a Wii program written here (chimera#820) --------------------------------
# Three instructions: a branch to itself, then one Dolphin reads to tell a
# Wii program from a GameCube one (mtspr HID4, r0), never run. It never sets
# up the video, so no frame of it ever ends; the legs below ask the machine
# what they need right after the boot (--frames 0).
python3 - "$work/wii.dol" <<'PYDOL'
import struct, sys
code = struct.pack(">3I", 0x48000000, 0x7C13FBA6, 0) + bytes(20)
hdr = bytearray(0x100)
struct.pack_into(">I", hdr, 0x00, 0x100)          # text 0: where it is in the file
struct.pack_into(">I", hdr, 0x48, 0x80004000)     # text 0: its address
struct.pack_into(">I", hdr, 0x90, len(code))      # text 0: its size
struct.pack_into(">I", hdr, 0xE0, 0x80004000)     # the entry point
open(sys.argv[1], "wb").write(bytes(hdr) + code)
PYDOL
# nat0 <dir> <args...>, wbx0 <args...>: boot, run no frame, keep all that was said
nat0() { d="$1"; shift; rm -rf "$work/$d"; "$here/obj-native/run-native" --sys "$sys" --user "$work/$d" --frames 0 "$@" 2>&1; }
wbx0() { "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 0 "$@" 2>&1; }

# ---- a Wii Remote held sideways (chimera#820) --------------------------------
# Mega Man 9 and other games are played with the Wii Remote sideways and read
# its d-pad turned a quarter. "wii-remote-sideways" sets Dolphin's own
# "Sideways Wii Remote" option for the port's Wii Remote: the wire's Up is
# then the Wii Remote's Right, Down its Left, Left its Up and Right its Down,
# which is up, down, left and right as the player holds it; "wii-remote"
# leaves them as they are. The native runner asks Dolphin's emulated Wii
# Remote what it reports with each direction held (Left 0001, Right 0002,
# Down 0004, Up 0008); the sandbox must take the value, and refuse one that is
# no device.
wiipad() { nat0 "$1" --machine wii --port "1=$2" --print-wii-buttons "$work/wii.dol" | sed -n 's/^wiiremote //p' | tr '\n' ' '; }
upright="$(wiipad wbu wii-remote)"
sideways="$(wiipad wbs wii-remote-sideways)"
boxside="$(wbx0 --settings '{"machine":"wii","port1":"wii-remote-sideways"}' "$work/wii.dol" | grep -o 'error\.[a-z_]*' | head -1)"
boxbad="$(wbx0 --settings '{"machine":"wii","port1":"wii-remote-upside-down"}' "$work/wii.dol" | grep -o 'error\.bad_setting' | head -1)"
if [ "$upright" != "up 0008 down 0004 left 0001 right 0002 " ]; then FAIL "sideways leg - an upright Wii Remote reports [$upright]"
elif [ "$sideways" != "up 0002 down 0001 left 0008 right 0004 " ]; then FAIL "sideways leg - a sideways Wii Remote reports [$sideways], want up 0002 down 0001 left 0008 right 0004"
elif [ -n "$boxside" ]; then FAIL "sideways leg - the sandbox refused wii-remote-sideways: $boxside"
elif [ -z "$boxbad" ]; then FAIL "sideways leg - the sandbox took a port value that is no device"
else PASS "sideways leg - held sideways, the wire's Up, Down, Left and Right are the Wii Remote's Right, Left, Up and Down, and upright they are its own; the sandbox takes the value"; fi

# ---- a channel's other .wad files go into the NAND (chimera#820) ------------
# A WiiWare game's downloadable content is a .wad of its own, which the game
# looks for in the NAND. With a .wad booted, the project's other .wad files
# are installed first, the way Dolphin's Install WAD does it. Two titles are
# made here (run-native --make-wad, encrypted as a title is, signed with
# zeros): a channel whose one content is the Wii program above, and its
# content, a title of type 00010005 with two contents. The machine's own ES
# must find the content's ticket and both contents after the boot, in both
# flavors; the channel alone must install nothing; a file in the Game slot
# that is no .wad is not used, as before; and a .wad cut short is a load
# error. Dolphin reads the bytes past a file's end as zeros, and its own
# install took the first 1000 bytes of the content as title 0 with nothing
# in it, so the driver refuses a .wad that does not hold all it declares.
head -c 3000 /dev/zero | tr '\0' 'D' > "$work/dlc-a.bin"
printf 'chimera#820 content two\n' > "$work/dlc-b.bin"
"$here/obj-native/run-native" --make-wad "$work/chan.wad" 0001000143484d54 "$work/wii.dol" > "$work/makewad.txt" 2>&1
"$here/obj-native/run-native" --make-wad "$work/dlc.wad" 0001000543484d54 "$work/dlc-a.bin" "$work/dlc-b.bin" >> "$work/makewad.txt" 2>&1
head -c 1000 "$work/dlc.wad" > "$work/broken.wad"
seen='title 0001000543484d54 (dlc.wad): ES finds its ticket and 2 of 2 content(s) after the boot'
wadn="$(nat0 wadn --machine wii --disc "$work/dlc.wad" --disc "$work/wii.dol" "$work/chan.wad")"
wadg="$(wbx0 --settings '{"machine":"wii"}' --disc "$work/dlc.wad" --disc "$work/wii.dol" "$work/chan.wad")"
wad1="$(nat0 wad1 --machine wii "$work/chan.wad")"
wadb="$(wbx0 --settings '{"machine":"wii"}' --disc "$work/broken.wad" "$work/chan.wad" | grep -o 'error\.wad_[a-z_]*' | head -1)"
if [ "$(grep -c '^made ' "$work/makewad.txt")" != 2 ]; then FAIL "wads leg - the gate's .wad files were not made: $(tail -1 "$work/makewad.txt")"
elif ! printf '%s\n' "$wadn" | grep -q "^booted paused" || ! printf '%s\n' "$wadn" | grep -qF "$seen"; then FAIL "wads leg - natively the content is not in the NAND after the boot: $(printf '%s\n' "$wadn" | grep -m1 'error\.\|init failed\|driver\] title' | cut -c1-100)"
elif ! printf '%s\n' "$wadg" | grep -qF "$seen"; then FAIL "wads leg - in the sandbox the content is not in the NAND after the boot: $(printf '%s\n' "$wadg" | grep -m1 'error\.\|driver\] title' | cut -c1-100)"
elif ! printf '%s\n' "$wadn" | grep -q "wii.dol is no .wad"; then FAIL "wads leg - a file that is no .wad was not set aside"
elif ! printf '%s\n' "$wad1" | grep -q "^booted paused" || printf '%s\n' "$wad1" | grep -q "installed .* into the NAND"; then FAIL "wads leg - the channel alone did not boot, or installed something more"
elif [ "$wadb" != "error.wad_not_read" ]; then FAIL "wads leg - a .wad cut short was not refused as unreadable (${wadb:-it booted})"
else PASS "wads leg - a content .wad beside the booted channel is in the NAND, its ticket and both contents found by ES after the boot, native and sandbox; the channel alone installs nothing; a file that is no .wad is not used; a .wad cut short is a load error"; fi

# ---- the GPU bridge: a real driver, the same bytes both flavors ------------
# The GPU is outside the sandbox and different on every machine, so this leg
# proves equality ON THIS DRIVER only - and SKIPs, not fails, where no GL
# context exists at all. Both flavours dispatch through gl-host.c here (the
# native binary installs the same dispatcher), so both stderrs are held to
# bridge_answered before the frames are compared: two runs shrugged at
# identically compare equal, and did, 60 times a run, for as long as
# GL_OP_CONTEXT_ID had no case.
rm -rf "$work/gpu-n"
"$here/obj-native/run-native" --sys "$sys" --user "$work/gpu-n" --renderer opengl \
	--frames 60 --report 1 "$swiss" 2>"$work/gpu-n.err" | grep '^frame' > "$work/gpu-n.txt"
# A host with no GL is the only thing this leg may SKIP for, and the bridge
# says so in as many words ("gpu bridge: no context (...)", run-native.cpp).
# Keying the SKIP on an EMPTY output instead - which is what this did - made
# every other way the OGL backend can produce no frames read as "this machine
# has no GPU", which is mode C: absent wearing the costume of unsupported.
if grep -q 'gpu bridge: no context' "$work/gpu-n.err"; then
	SKIP "gpu leg ($(grep -m1 'no context' "$work/gpu-n.err" | head -c 60)) - would prove the OGL backend equal across flavors on this driver"
elif ! [ -s "$work/gpu-n.txt" ]; then
	FAIL "gpu leg - the host HAS a GL context and the OGL backend still drew no frames ($(grep -v '^\s*$' "$work/gpu-n.err" | tail -1 | head -c 80))"
else
	CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" \
		--settings '{"renderer":"opengl-hw"}' --frames 60 --report 1 "$swiss" 2>"$work/gpu-g.err" | grep '^frame' > "$work/gpu-g.txt"
	if ! bridge_answered "$work/gpu-n.err" "$work/gpu-g.err"; then FAIL "gpu leg - $bridge_gap"
	elif cmp -s "$work/gpu-n.txt" "$work/gpu-g.txt"; then PASS "gpu leg - the OGL backend drew, native == sandbox on this driver, and every opcode the guest sent had a case"
	else FAIL "gpu leg - flavors differ under the GPU"; fi
fi

# ---- the emulation options a project pins (chimera#149) --------------------
# Nine settings, each a name the project spells and a knob dolphin has. Three
# proofs: every name reaches its knob (dolphin's own config, read back after
# boot - the defaults first, so a leg that reads nothing cannot pass); the
# sandbox reads every declared name (a bogus value is a load error naming it);
# and on the GPU, Internal Resolution above 1x hands out the crisp picture,
# the same bytes in both flavors.
opts_all="--set mmu=true --set widescreen_hack=true --set internal_resolution=3x --set msaa=4x --set ssaa=true --set anisotropy=16x --set texture_filtering=linear --set texture_cache=safe --set gpu_texture_decoding=true"
opts_default="options mmu=0 widescreen_hack=0 aspect_w=1.000 internal_resolution=1 msaa=1 ssaa=0 anisotropy=-1 texture_filtering=0 texture_cache=128 gpu_texture_decoding=0"
opts_want="options mmu=1 widescreen_hack=1 aspect_w=1.000 internal_resolution=3 msaa=4 ssaa=1 anisotropy=4 texture_filtering=2 texture_cache=0 gpu_texture_decoding=1"
opt_line() { d="$1"; shift; rm -rf "$work/$d"; "$here/obj-native/run-native" --sys "$sys" --user "$work/$d" --frames 2 --report 2 --print-options "$@" "$swiss" 2>/dev/null | grep '^options'; }
got_default="$(opt_line opd)"
# shellcheck disable=SC2086
got_all="$(opt_line opa $opts_all)"
if [ "$got_default" != "$opts_default" ]; then FAIL "options:config leg - the defaults are not dolphin's own: $got_default"
elif [ "$got_all" != "$opts_want" ]; then FAIL "options:config leg - a name did not reach its knob: $got_all"
else PASS "options:config leg - all nine options reach dolphin's config, and unset they are dolphin's defaults"; fi
missed=""
for key in mmu widescreen_hack internal_resolution msaa ssaa anisotropy texture_filtering texture_cache gpu_texture_decoding; do
	"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 1 --settings "{\"$key\":\"bogus\"}" "$swiss" 2>&1 \
		| grep -q "error.bad_setting[^a-z]$key[^a-z]bogus" || missed="$missed $key"
done
if [ -n "$missed" ]; then FAIL "options:names leg - the sandbox never read:$missed"
else PASS "options:names leg - the sandbox reads every declared option (a bogus value is a load error naming it)"; fi
# ---- Dolphin's own settings for a game (chimera#820) -------------------------
# Dolphin keeps a list of settings for the games that need them
# (Data/Sys/GameSettings, which the package carries): Mega Man 9 gets a
# texture cache that looks at 512 samples of a texture instead of 128, and 32
# games get the MMU. Chimera hands the core every declared option, the ones
# nobody chose too, so a declared default that pinned its value overrode the
# list for every game: Mega Man 9 ran with 128 samples and drew its name box
# late. Now the choice 'default' and MMU left off pin nothing. Two proofs.
# The list holds nothing that a declared default overrides (read from the
# package and from the list, so a new default or a new pin of Dolphin is
# caught). And on a running machine: three channels are made here with ids
# from the list and the Wii program above inside, WR9E (Mega Man 9's id),
# HCLE (a channel the list turns the MMU on for) and EA2E (Metal Slug 2 of the
# Virtual Console, which the list gives the low-level sound processor: the
# driver forced the high-level one for every game until 2026-12-15; and, as
# every Neo Geo game of the Virtual Console, the safe texture cache, 0
# samples, from E.ini). Booted
# with the nine options at the defaults the package declares, each must have
# the list's value, in both flavors; a texture cache the project did choose must still win, because
# 'fast' is what every project made before this recorded and those must stay
# the machine they were; and swiss, which the list does not name, must have
# Dolphin's defaults.
if out="$(python3 "$here/tests/check-game-list.py" "$here/waterbox.config" "$sys/GameSettings" 2>&1)"; then PASS "$out"; else FAIL "$out"; fi
"$here/obj-native/run-native" --make-wad "$work/list-tc.wad" 0001000157523945 "$work/wii.dol" > "$work/makelist.txt" 2>&1
"$here/obj-native/run-native" --make-wad "$work/list-mmu.wad" 0001000148434c45 "$work/wii.dol" >> "$work/makelist.txt" 2>&1
"$here/obj-native/run-native" --make-wad "$work/list-dsp.wad" 0001000145413245 "$work/wii.dol" >> "$work/makelist.txt" 2>&1
decl() { python3 "$here/tests/declared-options.py" "$here/waterbox.config" "$@"; }
runs_with() { sed -n 's/^\[driver\] game \([^ ]*\) runs with \(.*\)$/\1 \2/p' | head -1; }
# shellcheck disable=SC2046
gl_tc_n="$(nat0 gltn --machine wii $(decl sets) "$work/list-tc.wad" | runs_with)"
gl_tc_g="$(wbx0 --settings "$(decl json)" "$work/list-tc.wad" | runs_with)"
# shellcheck disable=SC2046
gl_mmu_n="$(nat0 glmn --machine wii $(decl sets) "$work/list-mmu.wad" | runs_with)"
gl_mmu_g="$(wbx0 --settings "$(decl json)" "$work/list-mmu.wad" | runs_with)"
# shellcheck disable=SC2046
gl_fast_n="$(nat0 glfn --machine wii $(decl sets texture_cache=fast) "$work/list-tc.wad" | runs_with)"
gl_fast_g="$(wbx0 --settings "$(decl json texture_cache=fast)" "$work/list-tc.wad" | runs_with)"
# shellcheck disable=SC2046
gl_none="$(nat0 glsn $(decl sets) "$swiss" | runs_with | cut -d' ' -f2-)"
# shellcheck disable=SC2046
gl_dsp_n="$(nat0 gldn --machine wii $(decl sets) "$work/list-dsp.wad" | runs_with)"
gl_dsp_g="$(wbx0 --settings "$(decl json)" "$work/list-dsp.wad" | runs_with)"
if [ "$(grep -c '^made ' "$work/makelist.txt")" != 3 ]; then FAIL "game list leg - the gate's .wad files were not made: $(tail -1 "$work/makelist.txt")"
elif [ "$gl_tc_n" != "WR9E01 mmu=0 texture_cache=512 dsp=hle" ]; then FAIL "game list leg - natively, a game the list gives a texture cache of 512 samples runs with [$gl_tc_n]"
elif [ "$gl_tc_g" != "$gl_tc_n" ]; then FAIL "game list leg - in the sandbox, a game the list gives a texture cache of 512 samples runs with [$gl_tc_g]"
elif [ "$gl_mmu_n" != "HCLE01 mmu=1 texture_cache=128 dsp=hle" ]; then FAIL "game list leg - natively, a game the list turns the MMU on for runs with [$gl_mmu_n]"
elif [ "$gl_mmu_g" != "$gl_mmu_n" ]; then FAIL "game list leg - in the sandbox, a game the list turns the MMU on for runs with [$gl_mmu_g]"
elif [ "$gl_fast_n" != "WR9E01 mmu=0 texture_cache=128 dsp=hle" ] || [ "$gl_fast_g" != "$gl_fast_n" ]; then FAIL "game list leg - a texture cache the project chose (fast) did not win over the list: native [$gl_fast_n], sandbox [$gl_fast_g]"
elif [ "$gl_none" != "mmu=0 texture_cache=128 dsp=hle" ]; then FAIL "game list leg - a program the list does not name runs with [$gl_none], not Dolphin's defaults"
elif [ "$gl_dsp_n" != "EA2E01 mmu=0 texture_cache=0 dsp=lle" ]; then FAIL "game list leg - natively, a game the list gives the low-level sound processor runs with [$gl_dsp_n]"
elif [ "$gl_dsp_g" != "$gl_dsp_n" ]; then FAIL "game list leg - in the sandbox, a game the list gives the low-level sound processor runs with [$gl_dsp_g]"
else PASS "game list leg - with the package's defaults, a game on Dolphin's list has the list's texture cache (512 samples), another the MMU, a third the low-level sound processor, native and sandbox; a texture cache the project chose still wins; a program not on the list has Dolphin's defaults"; fi
if grep -q 'gpu bridge: no context' "$work/gpu-n.err"; then
	SKIP "options:crisp leg (no GL context) - would prove Internal Resolution hands out the crisp picture, native == sandbox"
else
	rm -rf "$work/ir-n"
	"$here/obj-native/run-native" --sys "$sys" --user "$work/ir-n" --renderer opengl --set internal_resolution=2x \
		--frames 30 --report 1 "$swiss" 2>/dev/null | grep '^frame' > "$work/ir-n.txt"
	CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" \
		--settings '{"renderer":"opengl-hw","internal_resolution":"2x"}' --frames 30 --report 1 "$swiss" 2>/dev/null | grep '^frame' > "$work/ir-g.txt"
	size1="$(awk 'NR==30 { print $6 }' "$work/gpu-n.txt")"
	size2="$(awk 'NR==30 { print $6 }' "$work/ir-n.txt")"
	want2="$(echo "$size1" | awk -Fx '{ print $1 * 2 "x" $2 * 2 }')"
	if [ ! -s "$work/ir-n.txt" ] || ! cmp -s "$work/ir-n.txt" "$work/ir-g.txt"; then FAIL "options:crisp leg - flavors differ at 2x"
	elif [ -z "$size1" ] || [ "$size2" != "$want2" ]; then FAIL "options:crisp leg - 2x picture is $size2, want $want2 (1x is $size1)"
	else PASS "options:crisp leg - 2x hands out the crisp picture ($size1 -> $size2), native == sandbox on this driver"; fi
fi

# ---- tier 2: a commercial disc --------------------------------------------
if [ -f "$disc" ]; then
	nat d1 --frames "$frames" --report 1 "$disc" > "$work/d1.txt"
	wbx --frames "$frames" --report 1 "$disc" > "$work/dg.txt"
	if [ -s "$work/d1.txt" ] && cmp -s "$work/d1.txt" "$work/dg.txt"; then PASS "disc leg - native == sandbox at $frames frames"
	else FAIL "disc leg"; fi
	# lag frames on a game (chimera#292): a game's loading and its frames at 30
	# a second make no new picture, so "picture" (the default) counts some lag
	# and not all; "controller" counts none; and the machine is the same under
	# both - only the lag column may differ
	nat lp --frames 600 --report 1 "$disc" > "$work/lp.txt"
	nat lq --lag-frames controller --frames 600 --report 1 "$disc" > "$work/lq.txt"
	wbx --frames 600 --report 1 "$disc" > "$work/lpg.txt"
	picture_lag="$(tail -1 "$work/lp.txt" | sed -n 's/.* lag \([0-9]*\)$/\1/p')"
	if [ -z "$picture_lag" ] || [ "$picture_lag" -eq 0 ] || [ "$picture_lag" -ge 600 ]; then
		FAIL "lag leg (picture) - ${picture_lag:-no} lag frames of 600 on the disc"
	elif ! grep -q "lag 0$" "$work/lq.txt" || [ "$(tail -1 "$work/lq.txt")" != "$(tail -1 "$work/lp.txt" | sed 's/ lag [0-9]*$/ lag 0/')" ]; then
		FAIL "lag leg (picture) - the controller count is not 0, or the machine differs between the two"
	elif ! cmp -s "$work/lp.txt" "$work/lpg.txt"; then
		FAIL "lag leg (picture) - native and sandbox count differently"
	else PASS "lag leg (picture) - $picture_lag of 600 frames made no new picture, none left the pad unread, the same machine either way, native == sandbox"; fi
	# the low-level sound processor on a game (2026-12-15): Dolphin's list
	# gives it to the games that need it (DSPHLE = False, EnableJIT = True),
	# and the driver no longer forces the high-level one over the list. None
	# of those games is among the test content, so the disc is given the
	# same entry in a copy of the package's Sys folder: it must run the sound
	# processor's own code on the free replacement of its ROM, the same twice,
	# natively and in the sandbox, and with a state saved and loaded around
	# every frame.
	lsys="$work/sys-lle"; rm -rf "$lsys"; cp -r "$sys" "$lsys"
	gid="$(nat0 dl0 "$disc" | sed -n 's/^\[driver\] game \([^ ]*\) runs with .*$/\1/p' | head -1)"
	printf '\n[Core]\nDSPHLE = False\n[DSP]\nEnableJIT = True\n' >> "$lsys/GameSettings/$gid.ini"
	rm -rf "$work/dl1" "$work/dl2"
	"$here/obj-native/run-native" --sys "$lsys" --user "$work/dl1" --frames 600 --report 1 "$disc" 2> "$work/dl1.err" | grep '^frame' > "$work/dl1.txt"
	"$here/obj-native/run-native" --sys "$lsys" --user "$work/dl2" --frames 600 --report 1 "$disc" 2> /dev/null | grep '^frame' > "$work/dl2.txt"
	"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$lsys" --frames 600 --report 1 "$disc" 2> "$work/dlg.err" | grep '^frame' > "$work/dlg.txt"
	"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$lsys" --frames 600 --report 1 --rerecord "$disc" 2> /dev/null | grep '^frame' > "$work/dlr.txt"
	dl_mode="$(sed -n 's/^\[driver\] game [^ ]* runs with .* dsp=\([a-z]*\)$/\1/p' "$work/dl1.err" | head -1)/$(sed -n 's/^\[driver\] game [^ ]* runs with .* dsp=\([a-z]*\)$/\1/p' "$work/dlg.err" | head -1)"
	if [ -z "$gid" ]; then FAIL "dsp:lle-game leg - the disc's game id was not read"
	elif [ "$dl_mode" != "lle/lle" ]; then FAIL "dsp:lle-game leg - with the list's entry the disc ran with dsp=[$dl_mode], native/sandbox"
	elif [ "$(wc -l < "$work/dl1.txt")" -ne 600 ] || ! cmp -s "$work/dl1.txt" "$work/dl2.txt"; then FAIL "dsp:lle-game leg - two native runs of 600 frames differ or stopped short"
	elif ! cmp -s "$work/dl1.txt" "$work/dlg.txt"; then FAIL "dsp:lle-game leg - the sandbox differs from the native run"
	elif ! cmp -s "$work/dl1.txt" "$work/dlr.txt"; then FAIL "dsp:lle-game leg - a state around every frame changes the run"
	else PASS "dsp:lle-game leg - the disc ($gid) with the list's low-level sound processor: 600 frames, the same twice, native == sandbox, with a state around every frame too$(cmp -s "$work/dl1.txt" "$work/lp.txt" && echo ' (the same lines as with the high-level one)' || echo ' (another run than with the high-level one)')"; fi
else
	SKIP "disc leg (no commercial disc in tests/roms-local) - would prove DiscIO+DVD timing equivalence on a real game"
	SKIP "lag leg (picture) (no commercial disc) - would prove a game's frames without a new picture are counted"
	SKIP "dsp:lle-game leg (no commercial disc) - would prove a game runs the low-level sound processor the same every time, natively, in the sandbox and with states"
fi

# ---- tier 2a: a game on several discs (chimera#286) -------------------------
# The Game slot takes up to eight discs; Previous Disc, Next Disc and Disc
# Swap (buttons 48, 49 and 50, after the four pads) are the selector and the
# lid. No game on two discs is here, so the commercial disc is both discs:
# the lid held up from frame 200 to 260 and closed on the second (the
# selector untouched) must change the run - the game sees its cover open -
# the same natively and in the sandbox, and a state saved and loaded around
# every frame must change nothing. A second disc that is no disc at all must
# leave the lid up, which is another run again: the file the selector names
# is the one opened.
if [ -f "$disc" ]; then
	printf 'not a disc' > "$work/not-a-disc.iso"
	# the second disc under a name of its own, as two files in a project are
	ln -sf "$(cd "$(dirname "$disc")" && pwd)/$(basename "$disc")" "$work/second-disc.iso"
	nat ds0 --frames 400 --report 400 "$disc" > "$work/ds0.txt"
	nat ds1 --frames 400 --report 400 --disc "$work/second-disc.iso" --press 200:60:50 "$disc" > "$work/ds1.txt"
	wbx --frames 400 --report 400 --disc "$work/second-disc.iso" --press 200:60:50 "$disc" > "$work/dsg.txt"
	wbx --frames 400 --report 400 --disc "$work/second-disc.iso" --press 200:60:50 --rerecord "$disc" > "$work/dsr.txt"
	wbx --frames 400 --report 400 --disc "$work/not-a-disc.iso" --press 200:60:50 "$disc" > "$work/dsn.txt"
	if [ ! -s "$work/ds0.txt" ] || [ ! -s "$work/ds1.txt" ]; then FAIL "discs leg - a run produced no frames"
	elif cmp -s "$work/ds0.txt" "$work/ds1.txt"; then FAIL "discs leg - the lid opened and closed and the machine did not notice"
	elif ! cmp -s "$work/ds1.txt" "$work/dsg.txt"; then FAIL "discs leg - native and sandbox differ with a disc change"
	elif ! cmp -s "$work/dsg.txt" "$work/dsr.txt"; then FAIL "discs leg - a state around every frame changed a run with a disc change"
	elif [ ! -s "$work/dsn.txt" ] || cmp -s "$work/dsn.txt" "$work/dsg.txt"; then FAIL "discs leg - closing on a file that is no disc was the same as closing on the disc"
	else PASS "discs leg - Disc Swap held for 60 frames changes the run, native == sandbox == a state around every frame; a second disc that is no disc leaves the lid up"; fi
else
	SKIP "discs leg (no commercial disc in tests/roms-local, or DOLPHIN_DISC) - would prove the lid and the selector reach the drive"
fi

# ---- tier 2b: a Wii disc ---------------------------------------------------
# The other machine this core is: IOS HLE, the NAND in guest memory, the
# disc decrypted with dolphin's own keys. The rerecord leg doubles as proof
# the RAM NAND is machine state an arena snapshot captures.
if [ -f "$wiidisc" ]; then
	nat w1 --frames 60 --report 1 --machine wii "$wiidisc" > "$work/w1.txt"
	wbx --frames 60 --report 1 --settings '{"machine":"wii"}' "$wiidisc" > "$work/wg.txt"
	if [ -s "$work/w1.txt" ] && cmp -s "$work/w1.txt" "$work/wg.txt"; then PASS "wii disc leg - native == sandbox at 60 frames"
	else FAIL "wii disc leg"; fi
	wbx --frames 30 --report 1 --rerecord --settings '{"machine":"wii"}' "$wiidisc" > "$work/wrr.txt"
	wbx --frames 30 --report 1 --settings '{"machine":"wii"}' "$wiidisc" > "$work/wpl.txt"
	if [ -s "$work/wpl.txt" ] && cmp -s "$work/wrr.txt" "$work/wpl.txt"; then PASS "wii rerecord leg - the RAM NAND survives arena restores"
	else FAIL "wii rerecord leg"; fi
	# the declared machine is a gate, not a guess: a Wii image in a project
	# that says GameCube is a refusal, in both flavors
	if nat wm --frames 1 --machine gamecube "$wiidisc" > "$work/wm.txt" 2>/dev/null && [ -s "$work/wm.txt" ]; then
		FAIL "machine leg - native booted a Wii image as a GameCube"
	elif wbx --frames 1 --settings '{"machine":"gamecube"}' "$wiidisc" > "$work/wmg.txt" 2>/dev/null && [ -s "$work/wmg.txt" ]; then
		FAIL "machine leg - the sandbox booted a Wii image as a GameCube"
	else
		PASS "machine leg - a Wii image in a GameCube project is a load error"
	fi
	# the Wii's widescreen system setting (chimera#147) is part of the machine:
	# the game reads it from SYSCONF, so it must change the run, and both
	# flavors must agree on how
	nat ww --frames 120 --report 120 --machine wii --widescreen "$wiidisc" > "$work/ww.txt"
	wbx --frames 120 --report 120 --settings '{"machine":"wii","widescreen":true}' "$wiidisc" > "$work/wwg.txt"
	nat w4 --frames 120 --report 120 --machine wii "$wiidisc" > "$work/w4.txt"
	if [ ! -s "$work/ww.txt" ] || ! cmp -s "$work/ww.txt" "$work/wwg.txt"; then FAIL "widescreen leg - native vs sandbox"
	elif cmp -s "$work/ww.txt" "$work/w4.txt"; then FAIL "widescreen leg - the setting changed nothing in the machine"
	else PASS "widescreen leg - the SYSCONF setting reaches the machine, native == sandbox"; fi
	# a Wii's saves, out and back in (chimera#147). A zip for no game at all is
	# refused, and the refusal names the path this disc's saves live at; a zip
	# built for that path goes into NAND before the game runs and comes back
	# out of the export byte for byte, the same in both flavors.
	python3 - "$work" <<'PYZIP'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1] + "/nobody.zip", "w") as z:
    z.writestr("nand/title/00010000/00000000/data/x.dat", b"x")
PYZIP
	refusal="$("$here/obj-native/run-native" --sys "$sys" --user "$work/wr" --machine wii --wii-savedata "$work/nobody.zip" --frames 1 "$wiidisc" 2>&1 | grep -o 'error.save_not_this_game.*nand/title/[0-9a-f]*/[0-9a-f]*/data/')"
	boxref="$("$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 1 --settings '{"machine":"wii"}' --save nobody.zip="$work/nobody.zip" "$wiidisc" 2>&1 | grep -o 'error.save_not_this_game.*nand/title/[0-9a-f]*/[0-9a-f]*/data/')"
	if [ -z "$refusal" ] || [ "$refusal" != "$boxref" ]; then FAIL "wii save refusal leg - another game's save was not refused the same way in both flavors"
	else
		PASS "wii save refusal leg - another game's save is a load error, native == sandbox"
		# the refusal is a text key and its arguments, \037 between them;
		# the last is the folder every entry must be under
		prefix="${refusal##*$(printf '\037')}"
		python3 - "$work" "$prefix" <<'PYZIP'
import sys, zipfile
work, prefix = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(work + "/seed.zip", "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(prefix + "profile.dat", bytes((i * 7 + 3) & 255 for i in range(5000)))
    z.writestr(prefix + "sub/extra.bin", b"hello wii")
PYZIP
		rm -rf "$work/sdn" "$work/sdw" "$work/seed"; mkdir -p "$work/sdn" "$work/sdw" "$work/seed"
		(cd "$work/seed" && python3 -c "import zipfile; zipfile.ZipFile('../seed.zip').extractall('.')")
		"$here/obj-native/run-native" --sys "$sys" --user "$work/wsn" --machine wii --wii-savedata "$work/seed.zip" --frames 60 --savedata-out "$work/sdn" "$wiidisc" >/dev/null 2>&1
		"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 60 --settings '{"machine":"wii"}' --save seed.zip="$work/seed.zip" --savedata-out "$work/sdw" "$wiidisc" >/dev/null 2>&1
		if ! diff -r "$work/seed" "$work/sdn" >/dev/null; then FAIL "wii save round-trip leg - what went in is not what the export gave back"
		elif ! diff -r "$work/sdn" "$work/sdw" >/dev/null; then FAIL "wii save round-trip leg - native and sandbox export different files"
		else PASS "wii save round-trip leg - seeded into NAND, exported back byte for byte, native == sandbox"; fi
	fi

	# The Wii's controllers (chimera#285). A port holds a GameCube controller
	# or a Wii Remote - alone, with a Nunchuk or with a Classic Controller -
	# and the Wii's wire is 21 buttons a port: the GameCube's twelve, then
	# 1, 2, Plus, Minus, Home, Shake, C, ZL, ZR (12 to 20); A is 0 on all of
	# them. Each device is another machine than the GameCube controller, and
	# a press on each reaches the game, the same natively and in the sandbox;
	# a state around every frame changes nothing with a Wii Remote; and a
	# GameCube game refuses a Wii controller.
	presses="--press 300:5:IDX --press 400:5:IDX --press 500:5:IDX"
	wiictl() { # <name> <device> <button index or -> : native, sandbox, rerecorded
		p=""; [ "$3" = "-" ] || p="$(printf '%s' "$presses" | sed "s/IDX/$3/g")"
		nat "$1" --frames 600 --report 600 --machine wii --port "1=$2" $p "$wiidisc" > "$work/$1.txt"
		wbx --frames 600 --report 600 --settings "{\"machine\":\"wii\",\"port1\":\"$2\"}" $p "$wiidisc" > "$work/$1g.txt"
	}
	nat wgc --frames 600 --report 600 --machine wii --port 1=gc-controller "$wiidisc" > "$work/wgc.txt"
	wiictl wr0 wii-remote -
	# port 1 left at its default: a Wii Remote on a Wii (chimera#675)
	wbx --frames 600 --report 600 --settings '{"machine":"wii"}' "$wiidisc" > "$work/wdefg.txt"
	wiictl wra wii-remote 0
	wbx --frames 600 --report 600 --rerecord --settings '{"machine":"wii","port1":"wii-remote"}' $(printf '%s' "$presses" | sed "s/IDX/0/g") "$wiidisc" > "$work/wrar.txt"
	wiictl wn0 wii-remote-nunchuk -
	wiictl wnc wii-remote-nunchuk 18
	wiictl wc0 classic-controller -
	wiictl wca classic-controller 0
	# held sideways (chimera#820), and its Up pressed
	wiictl ws0 wii-remote-sideways -
	wiictl wsu wii-remote-sideways 6
	# the pointer (axes 6 and 7), Shake (button 17) and the tilt (axis 8)
	nat wrp --frames 600 --report 600 --machine wii --port 1=wii-remote --axis 6:20000 --axis 7:-15000 "$wiidisc" > "$work/wrp.txt"
	wbx --frames 600 --report 600 --settings '{"machine":"wii","port1":"wii-remote"}' --axis 6:20000 --axis 7:-15000 "$wiidisc" > "$work/wrpg.txt"
	nat wrs --frames 600 --report 600 --machine wii --port 1=wii-remote --press 300:30:17 "$wiidisc" > "$work/wrs.txt"
	nat wrt --frames 600 --report 600 --machine wii --port 1=wii-remote --axis 8:100 "$wiidisc" > "$work/wrt.txt"
	why=""
	for t in wrp wrs wrt; do
		cmp -s "$work/wr0.txt" "$work/$t.txt" && why="$why $t: the Wii Remote's pointer, Shake or tilt changed nothing;"
	done
	cmp -s "$work/wrp.txt" "$work/wrpg.txt" || why="$why wrp: native and sandbox differ;"
	for t in wr0 wra wn0 wnc wc0 wca ws0 wsu; do
		[ -s "$work/$t.txt" ] || why="$why $t: no frames;"
		cmp -s "$work/$t.txt" "$work/${t}g.txt" || why="$why $t: native and sandbox differ;"
	done
	cmp -s "$work/wgc.txt" "$work/wr0.txt" && why="$why a Wii Remote is the GameCube controller's machine;"
	cmp -s "$work/wr0g.txt" "$work/wdefg.txt" || why="$why a Wii project's port 1 at its default is not a Wii Remote;"
	cmp -s "$work/wr0.txt" "$work/wra.txt" && why="$why the Wii Remote's A changed nothing;"
	cmp -s "$work/wr0.txt" "$work/wn0.txt" && why="$why the Nunchuk changed nothing;"
	cmp -s "$work/wn0.txt" "$work/wnc.txt" && why="$why the Nunchuk's C changed nothing;"
	cmp -s "$work/wr0.txt" "$work/wc0.txt" && why="$why the Classic Controller changed nothing;"
	cmp -s "$work/wc0.txt" "$work/wca.txt" && why="$why the Classic Controller's a changed nothing;"
	cmp -s "$work/ws0.txt" "$work/wsu.txt" && why="$why Up on a sideways Wii Remote changed nothing;"
	cmp -s "$work/wrag.txt" "$work/wrar.txt" || why="$why a state around every frame changed a Wii Remote run;"
	gcref="$("$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 1 --settings '{"port1":"wii-remote"}' "$swiss" 2>&1 | grep -o 'error.wii_controller')"
	[ -n "$gcref" ] || why="$why a GameCube game took a Wii Remote;"
	if [ -z "$why" ]; then
		PASS "wii controllers leg - a Wii Remote, one with a Nunchuk and one with a Classic Controller are each another machine, and A, C and a, the pointer, Shake and the tilt reach the game, native == sandbox; a state around every frame changes nothing; port 1 at its default is a Wii Remote; Up on a sideways Wii Remote reaches the game; a GameCube game refuses a Wii Remote"
	else
		FAIL "wii controllers leg -$why"
	fi
else
	SKIP "wii legs (no Wii disc in tests/roms-local) - would prove IOS HLE + the in-memory NAND across flavors"
fi

# ---- tier 2d: a Triforce cabinet -------------------------------------------
# Sega's baseboard on a GameCube (chimera#148): the image carries the mark, the
# project says triforce, and the board reads the players' panels through
# Pad::GetStatus (patch 0022). DOLPHIN_TRIFORCE names an image; none ships here.
tf="${DOLPHIN_TRIFORCE:-}"
if [ -n "$tf" ] && [ -f "$tf" ]; then
	# The picture only, every 30 fields. Virtua Striker 2002's RAM and sound
	# part ways between the flavors at field 658: a buffer the game fills then
	# holds 16-bit values a few units apart, each flavor repeating itself
	# exactly. Not the JIT (the interpreter parts too), not the backend files,
	# ARAM or libm's powf; still unexplained (2026-09-26). The pictures match
	# pixel for pixel, so this leg holds the flavors to those.
	nat tf1 --frames 900 --report 30 --machine triforce "$tf" > "$work/tf1.txt"
	wbx --frames 900 --report 30 --settings '{"machine":"triforce"}' "$tf" > "$work/tfg.txt"
	awk '/^frame/ { print $2, $6, $7 }' "$work/tf1.txt" > "$work/tf1v.txt"
	awk '/^frame/ { print $2, $6, $7 }' "$work/tfg.txt" > "$work/tfgv.txt"
	if [ "$(wc -l < "$work/tf1v.txt")" -ne 30 ] || ! cmp -s "$work/tf1v.txt" "$work/tfgv.txt"; then FAIL "triforce leg - native vs sandbox picture"
	else PASS "triforce leg - the baseboard is attached and the cabinet runs, native == sandbox picture (RAM parts at 658, open)"; fi
	wbx --frames 120 --report 1 --rerecord --settings '{"machine":"triforce"}' "$tf" > "$work/tfrr.txt"
	wbx --frames 120 --report 1 --settings '{"machine":"triforce"}' "$tf" > "$work/tfpl.txt"
	if [ -s "$work/tfpl.txt" ] && cmp -s "$work/tfrr.txt" "$work/tfpl.txt"; then PASS "triforce rerecord leg - a save and reload around every frame changes nothing"
	else FAIL "triforce rerecord leg"; fi
	# the cabinet's Coin switch (panel index 6, P1 Coin, right after Start) reaches the machine
	wbx --frames 900 --report 900 --settings '{"machine":"triforce"}' --press 600:6:6 "$tf" > "$work/tfcoin.txt"
	tail -1 "$work/tfg.txt" > "$work/tfnocoin.txt"
	if [ -s "$work/tfcoin.txt" ] && ! cmp -s "$work/tfcoin.txt" "$work/tfnocoin.txt"; then PASS "triforce coin leg - the Coin switch reaches the board"
	else FAIL "triforce coin leg - a coin changed nothing"; fi
	# the declared machine is a gate: a Triforce image in a GameCube project is refused
	if wbx --frames 1 --settings '{"machine":"gamecube"}' "$tf" > "$work/tfm.txt" 2>/dev/null && [ -s "$work/tfm.txt" ]; then
		FAIL "triforce machine leg - the sandbox booted a Triforce image as a GameCube"
	else PASS "triforce machine leg - a Triforce image in a GameCube project is a load error"; fi
else
	SKIP "triforce legs (DOLPHIN_TRIFORCE not set) - would prove the baseboard, its panel and the cabinet across flavors"
fi

# ---- tier 2e: F-Zero AX, a still screen and the panel's analog controls ------
# chimera#157. DOLPHIN_FZERO names the image; none ships here. By frame 3000
# the game has sat on "Motor Initializing." and then on its handle and brake
# calibration screen, which reads the stick and both triggers.
fz="${DOLPHIN_FZERO:-}"
if [ -n "$fz" ] && [ -f "$fz" ]; then
	# A still screen used to keep one picture per frame (patch 0024): 1.1 MiB a
	# frame, and the guest ran out of memory near frame 1650. Reaching frame
	# 3000 in the box, on native's picture, is the proof.
	nat fz1 --frames 3000 --report 3000 --machine triforce "$fz" > "$work/fz1.txt"
	wbx --frames 3000 --report 3000 --settings '{"machine":"triforce"}' "$fz" > "$work/fzg.txt"
	if [ -s "$work/fzg.txt" ] && [ "$(awk '{ print $2, $6, $7 }' "$work/fz1.txt")" = "$(awk '{ print $2, $6, $7 }' "$work/fzg.txt")" ]; then
		PASS "fzero still-screen leg - 3000 frames of a still screen in the box, native's picture at the end"
	else FAIL "fzero still-screen leg - the sandbox did not reach frame 3000 on native's picture"; fi
	# A released trigger is released. The frontend sends every axis on every
	# frame, so P1's triggers (axes 4 and 5) held at 0 must leave the machine
	# exactly as never sending them does - biased like a stick, they read half
	# pressed. Held at 255, the gas moves the machine: the axis does arrive.
	wbx --frames 3000 --report 3000 --settings '{"machine":"triforce"}' --axis 4:0 --axis 5:0 "$fz" > "$work/fzrel.txt"
	wbx --frames 3000 --report 3000 --settings '{"machine":"triforce"}' --axis 5:255 "$fz" > "$work/fzgas.txt"
	if [ -s "$work/fzrel.txt" ] && cmp -s "$work/fzg.txt" "$work/fzrel.txt" && [ -s "$work/fzgas.txt" ] && ! cmp -s "$work/fzg.txt" "$work/fzgas.txt"; then
		PASS "fzero trigger leg - released triggers are the untouched machine, a pressed gas is not"
	else FAIL "fzero trigger leg - released $(cmp -s "$work/fzg.txt" "$work/fzrel.txt" && echo same || echo DIFFERENT), pressed $(cmp -s "$work/fzg.txt" "$work/fzgas.txt" && echo SAME || echo different)"; fi
else
	SKIP "fzero legs (DOLPHIN_FZERO not set) - would prove a still screen does not fill memory and a released trigger reads released"
fi

# ---- tier 2b3: Mario Kart Arcade GP, its camera and the test switch ----------
# chimera#184. DOLPHIN_MKGP names the image and DOLPHIN_SEGABOOT the Triforce's
# firmware (segaboot.gcm); neither ships here. The game looks for its
# cabinet's camera over the media board's network, finds none and stops at
# "CAMERA ERROR - please call an attendant"; pressing TEST there turns the
# camera off, and the Item button walks on to the link check and the attract
# loop. Three things used to stand in the way: the socket call ended the
# sandboxed machine outright (and the native one went looking on the host's
# network), the cabinet's backup memory was files nobody could create, and
# the emulator ignores TEST without SegaBoot, which the core could not be
# given.
mk="${DOLPHIN_MKGP:-}"
sb="${DOLPHIN_SEGABOOT:-}"
if [ -n "$mk" ] && [ -f "$mk" ] && [ -n "$sb" ] && [ -f "$sb" ]; then
	route="--press 2500:30:14 --press 3000:10:0"   # TEST at the error, then Item
	# no firmware: the machine must still be RUNNING at the camera error
	wbx --frames 3000 --report 3000 --settings '{"machine":"triforce"}' "$mk" > "$work/mk0.txt"
	if grep -q '^frame  *3000 .* vid 640x480 ' "$work/mk0.txt"; then
		PASS "mkgp camera leg - the camera check ends in an error screen, not in the end of the machine"
	else FAIL "mkgp camera leg - the machine was not running at frame 3000: $(tail -1 "$work/mk0.txt" | cut -c1-80)"; fi
	# with firmware, the route: both flavors, every 600 frames, RAM and all
	nat mk1 --frames 7200 --report 600 --machine triforce --segaboot "$sb" $route "$mk" > "$work/mk1.txt"
	wbx --frames 7200 --report 600 --settings '{"machine":"triforce","triforce_segaboot":true}' \
		--firmware "segaboot.gcm=$sb" $route "$mk" > "$work/mkg.txt"
	# the same presses on a cabinet without the firmware: TEST is not heard
	wbx --frames 7200 --report 600 --settings '{"machine":"triforce"}' $route "$mk" > "$work/mkn.txt"
	if [ "$(wc -l < "$work/mk1.txt")" -ne 12 ] || ! cmp -s "$work/mk1.txt" "$work/mkg.txt"; then
		FAIL "mkgp route leg - native and sandbox part on the way to the attract loop: $(diff "$work/mk1.txt" "$work/mkg.txt" | sed -n 2p | cut -c1-70)"
	elif [ "$(tail -1 "$work/mkg.txt" | awk '{ print $7 }')" = "$(tail -1 "$work/mkn.txt" | awk '{ print $7 }')" ]; then
		FAIL "mkgp route leg - TEST changed nothing: the picture at 7200 is the one a cabinet without firmware shows"
	else
		PASS "mkgp route leg - TEST turns the camera off and the game reaches its attract loop, native == sandbox in picture, sound and memory at every 600 frames"
	fi
else
	SKIP "mkgp legs (DOLPHIN_MKGP and DOLPHIN_SEGABOOT not set) - would prove the camera error is survivable and the test switch gets past it"
fi

# ---- tier 2c: a Wii channel (.wad) ------------------------------------------
# WiiWare and Virtual Console titles (chimera#148): the .wad is installed into
# the in-memory NAND - ES's whole import, content by content, ending in a
# directory rename onto the title's content directory - and launched from
# there. DOLPHIN_WAD names one; none ships here.
wad="${DOLPHIN_WAD:-}"
if [ -n "$wad" ] && [ -f "$wad" ]; then
	nat wd1 --frames 600 --report 300 --machine wii "$wad" > "$work/wd1.txt"
	wbx --frames 600 --report 300 --settings '{"machine":"wii"}' "$wad" > "$work/wdg.txt"
	if [ ! -s "$work/wd1.txt" ]; then FAIL "wad leg - the channel did not install and run"
	elif ! cmp -s "$work/wd1.txt" "$work/wdg.txt"; then FAIL "wad leg - native vs sandbox"
	elif [ "$(awk '{print $4}' "$work/wd1.txt" | sort -u | wc -l)" -lt 2 ]; then FAIL "wad leg - the machine did not move"
	else PASS "wad leg - installed into NAND and launched, native == sandbox at 600 frames"; fi
	# with the content .wad made above beside it (chimera#820): ES finds it
	# after the boot, and the run is the same natively, in the sandbox and
	# with a state saved and loaded around every frame
	nat wdd --frames 300 --report 30 --machine wii --disc "$work/dlc.wad" "$wad" > "$work/wdd.txt"
	"$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --frames 300 --report 30 --settings '{"machine":"wii"}' --disc "$work/dlc.wad" "$wad" > "$work/wddg.all" 2>&1
	grep '^frame' "$work/wddg.all" > "$work/wddg.txt"
	wbx --frames 300 --report 30 --rerecord --settings '{"machine":"wii"}' --disc "$work/dlc.wad" "$wad" > "$work/wddr.txt"
	if [ ! -s "$work/wdd.txt" ]; then FAIL "wad+content leg - the channel did not run with a content .wad beside it"
	elif ! grep -qF "$seen" "$work/wddg.all"; then FAIL "wad+content leg - ES does not find the content after the boot"
	elif ! cmp -s "$work/wdd.txt" "$work/wddg.txt"; then FAIL "wad+content leg - native vs sandbox"
	elif ! cmp -s "$work/wddg.txt" "$work/wddr.txt"; then FAIL "wad+content leg - a state around every frame changed the run"
	else PASS "wad+content leg - the channel runs with a content .wad installed beside it, which ES finds after the boot; native == sandbox == a state around every frame, 300 frames"; fi
else
	SKIP "wad leg (DOLPHIN_WAD not set) - would prove a WiiWare/VC title installs into the RAM NAND and runs"
fi

# ---- the Vulkan renderer (chimera issue 248) --------------------------------
#
# The Renderer setting's "vulkan-hw": Dolphin's Vulkan backend, through
# miniBox's Vulkan bridge. run-wbx hands both bridges over, as the frontend
# does, and the core uses the one the setting names. It needs a Vulkan driver
# on this computer - one that draws on the processor will do (Mesa's lavapipe)
# - and says SKIP without one.
#
# There is no "same machine as the other renderers" check, and there cannot
# be: a GameCube game copies parts of its picture into its own memory, so the
# renderer is part of the machine here. What is held instead is that Vulkan
# draws the picture OpenGL draws, and that a state saved and loaded - which is
# a new Vulkan device, every time - changes nothing.
#
# What these do NOT stand in for: swiss is not a game and lavapipe is not a
# graphics card. What a game drew on a GTX 1060 is in docs/PLAN.md.
vkw() { # <name> <run-wbx arguments...>: frames in $work/vk-<name>.txt, the rest in .err
	vkname="$1"; shift
	CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" "$@" "$swiss" \
		2> "$work/vk-$vkname.err" | grep '^frame' > "$work/vk-$vkname.txt"
}
vk_set='{"renderer":"vulkan-hw"}'
vkw base --settings "$vk_set" --frames 120 --report 1 --screenshot "$work/vk-120.tga"
vk_card="$(grep -o 'vulkan bridge: .*(Vulkan [^)]*)' "$work/vk-base.err" | head -1 | cut -c16-)"
if grep -q 'error.no_vulkan_bridge' "$work/vk-base.err"; then
	SKIP "vk legs - this computer handed the core no Vulkan ($(grep -m1 '^vulkan bridge:' "$work/vk-base.err" | cut -c1-100)); would prove Dolphin's Vulkan renderer draws, and comes through a state load"
else
	refused="$(grep -c 'calls were refused' "$work/vk-base.err")"
	if grep -q '^\[driver\] video backend: Vulkan' "$work/vk-base.err" && [ -n "$vk_card" ] &&
		[ "$refused" -eq 0 ] && [ "$(wc -l < "$work/vk-base.txt")" -eq 120 ]; then
		PASS "vk:bridge leg - 120 frames of swiss on a Vulkan device ($vk_card), and no command the renderer sent was refused"
	else
		FAIL "vk:bridge leg - device [${vk_card:-none made}], runs with refused commands: $refused, frames $(wc -l < "$work/vk-base.txt"): $(grep -v '^\s*$' "$work/vk-base.err" | tail -1 | cut -c1-100)"
	fi

	# The picture, against OpenGL's on the same computer: the same but for
	# pixels the two do not round alike. Frame 20 is before swiss has drawn its
	# menu, and is told apart from frame 120.
	CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --settings '{"renderer":"opengl-hw"}' \
		--frames 120 --screenshot "$work/gl-120.tga" "$swiss" > /dev/null 2>&1
	vkw early --settings "$vk_set" --frames 20 --report 20 --screenshot "$work/vk-20.tga"
	same="$(python3 "$here/tests/check-same-picture.py" "$work/gl-120.tga" "$work/vk-120.tga" 2>&1)"; same_rc=$?
	other="$(python3 "$here/tests/check-same-picture.py" "$work/gl-120.tga" "$work/vk-20.tga" 2>&1)"; other_rc=$?
	if [ "$same_rc" = 0 ] && [ "$other_rc" = 1 ]; then
		PASS "vk:picture leg - Vulkan draws what OpenGL draws at frame 120: ${same%% (*}; another frame is told apart (${other%% (*})"
	else
		FAIL "vk:picture leg - against OpenGL at frame 120: $(printf '%s\n' "$same" | head -1); another frame, which must differ: $(printf '%s\n' "$other" | head -1)"
	fi

	# A state saved and loaded around every frame. Every load is a new Vulkan
	# device: the backend lets go of everything it made and makes it again,
	# and gives the frame being drawn back from the copy the state carried.
	# The control leaves the core untold before each state (no copy): the
	# picture is then lost at every load, and with it the machine's memory.
	vkw rr --settings "$vk_set" --frames 120 --report 1 --rerecord
	CHIMERA_NO_STATE_SAVING=1 vkw untold --settings "$vk_set" --frames 120 --report 1 --rerecord
	if [ ! -s "$work/vk-base.txt" ] || ! cmp -s "$work/vk-base.txt" "$work/vk-rr.txt"; then
		FAIL "vk:rerecord leg - $(diff "$work/vk-base.txt" "$work/vk-rr.txt" | grep -c '^<') of 120 frames differ from the straight run: $(grep -m1 'the guest died\|calls were refused' "$work/vk-rr.err")"
	elif grep -q 'calls were refused' "$work/vk-rr.err"; then
		FAIL "vk:rerecord leg - the frames are the straight run's, but $(grep -m1 'calls were refused' "$work/vk-rr.err")"
	elif cmp -s "$work/vk-base.txt" "$work/vk-untold.txt"; then
		FAIL "vk:rerecord leg - the control came out right with the core left untold: this program does not show the loss, or the runner told the core anyway"
	else
		PASS "vk:rerecord leg - 120 frames with a state saved and loaded around every one are the straight run (memory, picture, sound), no command refused; with the core left untold $(diff "$work/vk-base.txt" "$work/vk-untold.txt" | grep -c '^<') frames are not"
	fi

	if CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --settings "$vk_set" --frames 60 --rewind "$swiss" 2>/dev/null | grep -q "EQUAL"; then
		PASS "vk:rewind leg - load of a mid-run state replays identically under Vulkan"
	else FAIL "vk:rewind leg"; fi

	# Internal resolution: the picture handed over is the card's, twice the
	# size, and it comes through a load as well.
	vk_2x='{"renderer":"vulkan-hw","internal_resolution":"2x"}'
	vkw 2x --settings "$vk_2x" --frames 60 --report 1
	vkw 2xrr --settings "$vk_2x" --frames 60 --report 1 --rerecord
	if ! grep -q 'vid 1280x1152' "$work/vk-2x.txt"; then
		FAIL "vk:internal-resolution leg - 2x did not give a 1280x1152 picture: $(tail -1 "$work/vk-2x.txt" | cut -c1-70)"
	elif ! cmp -s "$work/vk-2x.txt" "$work/vk-2xrr.txt" || grep -q 'calls were refused' "$work/vk-2xrr.err"; then
		FAIL "vk:internal-resolution leg - at 2x, $(diff "$work/vk-2x.txt" "$work/vk-2xrr.txt" | grep -c '^<') of 60 frames differ with a state saved and loaded around each $(grep -m1 'calls were refused' "$work/vk-2xrr.err")"
	else
		PASS "vk:internal-resolution leg - 2x draws 1280x1152, and 60 frames with a state saved and loaded around every one are the straight run"
	fi

	# A game's first frame, at 2x. A disc boots through hundreds of fields in
	# its first frame, each fetching the picture through a buffer made for it
	# and let go of. Dolphin's Vulkan backend kept every one of them: a buffer
	# it is to destroy "later" is destroyed when some other command buffer is
	# waited for, and without a window only the buffer itself ever was
	# (CommandBufferManager.cpp, patch 0029). Each is mapped, so each was the
	# core's own memory, and Pro Rally 2002 ran out of it before its first
	# frame ended - the picture then came back at 1x, from the machine's
	# memory. swiss does not show it: it draws every field.
	if [ -f "$disc" ]; then
		CHIMERA_GPU=1 "$here/bin/run-wbx" "$here/bin/core.wbx" --sys "$sys" --settings "$vk_2x" \
			--frames 60 --report 60 "$disc" 2> "$work/vk-disc.err" | grep '^frame' > "$work/vk-disc.txt"
		vk_w="$(sed -n 's/.* vid \([0-9]*\)x.*/\1/p' "$work/vk-disc.txt" | tail -1)"
		vk_out="$(grep -c 'arena exhausted' "$work/vk-disc.err")"
		if [ -z "$vk_w" ]; then
			FAIL "vk:disc-2x leg - the run did not reach frame 60: $(grep -v '^\s*$' "$work/vk-disc.err" | tail -1 | cut -c1-100)"
		elif [ "$vk_out" -gt 1 ]; then
			FAIL "vk:disc-2x leg - the core ran out of memory $((vk_out - 1)) times in 60 frames (picture $vk_w wide)"
		elif [ "$vk_w" -lt 1000 ] || grep -q 'calls were refused' "$work/vk-disc.err"; then
			FAIL "vk:disc-2x leg - the picture at 2x is $vk_w wide $(grep -m1 'calls were refused' "$work/vk-disc.err")"
		else
			PASS "vk:disc-2x leg - 60 frames of a disc at 2x: a picture $vk_w wide, and the buffers each field fetches it through are let go of"
		fi
	else
		SKIP "vk:disc-2x leg (no disc: set DOLPHIN_DISC) - would prove a game's first frame at 2x does not use up the core's memory"
	fi
fi

# --- the greenzone's frame-0 anchor rebuilds like any other state (#126) ----
#
# On the GPU bridge the OGL backend's objects live in the driver and a savestate
# carries only their NAMES, so the engine mints a fresh context id on every
# state load and this core rebuilds when the id it stored beside those objects
# no longer matches (chimera_dolphin_gl_frame_start, OGLGfx.cpp).
#
# One state used to slip through: the greenzone's FRAME-0 ANCHOR, taken right
# after Init and before the first frame advance. Init boots the machine to a
# pause without running a frame, so the backend is already up and holding real
# GL names while the stored id is still its initial ZERO - and zero was read as
# "nothing to rebuild". The renderer then kept whatever objects the frames after
# the anchor had left in the driver. It reaches a person because TAStudio goes
# to a frame by loading the state BEFORE it and emulating one forward, so frames
# 0 and 1 both load that anchor and frame 2 is the first that does not.
#
# What it measures: the calls that cross the bridge on the frame after the
# restore. A rebuild is over two thousand here against 664 without one, and an
# idle frame of swiss is under 200, so 1200 is a wide margin rather than a tuned
# threshold. A restore to frame 0 and a restore to frame 2 must BOTH rebuild -
# the difference between them was the bug.
#
# This leg goes through the ENGINE rather than run-wbx, because it counts the
# calls the engine's own host half of the bridge traces. (run-wbx's --rerecord
# tells the core about a load as the engine does since the Vulkan renderer was
# added; before that it called wbx_load_state and nothing else.) It needs a
# built and installed package.
#
# It holds one more thing since 2026-10-08. The rebuild frees every vertex
# loader, and the machine's vertex format groups pointed at them: the first
# primitive after a load ran a freed loader, which showed only where the heap
# had been reused - Pro Rally 2002's demo race on a GTX 1060 died on every
# load, and swiss never did. Patch 0026 sets those pointers to null as well as
# marking them for refresh, so the same mistake is now a null dereference on
# the first draw after ANY restore, this one included: with the marking taken
# out, the restore to frame 2 below kills the core (measured).
#
# WHAT IT DOES NOT STAND IN FOR (chimera docs/gates.md, E): swiss is a homebrew
# file manager, not a game - it draws a menu, so its texture cache never holds
# much - and llvmpipe is not a driver. What this proves is that the rebuild
# RUNS, not that a real game's picture is right on real hardware.
chimera_root=""
for c in "${CHIMERA_ROOT:-}" "$root/../chimera" "$HOME/chimera"; do
	if [ -n "$c" ] && [ -x "$c/build/meson-linux/chimera-run" ] &&
		[ -f "$c/build/Cores/dolphin.chimeraCore" ]; then
		chimera_root="$c"
		break
	fi
done
if [ -z "$chimera_root" ]; then
	SKIP "gl:rebuild-at-zero leg - needs chimera-run and an installed dolphin.chimeraCore (set CHIMERA_ROOT); would prove a greenzone restore rebuilds the GL objects, the frame-0 anchor included"
else
	gz="$work/glzero"
	mkdir -p "$gz"
	crun="$chimera_root/build/meson-linux/chimera-run"
	cpkg="$chimera_root/build/Cores/dolphin.chimeraCore"
	printf '[Input]\nLogKey:#\n' > "$gz/none.txt"
	glrun() { # <movie> <out> <extra args...>
		glmovie="$1"; glout="$2"; shift 2
		CHIMERA_GL_TRACE=1 CHIMERA_GL_STATEAUDIT=1 CRUN_TIMEOUT=600 crun_game "$cpkg" \
			"$swiss" "$glmovie" --settings '{"renderer":"opengl-hw"}' \
			--frames 60 --gpu "$@" > "$glout" 2>&1 || true
	}
	# the calls on the first traced frame after the restore
	afterRestore() {
		awk '/ce-gl-audit\] restore/ { seen = 1 }
		     seen && match($0, /\[ce-gl\] frame [0-9]+: [0-9]+ calls/) {
			s = substr($0, RSTART, RLENGTH); split(s, f, " "); print f[4]; exit }' "$1"
	}
	glrun "$gz/none.txt" "$gz/record.log" --record "$gz/movie.txt"
	if [ ! -s "$gz/movie.txt" ]; then
		FAIL "gl:rebuild-at-zero leg - could not record a movie to rewind through (see $gz/record.log)"
	else
		glrun "$gz/movie.txt" "$gz/rewind0.log" --greenzone 4096 --rewind-loop 0,1
		glrun "$gz/movie.txt" "$gz/rewind2.log" --greenzone 4096 --rewind-loop 2,1
		zero="$(afterRestore "$gz/rewind0.log")"
		two="$(afterRestore "$gz/rewind2.log")"
		if grep -q "^chimera gl: no context" "$gz/rewind0.log"; then
			SKIP "gl:rebuild-at-zero leg - this build or this machine gives the bridge no GL context"
		elif [ -z "$zero" ] || [ -z "$two" ]; then
			FAIL "gl:rebuild-at-zero leg - no restore was traced (see $gz/rewind0.log and $gz/rewind2.log)"
		elif [ "$zero" -lt 1200 ]; then
			FAIL "gl:rebuild-at-zero leg - restoring the frame-0 anchor made $zero GL calls on the next frame, against $two restoring frame 2: the backend was not rebuilt"
		elif [ "$two" -lt 1200 ]; then
			FAIL "gl:rebuild-at-zero leg - restoring frame 2 made only $two GL calls on the next frame: the backend was not rebuilt"
		else
			PASS "gl:rebuild-at-zero leg - a restore rebuilds the GL objects wherever it lands - $zero calls after frame 0, $two after frame 2"
		fi
	fi

	# The gl:load-in-new-process leg (chimera#367): a state loaded by another
	# process than the one that took it draws the frame after the load as the
	# straight run does. That is what opening a project again does: its
	# greenzone comes back from disk into a new Chimera. The engine reserves
	# the GL names the core holds in the fresh context a load brings, but only
	# the names it saw made, and a new process saw none of the restored
	# machine's. The rebuild then handed out names the state still held, and
	# deleting a vertex array by its old name deleted the one another vertex
	# format had just been given: that format drew through a deleted array,
	# its vertex colours read as black. Mario Kart Arcade GP's grey "call an
	# attendant" screen drew black after its project was opened again; swiss
	# shows the same in its menu. Patch 0032 leaves the old name alone. With
	# the delete put back, the frame after the load differs here (measured on
	# llvmpipe, 2026-10-24).
	np="$work/newprocess"
	mkdir -p "$np"
	nprun() { # <out> <extra args...>
		npout="$1"; shift
		CRUN_TIMEOUT=600 crun_game "$cpkg" "$swiss" "$np/movie.txt" --settings '{"renderer":"opengl-hw"}' \
			--gpu "$@" > "$npout" 2>&1 || true
	}
	CRUN_TIMEOUT=600 crun_game "$cpkg" "$swiss" "$gz/none.txt" --settings '{"renderer":"opengl-hw"}' \
		--gpu --record "$np/movie.txt" --frames 120 > "$np/record.log" 2>&1 || true
	nprun "$np/straight.log" --frames 102 --save-state 100="$np/s100.state" --screenshot 101="$np/straight-101.tga"
	nprun "$np/loaded.log" --render-every-frame --state "$np/s100.state" --frames 2 --screenshot 1="$np/loaded-101.tga"
	if grep -q "^chimera gl: no context" "$np/straight.log"; then
		SKIP "gl:load-in-new-process leg - this build or this machine gives the bridge no GL context"
	elif [ ! -s "$np/straight-101.tga" ] || [ ! -s "$np/loaded-101.tga" ]; then
		FAIL "gl:load-in-new-process leg - a picture is missing (see $np/straight.log and $np/loaded.log)"
	elif ! cmp -s "$np/straight-101.tga" "$np/loaded-101.tga"; then
		FAIL "gl:load-in-new-process leg - frame 101 drawn by a new process from the state of frame 100 is not the straight run's frame 101"
	else
		PASS "gl:load-in-new-process leg - a state loaded by a new process draws the next frame as the straight run did"
	fi
fi

# The gl:picture-after-load leg (chimera issue 190): the frames drawn right
# after a state load are the pictures those frames had.
#
# They were not. The EFB - the frame being drawn, colour and depth - is two
# textures on the card; a state held the machine and nothing of them, and the
# rebuild after a load made the EFB again empty. A frame drawn before the
# state and copied out to the XFB after it copied nothing: on a GTX 1060 a
# film showed two black fields after every load. Patch 0027 copies both
# textures into the core's own memory when the engine says a state is about to
# be taken (the StateSaving export), with whatever geometry was still queued
# drawn first, and the rebuild puts them back.
#
# The texture cache's copies of the EFB and the XFB were the same loss, and
# patch 0028 carries them the same way. Above 1x the picture IS such a copy -
# the crisp XFB the presenter fetches - and the first frame after a load was
# the machine's own, at the machine's size; so the leg runs at 2x as well.
#
# What it measures, with chimera-run --settle-probe: six frames of swiss are
# remembered as first drawn, the machine is put back on the frame before them
# - a state on every frame, so the load lands exactly there - and each is
# drawn again and compared. All six must come back exactly, at 1x and at 2x.
# And the same runs with CHIMERA_NO_STATE_SAVING=1, the engine leaving the core
# untold, must NOT: that is the control, and it is how every load used to be
# (at 2x the first frame comes back at 640 wide).
#
# WHAT IT DOES NOT STAND IN FOR: swiss is a homebrew menu and llvmpipe is not
# a driver. The proof on a film and on a 3D scene, on a real card, is in
# docs/PLAN.md, with what is still not carried.
# The same check for each renderer that draws on a card (the Vulkan one since
# chimera issue 248): the same copy, read and given back through Dolphin's own
# texture interface where the OpenGL backend asks the driver.
for palrenderer in opengl-hw vulkan-hw; do
	case "$palrenderer" in opengl-hw) palleg="gl:picture-after-load" ;; *) palleg="vk:picture-after-load" ;; esac
	if [ -z "$chimera_root" ]; then
		SKIP "$palleg leg - needs chimera-run and an installed dolphin.chimeraCore (set CHIMERA_ROOT); would prove the frames after a load are the pictures they were"
	else
		pal="$work/afterload-$palrenderer"
		mkdir -p "$pal"
		crun="$chimera_root/build/meson-linux/chimera-run"
		cpkg="$chimera_root/build/Cores/dolphin.chimeraCore"
		printf '[Input]\nLogKey:#\n' > "$pal/none.txt"
		palrun() { # <movie> <out> <internal resolution> <extra args...>
			palmovie="$1"; palout="$2"; palres="$3"; shift 3
			CHIMERA_PICTURE_TRACE=1 CRUN_TIMEOUT=600 crun_game "$cpkg" "$swiss" "$palmovie" \
				--settings "{\"renderer\":\"$palrenderer\",\"internal_resolution\":\"$palres\"}" --frames 70 "$@" > "$palout" 2>&1 || true
		}
		exact() { grep -c ": 0.00% of pixels differ, 0.00% by more than 8 (largest 0)" "$1"; }
		landed() { grep -q "pictrace: load, on frame 60:" "$1"; }
		# (on the card as well: asked for Vulkan and handed none, the core refuses to start)
		palrun "$pal/none.txt" "$pal/record.log" 1x --gpu --record "$pal/movie.txt"
		if [ ! -s "$pal/movie.txt" ] && grep -q "no Vulkan was handed over" "$pal/record.log"; then
			SKIP "$palleg leg - this chimera-run handed the core no Vulkan (no Vulkan driver on this computer, or a Chimera from before its Vulkan bridge)"
		elif [ ! -s "$pal/movie.txt" ]; then
			FAIL "$palleg leg - could not record a movie to go back through (see $pal/record.log)"
		else
			palprobe="--gpu --greenzone 4096 --greenzone-period 1 --greenzone-max-stride 1 --settle-probe 60,6"
			for palres in 1x 2x; do
				palrun "$pal/movie.txt" "$pal/told-$palres.log" "$palres" $palprobe
				CHIMERA_NO_STATE_SAVING=1 palrun "$pal/movie.txt" "$pal/untold-$palres.log" "$palres" $palprobe
			done
			if grep -q "^chimera gl: no context" "$pal/told-1x.log"; then
				SKIP "$palleg leg - this build or this machine gives the bridge no GL context"
			elif grep -q "^usage: chimera-run" "$pal/told-1x.log"; then
				SKIP "$palleg leg - this chimera-run has no --settle-probe (an older Chimera)"
			elif ! landed "$pal/told-1x.log" || ! landed "$pal/untold-1x.log" || ! landed "$pal/told-2x.log" || ! landed "$pal/untold-2x.log"; then
				FAIL "$palleg leg - a load did not land on the frame before the ones compared, so nothing was measured (see $pal/told-1x.log)"
			elif [ "$(exact "$pal/untold-1x.log")" -eq 6 ] || [ "$(exact "$pal/untold-2x.log")" -ge 5 ]; then
				FAIL "$palleg leg - the control drew its frames right with the core left untold ($(exact "$pal/untold-1x.log") of 6 exact at 1x, $(exact "$pal/untold-2x.log") at 2x): this program does not show the loss, or the engine told the core anyway (see $pal/untold-1x.log)"
			elif [ "$(exact "$pal/told-1x.log")" -ne 6 ] || [ "$(exact "$pal/told-2x.log")" -ne 6 ]; then
				FAIL "$palleg leg - $(exact "$pal/told-1x.log") of 6 frames after a load came back exactly at 1x and $(exact "$pal/told-2x.log") at 2x (see $pal/told-1x.log, $pal/told-2x.log)"
			else
				PASS "$palleg leg - six frames drawn right after a load are bit for bit the pictures they were, at 1x and at 2x; with the core left untold $(exact "$pal/untold-1x.log") are at 1x and $(exact "$pal/untold-2x.log") at 2x"
			fi
		fi
	fi
done

say ""
say "$pass ok, $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
