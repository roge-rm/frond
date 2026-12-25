#!/usr/bin/env python3
"""Fails if a library in a built package has no entry in licences/index.tsv, or an entry's text is missing.

An AppImage has its libraries' notices in share/doc/bundled instead: the Debian ones, and those of the entries for i.
For an AppImage, a deb and the APK it also checks that the package has every notice of its entries (missing_notices()).

usage: check-licences.py mac|windows|appimage|deb|apk PACKAGE LICENCES

PACKAGE is the unpacked package and LICENCES the folder with index.tsv.

index.tsv has a tab between its columns: the licence files, the name, the licence, the packages it is for
(d the desktop, a Android, m the Mac app, w the Windows package, i the AppImages) and the library names the entry covers,
as short_name() gives them.
"""
import fnmatch
import os
import re
import sys

sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "macos"), os.path.dirname(os.path.abspath(__file__))]
import macho  # noqa: E402
import library_list  # noqa: E402

LISTS = {"appimage": "usr/share/doc/bundled", "deb": "usr/share/doc/frond", "apk": "assets/licences"}  # where libraries.tsv is
OURS = {"mac": ("frond", "frond-68k", "frond-desktop"), "windows": ("installer-shims",)}


def short_name(path):
    # libicuuc.79.dylib is icuuc, libssl-4-x64.dll is ssl, Qt6Core.dll and libQt6Core.6.dylib are qtcore.
    name = re.sub(r"\.(dylib|dll)$", "", os.path.basename(path).lower())
    name = re.sub(r"([-.]\d[\d.]*)+(-x64)?$", "", name)
    return re.sub(r"^qt6", "qt", name.removeprefix("lib"))


def libraries(platform, package):
    if platform == "mac":
        paths = [path for path, _ in macho.files(package)]
        return [p for p in paths if not (os.path.basename(os.path.dirname(p)) == "MacOS" and os.path.basename(p) in OURS["mac"])]
    return [os.path.join(root, name) for root, _, names in os.walk(package) for name in names
            if name.lower().endswith(".dll") and os.path.relpath(root, package).replace("\\", "/").split("/")[0] not in OURS["windows"]]


def entries(index):
    """The lines of index.tsv: (files, name, packages, library names)."""
    with open(index, encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\r\n").split("\t")
            if len(fields) >= 4:
                yield fields[0].split(","), fields[1], fields[3], fields[4].split(",") if len(fields) > 4 else []


def missing_notices(kind, package, libraries, index):
    """What's wrong with the notices in an unpacked "deb", "appimage" or "apk", given its libraries.tsv."""
    notices = os.path.join(package, "assets/licences" if kind == "apk" else "usr/share/doc/frond")
    bundled = os.path.join(package, "usr/share/doc/bundled")
    problems, covered = [], {}
    for files, title, packages, names in entries(index):
        if ("a" if kind == "apk" else "d") in packages:
            problems += [f"{title}: {name} is missing from {os.path.relpath(notices, package)}" for name in files
                         if not os.path.isfile(os.path.join(notices, name))]
            covered.update((name, None) for name in names)
        elif kind == "appimage" and "i" in packages:
            covered.update((name, bundled) for name in names)
    for library in libraries:
        name = library.package.split(":")[0]
        if library.origin == "upstream":
            name = name.lower()
            entry = next((covered[n] or "" for n in (name, name.removeprefix("lib")) if n in covered), None)
            if entry is None:
                problems.append(f"{name} has no entry in licences/index.tsv")
                continue
        else:
            entry = bundled
        if entry and not os.path.isfile(os.path.join(entry, name, "copyright")):
            problems.append(f"{name} has no notice in {os.path.relpath(bundled, package)}")
    return sorted(set(problems))


def main(platform, package, licences):
    index = os.path.join(licences, "index.tsv")
    if platform in LISTS:
        found = library_list.read(os.path.join(package, LISTS[platform], library_list.NAME))
        problems = missing_notices(platform, package, found, index) if found else ["no libraries in " + package]
        if problems:
            sys.exit("check-licences: " + "\ncheck-licences: ".join(problems))
        print(f"licences: {len(found)} libraries, all with notices")
        return
    code = {"mac": "m", "windows": "w"}[platform]
    covered, problems = {}, []
    for files, title, packages, names in entries(index):
        if not set(packages) & {"d", code}:
            continue
        problems += [f"{title}: {name} is missing from {licences}" for name in files if not os.path.isfile(os.path.join(licences, name))]
        if code in packages:
            covered.update((pattern, title) for pattern in names)
    found = libraries(platform, package)
    if not found:
        problems.append("no libraries found in " + package)
    used = set()
    for path in sorted(found):
        names = {entry for pattern, entry in covered.items() if fnmatch.fnmatchcase(short_name(path), pattern)}
        used |= names
        if not names:
            problems.append(f"{os.path.relpath(path, package)} ({short_name(path)}) has no entry in licences/index.tsv")
    if problems:
        sys.exit("check-licences: " + "\ncheck-licences: ".join(problems))
    print(f"licences: {len(found)} libraries, all covered by {len(used)} entries: " + ", ".join(sorted(used)))


if __name__ == "__main__":
    main(*sys.argv[1:4])
