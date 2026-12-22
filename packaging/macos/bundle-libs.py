#!/usr/bin/env python3
"""Makes the app self-contained: copies the libraries the cores and everything in the app
need into Contents/Frameworks, points every reference at them and removes the rpaths that lead out of the app.

usage: bundle-libs.py APP LIB_PREFIX CORE...
"""
import glob, os, re, shutil, subprocess, sys

import macho

app, prefix = sys.argv[1], sys.argv[2]
cores = sys.argv[3:]
frameworks = os.path.join(app, "Contents", "Frameworks")
os.makedirs(frameworks, exist_ok=True)
REF = "@executable_path/../Frameworks/"

def deps(path):
    return list(dict.fromkeys(lib for part in macho.read(path) for lib in part.libs))

def system(lib):
    return lib.startswith(("/usr/lib/", "/System/", "@executable_path/", "@loader_path/"))

def find_lib(name):
    for pattern in (prefix + "/opt/*/lib/" + name, prefix + "/lib/" + name):
        hits = glob.glob(pattern)
        if hits:
            return os.path.realpath(hits[0])
    return None

def copy_in(real):
    dest = os.path.join(frameworks, os.path.basename(real))
    if not os.path.exists(dest):
        shutil.copy(real, dest)
        os.chmod(dest, 0o755)
        subprocess.run(["install_name_tool", "-id", REF + os.path.basename(real), dest], check=True)
    return dest

# macdeployqt misses the Qt modules Homebrew keeps in their own folders (QtSvg).
def copy_framework(name):
    for pattern in (prefix + "/opt/*/lib/" + name, prefix + "/lib/" + name):
        for hit in glob.glob(pattern):
            shutil.copytree(os.path.realpath(hit), os.path.join(frameworks, name), symlinks=True,
                            ignore=shutil.ignore_patterns("Headers", "*.prl"))
            return True
    return False

def retarget(path, old, new):
    subprocess.run(["install_name_tool", "-change", old, new, path], check=True)

def fix(path):
    for lib in deps(path):
        absent = lib.startswith("@") and not macho.inside(app, path, lib)
        if system(lib) and not absent:
            continue
        if ".framework/" in lib:
            # NAME.framework/Versions/A/NAME, whatever comes before it.
            inner = re.search(r"[^/]+\.framework/.*", lib).group(0)
            dest = os.path.join(frameworks, inner)
            if not os.path.exists(dest) and not copy_framework(inner.split("/")[0]):
                print("not found:", lib, "for", path)
                continue
            os.chmod(dest, 0o755)
            retarget(path, lib, REF + inner)
            if dest not in seen:
                seen.add(dest)
                queue.append(dest)
            continue
        name = os.path.basename(lib)
        if os.path.exists(os.path.join(frameworks, name)):
            real = os.path.join(frameworks, name)
        else:
            real = lib if lib.startswith("/") and os.path.exists(lib) else find_lib(name)
        if real is None:
            print("not found:", lib, "for", path)
            continue
        real = os.path.realpath(real)
        dest = copy_in(real)
        retarget(path, lib, REF + os.path.basename(dest))
        if dest not in seen:
            seen.add(dest)
            queue.append(dest)

seen = set()
queue = cores + [p for p, _ in macho.files(app) if p not in cores]
# SDL2 there is sdl2-compat, which loads SDL3 with dlopen when it starts, so it isn't in the link list.
sdl3 = find_lib("libSDL3.0.dylib")
if sdl3:
    queue.append(copy_in(sdl3))
    link = os.path.join(frameworks, "libSDL3.dylib")  # the name sdl2-compat looks for next to libSDL2
    if not os.path.lexists(link):
        os.symlink(os.path.basename(sdl3), link)
queue = [os.path.abspath(p) if not os.path.isabs(p) else p for p in queue]
while queue:
    fix(queue.pop())

# An rpath may only lead to a folder in the app, not to where the library was built or installed.
for p, parts in list(macho.files(app)):
    for rpath in dict.fromkeys(r for part in parts for r in part.rpaths):
        if not macho.inside(app, p, rpath):
            os.chmod(p, 0o755)
            subprocess.run(["install_name_tool", "-delete_rpath", rpath, p], check=True)

# Everything in the app may only use the system's libraries and the ones in the app.
problems = macho.problems(app)
if problems:
    sys.exit("\n".join(problems))
