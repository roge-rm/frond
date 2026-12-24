#!/usr/bin/env python3
"""Records which libraries a package carries and exactly which builds they came from, in libraries.tsv.

usage: library_list.py windows PACKAGE LICENCES       in MSYS2, after the DLLs are copied in
       library_list.py mac APP LIB_PREFIX LICENCES    Homebrew's prefix or a conda-forge environment
       library_list.py android|deb FILE               the libraries Frond builds itself, from the build scripts
       library_list.py commit                         the commit libraries.tsv will name

tools/appimage/stage.py uses it for the AppImages. packaging/library-sources.py reads the lists to fetch the
matching source. A library that isn't from any known package is an error.

libraries.tsv starts with the commit the package was built from and has a tab between its columns: the file in the
package ("-" for one linked into Frond's programs), its identity (see identity()), where it came from (msys2, homebrew,
conda-forge, debian or upstream), the package and version, the source package and version, and for conda-forge and
upstream the download with its sha256 (tar: for that of the tar inside it).
"""
import collections
import hashlib
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path[:0] = [os.path.join(HERE, "macos")]
import macho  # noqa: E402

NAME = "libraries.tsv"
Library = collections.namedtuple("Library", "file identity origin package version source source_version ref")
OURS = {"windows": ("installer-shims",), "mac": ("frond", "frond-68k", "frond-desktop")}


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def build_id(path):
    """The GNU build ID of a 64-bit little-endian ELF file, which strip and patchelf leave alone."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:6] != b"\x7fELF\x02\x01":
        return None
    start, = struct.unpack_from("<Q", data, 0x20)
    size, count = struct.unpack_from("<2H", data, 0x36)
    for i in range(count):
        kind, _, offset, _, _, length = struct.unpack_from("<2I4Q", data, start + i * size)
        end = offset + length
        while kind == 4 and offset + 12 <= end:  # PT_NOTE
            name, desc, note = struct.unpack_from("<3I", data, offset)
            at = offset + 12 + (name + 3 & ~3)
            if note == 3 and data[offset + 12:offset + 16] == b"GNU\0":
                return data[at:at + desc].hex()
            offset = at + (desc + 3 & ~3)
    return None


def is_elf(path):
    with open(path, "rb") as f:
        return f.read(4) == b"\x7fELF"


def identity(path):
    """What ties a library in a package to the distributor's file: the build ID of an ELF file, the UUIDs of a
    Mach-O file (packaging changes the rest of it) or the sha256 of a DLL. None for any other file."""
    if os.path.islink(path) or not os.path.isfile(path):
        return None
    with open(path, "rb") as f:
        magic = f.read(4)
    if magic == b"\x7fELF":
        return build_id(path)
    if magic[:2] == b"MZ":
        return sha256(path)
    return ",".join(part.uuid or "" for part in macho.read(path)) or None


def bundled(kind, package):
    """The libraries in an unpacked package, by their path in it."""
    found = {}
    for root, _, names in os.walk(package):
        for name in names:
            path = os.path.join(root, name)
            relative = os.path.relpath(path, package).replace("\\", "/")
            if kind == "windows":
                wanted = name.lower().endswith(".dll") and relative.split("/")[0] not in OURS["windows"]
            elif kind == "mac":
                wanted = macho.read(path) and not (relative.startswith("Contents/MacOS/") and name in OURS["mac"])
            else:
                wanted = (".so" in name or name == "mtools") and not os.path.islink(path) and is_elf(path)
            if wanted:
                found[relative] = path
    return found


def match(kind, package, candidates):
    """Finds each library's own package among candidates, {file name: [(path, make a Library)]}."""
    libraries, problems = [], []
    for relative, path in sorted(bundled(kind, package).items()):
        name = os.path.basename(path)
        mine = identity(path)
        for original, make in candidates.get(name.lower() if kind == "windows" else name, []):
            if mine and identity(os.path.realpath(original)) == mine:
                libraries.append(make(relative, mine))
                break
        else:
            problems.append(f"{relative} isn't the same as any installed package's")
    if problems or not libraries:
        sys.exit("library_list: " + "\nlibrary_list: ".join(problems or ["no libraries in " + package]))
    return libraries


