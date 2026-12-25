"""Reads what a Mach-O file says about itself: its architecture, minimum macOS, libraries, rpaths and UUID."""
import os
import struct

CPUS = {0x01000007: "x86_64", 0x0100000C: "arm64"}
LOAD_DYLIB = (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023)  # plain, weak, re-exported, lazy, upward


class MachO:
    def __init__(self, arch, minos, name, libs, rpaths, uuid):
        self.arch, self.minos, self.name, self.libs, self.rpaths, self.uuid = arch, minos, name, libs, rpaths, uuid


def _slice(data, start):
    magic, cpu, _, _, count, _ = struct.unpack_from("<6I", data, start)
    if magic != 0xFEEDFACF:
        raise ValueError("not a 64-bit Mach-O file")
    minos, name, libs, rpaths, uuid = (0, 0), None, [], [], None
    at = start + 32
    for _ in range(count):
        cmd, size = struct.unpack_from("<2I", data, at)

        def text(field):
            offset = struct.unpack_from("<I", data, at + field)[0]
            return data[at + offset:at + size].split(b"\0")[0].decode()

        if cmd in LOAD_DYLIB:
            libs.append(text(8))
        elif cmd == 0xD:  # LC_ID_DYLIB
            name = text(8)
        elif cmd == 0x8000001C:  # LC_RPATH
            rpaths.append(text(8))
        elif cmd == 0x1B:  # LC_UUID
            uuid = data[at + 8:at + 24].hex()
        elif cmd in (0x24, 0x32):  # LC_VERSION_MIN_MACOSX, LC_BUILD_VERSION
            version = struct.unpack_from("<I", data, at + (8 if cmd == 0x24 else 12))[0]
            minos = max(minos, (version >> 16, version >> 8 & 0xFF))
        at += size
    return MachO(CPUS.get(cpu, hex(cpu)), minos, name, libs, rpaths, uuid)


def read(path):
    """The file's slices, one for each architecture, or none if it isn't a Mach-O file."""
    if os.path.islink(path) or not os.path.isfile(path):
        return []
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] == b"\xcf\xfa\xed\xfe":
        return [_slice(data, 0)]
    if data[:4] == b"\xca\xfe\xba\xbe" and struct.unpack_from(">I", data, 4)[0] < 20:  # a Java class starts the same
        return [_slice(data, struct.unpack_from(">5I", data, 8 + 20 * i)[2])
                for i in range(struct.unpack_from(">I", data, 4)[0])]
    return []


def files(app):
    """Every Mach-O file in the app, with its slices."""
    for root, _, names in os.walk(os.path.join(app, "Contents")):
        for name in sorted(names):
            path = os.path.join(root, name)
            slices = read(path)
            if slices:
                yield path, slices


def inside(app, path, reference):
    """Whether a library reference or rpath of the file at path leads to something in the app."""
    for start, folder in (("@loader_path", os.path.dirname(path)), ("@executable_path", os.path.join(app, "Contents", "MacOS"))):
        if reference == start or reference.startswith(start + "/"):
            target = os.path.realpath(folder + reference[len(start):])
            return os.path.exists(target) and target.startswith(os.path.realpath(app) + os.sep)
    return False


def problems(app):
    """The references and rpaths that wouldn't work on another Mac."""
    found = []
    for path, slices in files(app):
        for part in slices:
            found += [f"{path} needs {lib}" for lib in part.libs
                      if not lib.startswith(("/usr/lib/", "/System/")) and not inside(app, path, lib)]
            found += [f"{path} has the rpath {rpath}" for rpath in part.rpaths if not inside(app, path, rpath)]
    return found
