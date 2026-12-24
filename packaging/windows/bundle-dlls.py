#!/usr/bin/env python3
"""Copies the UCRT64 DLLs a package's programs, DLLs and plugins need (and the ones those need) into it.
Fails if one of them needs a DLL that is neither in the package nor part of Windows.

usage: bundle-dlls.py PACKAGE
"""
import os
import shutil
import subprocess
import sys

import pe

# Runtimes other programs install into System32, so a new Windows doesn't have them.
NOT_WINDOWS = ("msvcp", "vcruntime", "concrt", "vcomp", "vccorlib", "mfc", "atl1", "python")


def folder(*cygpath):
    path = subprocess.run(["cygpath", "-m", *cygpath], capture_output=True, text=True, check=True).stdout.strip()
    names = {name.lower(): os.path.join(path, name) for name in os.listdir(path)}
    if not names:
        sys.exit("bundle-dlls: nothing in " + path)
    return names


def part_of_windows(name):
    # The api-ms-win names are answered by Windows itself, there are no files for some of them.
    return name.startswith(("api-ms-win-", "ext-ms-win-")) or (name in system and not name.startswith(NOT_WINDOWS))


dest = sys.argv[1]
ucrt64 = folder(os.environ.get("MSYSTEM_PREFIX", "/ucrt64") + "/bin")
system = folder("-S")
queue = [os.path.join(root, name) for root, _, names in os.walk(dest) for name in names
         if name.lower().endswith((".dll", ".exe"))]
bundled = {name.lower() for name in os.listdir(dest)}
missing = []


def bundle(name):
    target = os.path.join(dest, os.path.basename(ucrt64[name]))
    shutil.copy(ucrt64[name], target)
    bundled.add(name)
    queue.append(target)


while queue:
    path = queue.pop()
    beside = {name.lower() for name in os.listdir(os.path.dirname(path))}
    for needed in pe.imports(path) or []:
        name = needed.lower()
        if name in bundled or name in beside:
            continue
        if name in ucrt64:
            bundle(name)
        elif not part_of_windows(name):
            missing.append(f"{os.path.relpath(path, dest)} needs {needed}")
    # SDL2 there is sdl2-compat, which loads SDL3 when it starts, so it isn't in the import list.
    if os.path.basename(path).lower() == "sdl2.dll" and "sdl3.dll" in ucrt64 and "sdl3.dll" not in bundled:
        bundle("sdl3.dll")
if missing:
    sys.exit("bundle-dlls: " + "\nbundle-dlls: ".join(missing))
print(f"DLLs beside the programs: {sum(name.endswith('.dll') for name in bundled)}")