def windows(package, msys, prefix="ucrt64"):
    candidates = collections.defaultdict(list)
    local = os.path.join(msys, "var/lib/pacman/local")
    for folder in sorted(os.listdir(local)):
        if not os.path.isdir(os.path.join(local, folder)):  # ALPM_DB_VERSION
            continue
        with open(os.path.join(local, folder, "desc"), encoding="utf-8") as f:
            desc = dict(re.findall(r"^%(\w+)%\n(.+)$", f.read(), re.M))
        with open(os.path.join(local, folder, "files"), encoding="utf-8") as f:
            files = f.read().splitlines()

        def make(relative, mine, desc=desc):
            return Library(relative, mine, "msys2", desc["NAME"], desc["VERSION"], desc.get("BASE", desc["NAME"]), desc["VERSION"], "-")

        for name in files:
            if name.startswith(prefix + "/") and name.lower().endswith(".dll"):
                candidates[os.path.basename(name).lower()].append((os.path.join(msys, name), make))
    return match("windows", package, candidates)


def mac(app, prefix):
    candidates = collections.defaultdict(list)
    wanted = {os.path.basename(path) for path in bundled("mac", app).values()}
    if os.path.isdir(os.path.join(prefix, "conda-meta")):
        for name in sorted(os.listdir(os.path.join(prefix, "conda-meta"))):
            if not name.endswith(".json"):
                continue
            with open(os.path.join(prefix, "conda-meta", name), encoding="utf-8") as f:
                meta = json.load(f)

            def make(relative, mine, meta=meta):
                version = f"{meta['version']}-{meta['build']}"
                return Library(relative, mine, "conda-forge", meta["name"], version, meta["name"], version, f"{meta['url'].split('#')[0]}#sha256:{meta['sha256']}")

            for path in meta["files"]:
                if os.path.basename(path) in wanted:
                    candidates[os.path.basename(path)].append((os.path.join(prefix, path), make))
    else:
        cellar = os.path.join(prefix, "Cellar")
        for formula in sorted(os.listdir(cellar)):
            for version in sorted(os.listdir(os.path.join(cellar, formula))):

                def make(relative, mine, formula=formula, version=version):
                    return Library(relative, mine, "homebrew", formula, version, formula, version, "-")

                for root, _, names in os.walk(os.path.join(cellar, formula, version)):
                    for name in wanted.intersection(names):
                        candidates[name].append((os.path.join(root, name), make))
    return match("mac", app, candidates)


def debian(originals):
    """The libraries of an AppImage, {path in the AppDir: where it was copied from}. Runs where dpkg has them installed."""
    libraries, packages = [], {}
    for relative, original in sorted(originals.items()):
        original = str(original)
        for path in (original, original.removeprefix("/usr")):  # merged /usr: dpkg may know it by either name
            result = subprocess.run(["dpkg", "-S", path], capture_output=True, text=True)
            if result.returncode == 0:
                break
        else:
            raise SystemExit(f"library_list: no package has {original}")
        owner = result.stdout.split(": ")[0]
        if owner not in packages:
            packages[owner] = subprocess.check_output(
                ["dpkg-query", "-W", "-f", "${Package}:${Architecture}\t${Version}\t${source:Package}\t${source:Version}", owner], text=True).split("\t")
        libraries.append(Library(relative, identity(os.path.realpath(original)) or "-", "debian", *packages[owner], "-"))
    return libraries


