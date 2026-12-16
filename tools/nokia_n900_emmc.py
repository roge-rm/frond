"""Build the Nokia RX-51 eMMC user area from the Vanilla FIASCO extents."""

from hashlib import sha256
from io import BytesIO
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tarfile
from tempfile import TemporaryDirectory
from uuid import UUID

SECTOR = 512
MIB = 1024 * 1024
EMMC_SECTORS = 32_000_000_000 // SECTOR
PARTITIONS = (
    ("mydocs", 0x0c, 64, 56_631_296),
    ("home", 0x83, 56_631_360, 4_194_304),
    ("swap", 0x82, 60_825_664, 1_572_864),
)
HOME_EPOCH = "1269950322"
HOME_UUID = "52583531-0000-4000-8000-000000000002"
SWAP_UUID = "52583531-0000-4000-8000-000000000003"
HOME_PATH = re.compile(r"home(?:/[a-zA-Z0-9_. -]+)*")


def write_mbr(disk):
    def chs(lba):
        cylinder, track = divmod(lba, 64 * 32)
        if cylinder > 1023:
            return bytes((254, 255, 255))
        head, sector = divmod(track, 32)
        return bytes((head, (sector + 1) | ((cylinder >> 8) << 6), cylinder & 255))

    mbr = bytearray(SECTOR)
    for index, (_, kind, start, size) in enumerate(PARTITIONS):
        struct.pack_into("<B3sB3sII", mbr, 446 + 16 * index,
                         0, chs(start), kind, chs(start + size - 1), start, size)
    mbr[510:] = b"\x55\xaa"
    disk.write(mbr)


