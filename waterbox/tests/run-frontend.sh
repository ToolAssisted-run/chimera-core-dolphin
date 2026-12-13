#!/bin/bash
# The frontend half of the gate: load the Dolphin package in Chimera's window
# (run headless: no display is needed), boot swiss for a fixed number of frames
# with nothing pressed, and require the machine's memory to be byte-identical
# to the sandbox reference (which the core gate already holds equal to the
# native build). Then the same over a commercial disc, a machine-shaping
# setting, and the package's keybinds - the disc legs SKIP without content.
#
# Usage: ./run-frontend.sh [--chimera-root <path>] [--frames N]
set -u

here="$(cd "$(dirname "$0")" && pwd)"
wb="$(cd "$here/.." && pwd)"
root="$(cd "$wb/.." && pwd)"
frames=200
chimera_root=""
while [ $# -gt 0 ]; do
	case "$1" in
		--chimera-root) chimera_root="$2"; shift ;;
		--frames) frames="$2"; shift ;;
		-*) echo "unknown option: $1" >&2; exit 2 ;;
		*) break ;;
	esac
	shift
done

if [ -z "$chimera_root" ]; then
	for candidate in "$root/../chimera" "$HOME/chimera"; do
		[ -d "$candidate" ] && { chimera_root="$candidate"; break; }
	done
fi
[ -n "$chimera_root" ] && [ -d "$chimera_root" ] || {
	echo "chimera checkout not found; pass --chimera-root <path>" >&2; exit 1; }
chimera_root="$(cd "$chimera_root" && pwd)"

chimera_exe="$chimera_root/build/meson-linux/source/ui/chimera"
package="$chimera_root/build/Cores/dolphin.chimeraCore"
runwbx="$wb/bin/run-wbx"
wbx="$wb/bin/core.wbx"
sys="$root/extern/dolphin/Data/Sys"
swiss="$root/tests/roms/swiss_r2092.dol"
disc="${DOLPHIN_DISC:-$root/tests/roms-local/Mortal Kombat - Deadly Alliance.iso}"
[ -x "$chimera_exe" ] || { echo "Chimera not built: $chimera_exe" >&2; exit 1; }
[ -f "$package" ] || { echo "package not installed: $package (run ../build-package.sh)" >&2; exit 1; }
[ -x "$runwbx" ] || { echo "run-wbx not built (../build-core.sh)" >&2; exit 1; }

ok=0
failed=0
skipped=0
report() {
	printf "%-28s %-9s %s\n" "$1" "$2" "$3"
	case "$2" in
		PASS) ok=$((ok + 1)) ;;
		SKIP) skipped=$((skipped + 1)) ;;
		*) failed=$((failed + 1)) ;;
	esac
}
printf "%-28s %-9s %s\n" "Check" "Result" "Detail"
printf "%-28s %-9s %s\n" "-----" "------" "------"

work="$here/work"
mkdir -p "$work"

# Chimera's window, run headless: the cores installed in the checkout, its
# settings, cache and recovery files the run's own, and nothing carried over
# from a Chimera installed on this machine
export ALSOFT_DRIVERS=null CHIMERA_CORES_DIR="$chimera_root/build/Cores" CHIMERA_QT_CACHE="$work/qt-cache" CHIMERA_QT_RECOVERY="$work/qt-recovery" \
	CHIMERA_QT_HASHES="$work/qt-file-hashes.txt" CHIMERA_QT_CHIMERA_SETTINGS="$work/no-chimera-config.ini"

SLICE=1048576