def script(path):
    spec = importlib.util.spec_from_file_location("script", os.path.join(ROOT, path))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def upstream(kind):
    """The libraries Frond builds itself from pinned downloads, for the android, deb or appimage package."""
    def add(name, version, url, digest, file="-"):
        libraries.append(Library(file, "-", "upstream", name, version, name, version, f"{url}#{'' if digest.startswith('tar:') else 'sha256:'}{digest}" if url else "-"))

    libraries = []
    bluetooth, codecs = script("android/build-bluetooth.py"), script("android/build-maemo-codecs.py")
    if bluetooth.REVISION != script("tools/build-bluetooth-provider.py").REVISION:
        raise SystemExit("library_list: Android's BlueZ isn't the desktop's")
    if kind == "android":
        network = script("android/build-network.py")
        for name, url, digest in network.SOURCES:
            add(*re.fullmatch(r"(.+?)-v?([0-9a-f][0-9a-f.]*)", name).groups(), url, digest)
        with open(network.__file__, encoding="utf-8") as f:
            add("pcre2", re.search(r"subprojects/pcre2-([\d.]+)/", f.read()).group(1), None, None)  # from GLib's own wrap file
        with open(os.path.join(ROOT, "android/app/build.gradle.kts"), encoding="utf-8") as f:
            gradle = f.read()
        for name, key in (("SDL2", "sdl"), ("SDL2_image", "sdlImage")):
            version = re.search(rf'val {key}Version = "(.+)"', gradle).group(1)
            url = re.search(rf'val {key}Url =\s+"(.+)"', gradle).group(1).replace(f"${key}Version", version)
            add(name, version, url, re.search(rf'val {key}Sha256 = "(.+)"', gradle).group(1), f"lib{name}.so")
        files = ("libbtvirt.so", "libfrond-bluetooth-phone.so")
    else:
        files = ("usr/lib/frond/btvirt", "usr/lib/frond/bluetooth-phone")
    for file in files:
        add("bluez", bluetooth.REVISION, bluetooth.URL, bluetooth.SHA256, file)
    for spec in (codecs.ILBC,) if kind == "deb" else (codecs.ILBC, codecs.FFMPEG, codecs.FAAD):
        add(*spec[0].split("-"), *spec[1:])
    if kind == "appimage":
        for name, version, url, digest in script("tools/appimage/make-appimage.py").RUNTIME_SOURCES:
            add(name, version, url, digest)
        add(*script("tools/appimage/build-curl.py").CURL, "usr/lib/libcurl.so.4")
    return libraries


def commit():
    """The commit being packaged, with "-changed" after it if the tree has changes. FROND_COMMIT is for a container without
    git, and CI sets GITHUB_SHA."""
    given = os.environ.get("FROND_COMMIT") or os.environ.get("GITHUB_SHA")
    if given:
        return given
    git = ["git", "-C", ROOT]
    try:
        head = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip()
        changed = subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=no"], text=True, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError):
        return "unknown"
    return head + ("-changed" if changed else "")


def commit_of(path):
    with open(path, encoding="utf-8") as f:
        return next((line.split()[-1] for line in f if line.startswith("# commit ")), None)


def write(path, libraries):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"# commit {commit()}\n")
        f.write("# " + "\t".join(Library._fields) + "\n")
        f.writelines("\t".join(library) + "\n" for library in libraries)
    print(f"{path}: {len(libraries)} libraries from {len({library.source for library in libraries})} source packages")


def read(path):
    with open(path, encoding="utf-8") as f:
        return [Library(*line.rstrip("\n").split("\t")) for line in f if line.strip() and not line.startswith("#")]


def main(kind, *args):
    if kind == "windows":
        package, licences = args
        msys = subprocess.run(["cygpath", "-m", "/"], capture_output=True, text=True, check=True).stdout.strip()
        # MSYS2 hands /ucrt64 to Windows programs as a full path, D:/msys64/ucrt64.
        prefix = os.environ.get("MSYSTEM_PREFIX", "/ucrt64").rstrip("/").split("/")[-1]
        write(os.path.join(licences, NAME), windows(package, msys, prefix))
    elif kind == "mac":
        app, prefix, licences = args
        write(os.path.join(licences, NAME), mac(app, prefix))
    elif kind in ("android", "deb"):
        write(args[0], upstream(kind))
    elif kind == "commit":
        print(commit())
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(*sys.argv[1:])