def write_mydocs(disk, stock, start, sectors):
    # Grow the two FATs while keeping cluster numbers, directory entries and
    # all file data. The firmware omits the unused tail of the original volume.
    bps, cluster_size, reserved, copies = struct.unpack_from("<HBHB", stock, 11)
    total, fat_size = struct.unpack_from("<II", stock, 32)
    info, backup = struct.unpack_from("<HH", stock, 48)
    old_data = reserved + copies * fat_size
    if (bps, cluster_size, reserved, copies, info, backup) != (SECTOR, 128, 32, 2, 1, 6):
        raise ValueError("unexpected Vanilla MyDocs FAT32 geometry")
    if bytes(stock[82:90]) != b"FAT32   " or bytes(stock[510:512]) != b"\x55\xaa":
        raise ValueError("invalid Vanilla MyDocs FAT32 boot sector")
    if not old_data * SECTOR < len(stock) <= total * SECTOR < sectors * SECTOR:
        raise ValueError("invalid Vanilla MyDocs extent length")
    if (len(stock) // SECTOR - old_data) % cluster_size or len(stock) % SECTOR:
        raise ValueError("Vanilla MyDocs extent ends inside a cluster")

    old_fat = stock[reserved * SECTOR:(reserved + fat_size) * SECTOR]
    if old_fat != stock[(reserved + fat_size) * SECTOR:old_data * SECTOR]:
        raise ValueError("Vanilla MyDocs FAT copies disagree")
    old_clusters = (total - old_data) // cluster_size
    stored_clusters = (len(stock) // SECTOR - old_data) // cluster_size
    if old_clusters + 2 > len(old_fat) // 4 or stored_clusters > old_clusters:
        raise ValueError("invalid Vanilla MyDocs FAT length")
    used = 0
    for number, (entry,) in enumerate(struct.iter_unpack("<I", old_fat), start=-2):
        if number < 0 or (entry & 0x0fffffff) == 0:
            continue
        if number >= stored_clusters:
            raise ValueError("Vanilla MyDocs allocates a cluster beyond the extent")
        used += 1

    entries_per_sector = SECTOR // 4
    fat_size = (sectors // cluster_size + 2 + entries_per_sector - 1) // entries_per_sector
    new_data = reserved + copies * fat_size
    clusters = (sectors - new_data) // cluster_size
    reserved_data = bytearray(stock[:reserved * SECTOR])
    for sector in (0, backup):
        struct.pack_into("<III", reserved_data, sector * SECTOR + 28, start, sectors, fat_size)
    for sector in (info, backup + info):
        offset = sector * SECTOR
        # Use the stock primary FSInfo structure for both copies.
        reserved_data[offset:offset + SECTOR] = stock[info * SECTOR:(info + 1) * SECTOR]
        struct.pack_into("<II", reserved_data, offset + 488, clusters - used, 0xffffffff)

    start_bytes = start * SECTOR
    disk.seek(start_bytes)
    disk.write(reserved_data)
    for copy in range(copies):
        disk.seek(start_bytes + (reserved + copy * fat_size) * SECTOR)
        disk.write(old_fat)
    disk.seek(start_bytes + new_data * SECTOR)
    for offset in range(old_data * SECTOR, len(stock), MIB):
        chunk = stock[offset:offset + MIB]
        if chunk == bytes(len(chunk)):
            disk.seek(len(chunk), os.SEEK_CUR)
        else:
            disk.write(chunk)


def home_members(archive):
    members = []
    seen = set()
    directories = set()
    for member in archive:
        name = member.name
        path = Path(name)
        if (not HOME_PATH.fullmatch(name) or any(piece in (".", "..") for piece in name.split("/"))
                or name in seen or (name != "home" and str(path.parent) not in directories)
                or (name == "home" and not member.isdir())
                or member.type not in (tarfile.DIRTYPE, tarfile.REGTYPE, tarfile.AREGTYPE)
                or member.pax_headers or member.issparse() or member.linkname
                or not 0 <= member.uid <= 0xffffffff or not 0 <= member.gid <= 0xffffffff
                or not 0 <= member.mode <= 0o7777 or not 0 <= member.mtime <= 0x7fffffff):
            raise ValueError(f"unsupported Vanilla home archive entry {name!r}")
        seen.add(name)
        if member.isdir():
            directories.add(name)
        members.append(member)
    if "home" not in directories or "home/preinstalled" not in directories:
        raise ValueError("missing Vanilla home directories")
    return members


def e2fs_tool(name):
    return shutil.which(name, path=os.environ.get("PATH", os.defpath) + ":/usr/sbin:/sbin") or name


def write_home_image(directory, stock, sectors):
    image = directory / "home.ext3"
    with image.open("wb") as stream:
        stream.truncate(sectors * SECTOR)
    commands = []
    with tarfile.open(fileobj=BytesIO(stock), mode="r:") as archive:
        members = home_members(archive)
        if any(stock[archive.offset:]):
            raise ValueError("unexpected data after the Vanilla home archive")
        for index, member in enumerate(members):
            guest = '"' + (member.name.removeprefix("home") or "/") + '"'
            if index and member.isdir():
                commands.append(f"mkdir {guest}")
            if member.isfile():
                filename = f"file-{index}"
                with archive.extractfile(member) as source:
                    (directory / filename).write_bytes(source.read())
                commands.append(f"write {filename} {guest}")

        # Set directory metadata after creating children. Use deterministic
        # atime and ctime values because the archive stores only mtime.
        for member in members:
            guest = '"' + (member.name.removeprefix("home") or "/") + '"'
            mode = member.mode | (0o40000 if member.isdir() else 0o100000)
            for field, value in (("mode", f"0{mode:o}"), ("uid", member.uid), ("gid", member.gid),
                                 ("mtime", f"@{member.mtime}"), ("atime", f"@{member.mtime}"),
                                 ("ctime", f"@{member.mtime}"), ("crtime", f"@{member.mtime}")):
                commands.append(f"set_inode_field {guest} {field} {value}")

    config = directory / "mke2fs.conf"
    config.write_text("[fs_types]\next3 = {\n    features = has_journal\n}\n", encoding="ascii")
    env = dict(os.environ, LC_ALL="C", TZ="UTC", MKE2FS_CONFIG=str(config.resolve()),
               E2FSPROGS_FAKE_TIME=HOME_EPOCH)
    subprocess.run(
        [e2fs_tool("mke2fs"), "-q", "-t", "ext3", "-T", "default", "-F", "-b", "4096", "-I", "256", "-i", "16384",
         "-m", "0", "-U", HOME_UUID, "-O", "none,has_journal,sparse_super,large_file,filetype,dir_index,ext_attr",
         "-E", f"lazy_itable_init=0,lazy_journal_init=0,hash_seed={HOME_UUID}", image.name],
        cwd=directory, env=env, check=True,
    )
    (directory / "home.debugfs").write_text("\n".join(commands) + "\n", encoding="ascii")
    result = subprocess.run([e2fs_tool("debugfs"), "-w", "-f", "home.debugfs", image.name],
                            cwd=directory, env=env, check=True, capture_output=True, text=True)
    # debugfs can return status zero after individual batch commands fail.
    errors = "\n".join(line for line in result.stderr.splitlines() if not line.startswith("debugfs "))
    if errors:
        raise ValueError(f"could not populate Vanilla ext3 home: {errors}")
    return image, len(members)


def copy_home(disk, image, start):
    with image.open("rb", buffering=0) as source:
        size = os.fstat(source.fileno()).st_size
        for offset in range(0, size, MIB):
            chunk = source.read(MIB)
            if chunk != bytes(len(chunk)):
                disk.seek(start * SECTOR + offset)
                disk.write(chunk)


def write_swap(disk, start, sectors):
    # Maemo's ARM kernel uses a 4 KiB page and the version 1 swap header.
    page_size = 4096
    header = bytearray(page_size)
    struct.pack_into("<III", header, 1024, 1, sectors * SECTOR // page_size - 1, 0)
    header[1036:1052] = UUID(SWAP_UUID).bytes
    header[-10:] = b"SWAPSPACE2"
    disk.seek(start * SECTOR)
    disk.write(header)


def build_emmc(folder, fat, home):
    with (folder / "emmc.img").open("wb") as disk:
        disk.truncate(EMMC_SECTORS * SECTOR)
        write_mbr(disk)
        _, _, start, sectors = PARTITIONS[0]
        write_mydocs(disk, fat, start, sectors)
        _, _, start, sectors = PARTITIONS[1]
        with TemporaryDirectory(dir=folder, prefix=".home-") as directory:
            image, members = write_home_image(Path(directory), home, sectors)
            copy_home(disk, image, start)
        _, _, start, sectors = PARTITIONS[2]
        write_swap(disk, start, sectors)

    return {
        "size": EMMC_SECTORS * SECTOR,
        "sector_size": SECTOR,
        "partitions": [
            {"name": name, "type": kind, "start_sector": start, "sectors": sectors}
            for name, kind, start, sectors in PARTITIONS
        ],
        "mydocs_extent_sha256": sha256(fat).hexdigest(),
        "home_tar_sha256": sha256(home).hexdigest(),
        "home_tar_members": members,
    }