run_frontend() {
	local tag="$1" cfg="$2" nframes="$3" shot="$4" romarg="$5"
	local job="$work/job.$tag.txt"
	{
		echo "frames=$nframes"
		echo "out=$work/$tag.ram.bin"
		echo "meta=$work/$tag.meta.txt"
		echo "shot=$shot"
		echo "bytes=$SLICE"
	} > "$job"
	rm -f "$work/$tag.ram.bin" "$work/$tag.meta.txt"
	[ -n "$shot" ] && rm -f "$shot"
	local project
	project="$(game_project "$tag" "$cfg" "$package" "$romarg")" || { cp "$work/projects/$tag.make.log" "$work/$tag.log"; return 1; }
	( cd "$chimera_root" && MINIHAWK_JOB="$job" timeout 900 "$chimera_exe" --headless \
		"--config=$cfg" "--core=$package" \
		"--lua=$here/frontend-ram.lua" "--project=$project" ) > "$work/$tag.log" 2>&1
	[ -f "$work/$tag.meta.txt" ] && grep -q "^status=OK" "$work/$tag.meta.txt"
}

# the sandbox reference (the core gate holds run-wbx == the native build)
reference_ram() {
	local tag="$1" game="$2" settings="${3:-}"
	# run-wbx carries its own libminiboxhost via rpath; the chimera
	# LD_LIBRARY_PATH exported above would shadow it
	env -u LD_LIBRARY_PATH timeout 900 "$runwbx" "$wbx" --sys "$sys" \
		--frames "$frames" --report "$frames" --ram-out "$work/ref.$tag.ram.full" \
		${settings:+--settings "$settings"} \
		"$game" > "$work/ref.$tag.log" 2>&1 || return 1
	head -c "$SLICE" "$work/ref.$tag.ram.full" > "$work/ref.$tag.ram.bin"
}

# A game runs only in a project (Chimera, 2026-10-26): each run opens one made
# of its game with chimera-run --new-project, holding the settings
# settings_config was given for the config it runs with.
declare -A settings_of
settings_config() { python3 "$here/settings-config.py" "$1" "$2"; settings_of["$1"]="$2"; }
crun="$chimera_root/build/dll/chimera-run"
game_project() { # tag, config, package, game: prints the project's path
	local dir="$work/projects" settings="${settings_of[$2]:-}"
	local pkg="$3" game="$4"
	local fw=()
	# one copy of each game, every run's project beside it
	local copy="$dir/$(basename "$game")"
	mkdir -p "$dir"
	[ -f "$copy" ] && [ "$(stat -c %s "$copy")" = "$(stat -c %s "$game")" ] || cp "$game" "$copy"
	"$crun" --new-project "$dir/$1.chimeraProject" "$pkg" "$copy" \
		--settings "${settings:-"{}"}" "${fw[@]}" > "$dir/$1.make.log" 2>&1 && echo "$dir/$1.chimeraProject"
}

# --- 1. swiss through the frontend: RAM == the sandbox reference ------------
# renderer pinned to software: these legs prove the frontend's plumbing against
# the software sandbox reference; the default renderer is the GPU, whose RAM
# effects are the gpu tooling's business, not this comparison's
settings_config "$work/settings.base.json" '{"renderer": "software"}'
if ! reference_ram "base" "$swiss"; then
	report "game:frontend" FAIL "reference runner error (see tests/work/ref.base.log)"
elif ! run_frontend "base" "$work/settings.base.json" "$frames" "$work/base.png" "$swiss"; then
	report "game:frontend" FAIL "no OK meta (see tests/work/base.log)"
elif ! cmp -s "$work/ref.base.ram.bin" "$work/base.ram.bin"; then
	report "game:frontend" FAIL "System RAM differs from the sandbox reference"
elif [ "$(sed -n 's/^ramsize=//p' "$work/base.meta.txt")" != "25165824" ]; then
	report "game:frontend" FAIL "System RAM is $(sed -n 's/^ramsize=//p' "$work/base.meta.txt") bytes, want 25165824"
else
	report "game:frontend" PASS "$frames frames of swiss, System RAM identical to the sandbox reference"
fi

