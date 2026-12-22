#!/usr/bin/env python3
"""Fails if a library in a built package has no entry in licences/index.tsv, or an entry's text is missing.

usage: check-licences.py mac|windows PACKAGE LICENCES

index.tsv has a tab between its columns: the licence files, the name, the licence, the packages it is for
(d the desktop, a Android, m the Mac app, w the Windows package) and the library names the entry covers,
as short_name() gives them.
"""
import fnmatch
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "macos"))
import macho  # noqa: E402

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


def main(platform, package, licences):
    covered, problems = {}, []
    with open(os.path.join(licences, "index.tsv"), encoding="utf-8") as f:
        for line in f:
            fields = line.rstrip("\r\n").split("\t")
            if len(fields) < 4 or not set(fields[3]) & {"d", platform[0]}:
                continue
            problems += [f"{fields[1]}: {name} is missing from {licences}" for name in fields[0].split(",")
                         if not os.path.isfile(os.path.join(licences, name))]
            if platform[0] in fields[3] and len(fields) > 4:
                covered.update((pattern, fields[1]) for pattern in fields[4].split(","))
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
