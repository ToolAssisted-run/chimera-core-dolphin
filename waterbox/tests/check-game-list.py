#!/usr/bin/env python3
# Dolphin keeps a list of settings per game (Data/Sys/GameSettings, which the
# package carries): the games that need a more careful texture cache, the MMU
# and so on. Chimera hands the core every declared option, the ones nobody
# chose too, so an option whose declared default pins a value overrides the
# list for every game. That is how Mega Man 9 lost the texture cache the list
# gives it (chimera#820).
#
# This check reads the package's declared defaults and the list, and fails
# when a declared default would override an entry of the list with another
# value. It says what the driver does with each default
# (chimera_dolphin_set_option and ChimeraConfigLayer in dolphin-driver.cpp):
# 'default' and MMU off pin nothing; every other default pins its value. The
# gate's "game list" leg measures the same thing on a running machine.
#
# Usage: check-game-list.py <waterbox.config> <Data/Sys/GameSettings>
import json
import os
import sys

# option -> (the list's section, its key, {declared default: the list's
# values that are what the default pins}); None = the default pins nothing
OPTIONS = {
    "mmu": ("core", "mmu", {False: None, True: {"true"}}),
    "texture_cache": ("video_settings", "safetexturecachecolorsamples",
                      {"default": None, "safe": {"0"}, "medium": {"512"}, "fast": {"128"}}),
    "anisotropy": ("video_enhancements", "maxanisotropy",
                   {"default": None, "1x": {"0"}, "2x": {"1"}, "4x": {"2"}, "8x": {"3"}, "16x": {"4"}}),
    "texture_filtering": ("video_enhancements", "forcetexturefiltering",
                          {"default": None, "nearest": {"1"}, "linear": {"2"}}),
    "internal_resolution": ("video_settings", "internalresolution",
                            {"1x": {"1"}, "2x": {"2"}, "3x": {"3"}, "4x": {"4"}}),
    # Dolphin takes a sample count its renderer does not have (0) as 1: no multisampling
    "msaa": ("video_settings", "msaa", {"off": {"0", "1"}, "2x": {"2"}, "4x": {"4"}, "8x": {"8"}}),
    "ssaa": ("video_settings", "ssaa", {False: {"false"}, True: {"true"}}),
    "widescreen_hack": ("video_settings", "widescreenhack", {False: {"false"}, True: {"true"}}),
    "gpu_texture_decoding": ("video_settings", "enablegputexturedecoding", {False: {"false"}, True: {"true"}}),
}


def entries(path):
    """(section, key, value) of a per-game file, names in lower case as Dolphin compares them"""
    section = ""
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1].strip().lower()
            elif "=" in line and not line.startswith(("#", ";", "$", "+", "*")):
                key, value = line.split("=", 1)
                yield section, key.strip().lower(), value.strip()


def main():
    config, folder = sys.argv[1], sys.argv[2]
    declared = {s["name"]: s["default"] for s in json.load(open(config, encoding="utf-8"))["settings"]}
    missing = [name for name in OPTIONS if name not in declared]
    if missing:
        print("game list check - the package does not declare: " + ", ".join(missing))
        return 1
    pins = {}
    for name, (section, key, by_default) in OPTIONS.items():
        default = declared[name]
        if default not in by_default:
            print("game list check - %s's declared default %r is not one this check knows" % (name, default))
            return 1
        pins[(section, key)] = (name, default, by_default[default])
    files = sorted(n for n in os.listdir(folder) if n.lower().endswith(".ini"))
    if len(files) < 100:
        print("game list check - only %d files in %s: that is not Dolphin's list" % (len(files), folder))
        return 1
    seen = {name: 0 for name in OPTIONS}
    overridden = []
    for n in files:
        for section, key, value in entries(os.path.join(folder, n)):
            if (section, key) not in pins or value == "":
                continue
            name, default, same = pins[(section, key)]
            seen[name] += 1
            if same is not None and value.lower() not in same:
                overridden.append("%s: %s = %s is overridden by %s's declared default %r" % (n, key, value, name, default))
    counts = ", ".join("%s %d" % (name, seen[name]) for name in OPTIONS if seen[name])
    if overridden:
        print("game list check - a declared default overrides Dolphin's own setting for a game in %d place(s), the first: %s"
              % (len(overridden), overridden[0]))
        return 1
    print("game list check - no declared default overrides Dolphin's own settings for a game (%d files; entries for the nine options: %s)"
          % (len(files), counts))
    return 0


if __name__ == "__main__":
    sys.exit(main())
