"""Reads the names of the DLLs a Windows program or DLL needs, the delay-loaded ones too."""
import struct


def imports(path):
    """The DLL names, or None if it isn't a Windows program or DLL."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] != b"MZ":
        return None
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return None
    sections, optional_size = struct.unpack_from("<H12xH", data, pe + 6)
    optional = pe + 24
    directories = optional + (112 if struct.unpack_from("<H", data, optional)[0] == 0x20B else 96)
    table = [struct.unpack_from("<4I", data, optional + optional_size + 40 * i + 8) for i in range(sections)]

    def at(address):
        for size, start, raw_size, raw in table:
            if start <= address < start + max(size, raw_size):
                return address - start + raw
        raise ValueError(f"{path}: address {address:#x} is outside its sections")

    names = []
    for index, entry_size, field in ((1, 20, 12), (13, 32, 4)):  # imports, delay-loaded imports
        address = struct.unpack_from("<I", data, directories + 8 * index)[0]
        if not address:
            continue
        entry = at(address)
        while name := struct.unpack_from("<I", data, entry + field)[0]:
            start = at(name)
            names.append(data[start:data.index(b"\0", start)].decode())
            entry += entry_size
    return names
