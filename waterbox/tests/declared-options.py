#!/usr/bin/env python3
# The nine emulation options at the defaults the package declares, spelled as
# Chimera hands them to the core: it hands over every declared option, the
# ones nobody chose too. The gate's "game list" leg boots with these, so it
# follows waterbox.config instead of a copy of it.
#
# Usage: declared-options.py <waterbox.config> sets|json [name=value ...]
#   sets  "--set name=value ..." for run-native
#   json  a settings file for run-wbx, with "machine": "wii"
# A name=value after it replaces that option's default (a choice a project
# made).
import json
import sys

NINE = ("mmu", "widescreen_hack", "internal_resolution", "msaa", "ssaa", "anisotropy",
        "texture_filtering", "texture_cache", "gpu_texture_decoding")


def main():
    config, form, chosen = sys.argv[1], sys.argv[2], sys.argv[3:]
    declared = {s["name"]: s["default"] for s in json.load(open(config, encoding="utf-8"))["settings"]}
    options = {name: declared[name] for name in NINE}
    for pair in chosen:
        name, value = pair.split("=", 1)
        if name not in options:
            sys.exit("declared-options.py: %s is not one of the nine options" % name)
        options[name] = {"true": True, "false": False}.get(value, value) if isinstance(options[name], bool) else value
    if form == "sets":
        spell = lambda v: ("true" if v else "false") if isinstance(v, bool) else str(v)
        print(" ".join("--set %s=%s" % (name, spell(value)) for name, value in options.items()))
    elif form == "json":
        print(json.dumps(dict({"machine": "wii"}, **options)))
    else:
        sys.exit("declared-options.py: sets or json, not %s" % form)


if __name__ == "__main__":
    main()