# --- 1b. a Turbo seek's states are the states of frames drawn ---------------
# Chimera's Turbo seek runs frames without drawing them and stores states on
# the way: each must be the same bytes as a state stored after the same frames
# drawn (chimera-run --check-turbo-states). On the software renderer, as above.
tp="$work/turbo"
rm -rf "$tp"; mkdir -p "$tp"
cp "$swiss" "$tp/"
"$crun" --new-project "$tp/idle.chimeraProject" "$package" "$tp/$(basename "$swiss")" --settings '{"renderer": "software"}' > "$tp/log" 2>&1
"$crun" --project "$tp/idle.chimeraProject" "$package" --frames 120 --record "$tp/movie.txt" >> "$tp/log" 2>&1
"$crun" --new-project "$tp/swiss.chimeraProject" "$package" "$tp/$(basename "$swiss")" "$tp/movie.txt" --settings '{"renderer": "software"}' >> "$tp/log" 2>&1
"$crun" --project "$tp/swiss.chimeraProject" "$package" --check-turbo-states 60,120 > "$tp/check" 2>&1
turbo_rc=$?; turbo_same="$(grep -c ': the same' "$tp/check")"
if [ "$turbo_rc" = 0 ] && [ "$turbo_same" = 2 ]; then
	report "turbo-states" PASS "states stored at frames 60 and 120 of swiss are the same bytes drawn or not, as a Turbo seek runs them"
else
	turbo_where="$(sed -n 's/^turbo-states   [^:]*: //p' "$tp/check" | sort -u | head -3 | paste -sd, -)"
	[ -n "$turbo_where" ] || turbo_where="$(tail -1 "$tp/check" | cut -c1-120)"
	report "turbo-states" FAIL "$turbo_same of 2 the same; differs: $turbo_where (see $tp/check)"
fi

