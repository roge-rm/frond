#!/usr/bin/env python3
"""Sets the app's minimum macOS to the highest one its programs and libraries were built for.

usage: minimum-macos.py APP
"""
import os
import plistlib
import sys

import macho

app = sys.argv[1]
needs = {}
for path, slices in macho.files(app):
    for part in slices:
        needs.setdefault(part.arch, {}).setdefault(part.minos, []).append(os.path.basename(path))
if len(needs) != 1:
    sys.exit("minimum-macos: the app should be for one architecture, not " + (", ".join(sorted(needs)) or "none"))
(arch, versions), = needs.items()
for version in sorted(versions):
    print(f"{arch}, macOS {version[0]}.{version[1]}: {len(versions[version])} files, {versions[version][0]} and others")
highest = max(versions)
if highest == (0, 0):
    sys.exit("minimum-macos: no file says which macOS it needs")
plist = os.path.join(app, "Contents", "Info.plist")
with open(plist, "rb") as f:
    info = plistlib.load(f)
info["LSMinimumSystemVersion"] = f"{highest[0]}.{highest[1]}"
with open(plist, "wb") as f:
    plistlib.dump(info, f, sort_keys=False)
print("minimum macOS:", info["LSMinimumSystemVersion"])