# --- 1c. the same check on the GPU, with the Vulkan renderer ----------------
# vulkan-hw with --gpu (lavapipe on a machine with no card), the same movie.
# It passes since Chimera 414da0c9, whose Vulkan bridge keeps the driver's own
# numbers (structure padding, the memory budget) out of the guest's memory.
# With a Vulkan driver installed, a check that ran without a Vulkan device
# fails.
if ! ls /usr/share/vulkan/icd.d/*.json /etc/vulkan/icd.d/*.json 2>/dev/null | grep -q .; then
	report "turbo-states:vulkan" SKIP "no Vulkan driver on this machine"
else
	"$crun" --new-project "$tp/swiss-vk.chimeraProject" "$package" "$tp/$(basename "$swiss")" "$tp/movie.txt" --settings '{"renderer": "vulkan-hw"}' >> "$tp/log" 2>&1
	"$crun" --project "$tp/swiss-vk.chimeraProject" "$package" --gpu --check-turbo-states 60,120 > "$tp/check-vk" 2>&1
	turbo_rc=$?; turbo_same="$(grep -c ': the same' "$tp/check-vk")"
	if ! grep -q "^chimera vk: .*(Vulkan [0-9]" "$tp/check-vk"; then
		report "turbo-states:vulkan" FAIL "no Vulkan device was made: $(grep -a -m1 "Failed\|stopped" "$tp/check-vk" | cut -c1-100) (see $tp/check-vk)"
	elif [ "$turbo_rc" = 0 ] && [ "$turbo_same" = 2 ]; then
		report "turbo-states:vulkan" PASS "the same at frames 60 and 120 of swiss on vulkan-hw, drawn or not"
	else
		turbo_where="$(sed -n 's/^turbo-states   [^:]*: //p' "$tp/check-vk" | sort -u | head -3 | paste -sd, -)"
		[ -n "$turbo_where" ] || turbo_where="$(tail -1 "$tp/check-vk" | cut -c1-120)"
		report "turbo-states:vulkan" FAIL "$turbo_same of 2 the same; differs: $turbo_where (see $tp/check-vk)"
	fi
fi

# --- 1d. the same check on the GPU, with the OpenGL renderer ----------------
# opengl-hw with --gpu (llvmpipe on a machine with no card), the same movie.
# It passes since the staging textures keep the driver's pointers to their
# persistent mappings out of states (patch 0034; docs/PLAN.md, 2026-12-13).
# It fails when no GL context was handed to the OpenGL backend, and when the
# renderer stopped on an alert during the check (all but the warning every
# load gives: the bridge has no shared context for a shader compiler thread).
"$crun" --new-project "$tp/swiss-gl.chimeraProject" "$package" "$tp/$(basename "$swiss")" "$tp/movie.txt" --settings '{"renderer": "opengl-hw"}' >> "$tp/log" 2>&1
"$crun" --project "$tp/swiss-gl.chimeraProject" "$package" --gpu --check-turbo-states 60,120 > "$tp/check-gl" 2>&1
turbo_rc=$?; turbo_same="$(grep -c ': the same' "$tp/check-gl")"
gl_alert="$(grep -a '^\[alert\]' "$tp/check-gl" | grep -v 'Failed to create shared context for shader compiling' | head -1 | cut -c1-100)"
if ! grep -aq "^chimera gl: [0-9]" "$tp/check-gl" || ! grep -aq "^\[driver\] video backend: OGL" "$tp/check-gl"; then
	report "turbo-states:opengl" FAIL "no GL context reached the OpenGL backend: $(grep -a -m1 "^chimera gl: \|video backend" "$tp/check-gl" | cut -c1-100) (see $tp/check-gl)"
elif [ -n "$gl_alert" ]; then
	report "turbo-states:opengl" FAIL "the renderer stopped: $gl_alert (see $tp/check-gl)"
elif [ "$turbo_rc" = 0 ] && [ "$turbo_same" = 2 ]; then
	report "turbo-states:opengl" PASS "the same at frames 60 and 120 of swiss on opengl-hw, drawn or not"
else
	turbo_where="$(sed -n 's/^turbo-states   [^:]*: //p' "$tp/check-gl" | sort -u | head -3 | paste -sd, -)"
	[ -n "$turbo_where" ] || turbo_where="$(grep -a '^turbo-states   ' "$tp/check-gl" | sort -u | head -3 | cut -c16- | paste -sd, -)"
	[ -n "$turbo_where" ] || turbo_where="$(tail -1 "$tp/check-gl" | cut -c1-120)"
	report "turbo-states:opengl" FAIL "$turbo_same of 2 the same; differs: $turbo_where (see $tp/check-gl)"
fi

# --- 2. a commercial disc through the frontend ------------------------------
if [ -f "$disc" ]; then
	if ! reference_ram "disc" "$disc"; then
		report "disc:frontend" FAIL "reference runner error (see tests/work/ref.disc.log)"
	elif ! run_frontend "disc" "$work/settings.base.json" "$frames" "" "$disc"; then
		report "disc:frontend" FAIL "no OK meta (see tests/work/disc.log)"
	elif ! cmp -s "$work/ref.disc.ram.bin" "$work/disc.ram.bin"; then
		report "disc:frontend" FAIL "System RAM differs from the sandbox reference"
	else
		report "disc:frontend" PASS "$frames frames of $(basename "$disc"), RAM identical"
	fi
else
	report "disc:frontend" SKIP "no commercial disc in tests/roms-local"
fi

# --- 2b. lag frames reach Chimera (chimera#292) -----------------------------
# 600 frames: a game's loading and its frames at 30 pictures a second make no
# new picture, so the default Lag Frames counts some lag and not all. Chimera
# must count exactly what the sandbox does.
if [ -f "$disc" ]; then
	env -u LD_LIBRARY_PATH timeout 900 "$runwbx" "$wbx" --sys "$sys" --frames 600 --report 600 \
		"$disc" > "$work/ref.lag.log" 2>&1
	ref_lag="$(grep '^frame' "$work/ref.lag.log" | tail -1 | sed -n 's/.* lag \([0-9]*\)$/\1/p')"
	if [ -z "$ref_lag" ] || [ "$ref_lag" -eq 0 ] || [ "$ref_lag" -ge 600 ]; then
		report "lag:frontend" FAIL "the sandbox counted ${ref_lag:-nothing} lag frames of 600 (see tests/work/ref.lag.log)"
	elif ! run_frontend "lag" "$work/settings.base.json" 600 "" "$disc"; then
		report "lag:frontend" FAIL "no OK meta (see tests/work/lag.log)"
	elif [ "$(sed -n 's/^lag=//p' "$work/lag.meta.txt")" != "$ref_lag" ]; then
		report "lag:frontend" FAIL "Chimera counted $(sed -n 's/^lag=//p' "$work/lag.meta.txt") lag frames, the sandbox $ref_lag"
	else
		report "lag:frontend" PASS "$ref_lag of 600 frames are lag in Chimera, as the sandbox counts them"
	fi
else
	report "lag:frontend" SKIP "no commercial disc in tests/roms-local, or DOLPHIN_DISC"
fi

# --- 3. a machine-shaping setting arrives through the frontend --------------
# No card in slot A: games notice on their first screen, so the machine's
# memory must (a) match a reference run with the same setting and (b) differ
# from the with-card machine - otherwise the knob turned nothing.
if [ -f "$disc" ]; then
	settings_config "$work/settings.nocard.json" '{"memcard_a": false, "renderer": "software"}'
	if ! reference_ram "nocard" "$disc" '{"memcard_a":false}'; then
		report "settings:memcard" FAIL "reference runner error (see tests/work/ref.nocard.log)"
	elif cmp -s "$work/ref.nocard.ram.bin" "$work/ref.disc.ram.bin"; then
		report "settings:memcard" FAIL "the setting changes nothing in $frames frames"
	elif ! run_frontend "nocard" "$work/settings.nocard.json" "$frames" "" "$disc"; then
		report "settings:memcard" FAIL "no OK meta (see tests/work/nocard.log)"
	elif ! cmp -s "$work/ref.nocard.ram.bin" "$work/nocard.ram.bin"; then
		report "settings:memcard" FAIL "RAM differs from the no-card reference"
	else
		report "settings:memcard" PASS "no-card machine equals its reference and differs from the with-card one"
	fi
else
	report "settings:memcard" SKIP "no commercial disc in tests/roms-local"
fi

# --- the bindings the package ships are the machine's when nobody changed them
# (the window keeps only the keys a person changed; fresh settings have none)
settings_config "$work/settings.keys.json" '{}'
keysproj="$(game_project "keys" "$work/settings.keys.json" "$package" "$swiss")" || cp "$work/projects/keys.make.log" "$work/keys.log"
printf 'out=%s/keys.controls.json\nmeta=%s/keys.meta.txt\n' "$work" "$work" > "$work/job.keys.txt"
rm -f "$work/keys.controls.json" "$work/keys.meta.txt"
( cd "$chimera_root" && MINIHAWK_JOB="$work/job.keys.txt" timeout 900 "$chimera_exe" --headless \
	"--config=$work/settings.keys.json" "--project=$keysproj" \
	"--lua=$here/dump-controls.lua" ) >> "$work/keys.log" 2>&1
if [ ! -f "$work/keys.meta.txt" ] || ! grep -q "^status=OK" "$work/keys.meta.txt"; then
	report "keybinds" FAIL "run did not report OK (see tests/work/keys.log)"
elif python3 "$here/check-keybinds.py" "$work/keys.controls.json" \
	"$wb/default_keybinds.json" "GameCube Controller" > "$work/keys.txt" 2>&1; then
	report "keybinds" PASS "$(cat "$work/keys.txt")"
else
	report "keybinds" FAIL "$(head -1 "$work/keys.txt")"
fi

echo
echo "$ok ok, $failed failed, $skipped skipped"
[ "$failed" -eq 0 ]
