#!/usr/bin/env python3
import hashlib
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile


IMPORTER = Path(__file__).resolve().parents[1] / "tools/treo650-import.py"
read_dblk = runpy.run_path(str(IMPORTER))["dblk_contents"]
FIXTURES = {
    "1_12": {
        "ace-htc-tpl.zip": "6ee0ad571cc3add23b919814f4a24cfc6d97ebf75531c523cc06295d0446f8f9",
        "ace-ipl-cvt1": "769414dbe3ee8d995d7b720332770b1080924d4dedc6e6fcd1897469ddd3e2e8",
        "ace-ipl-cvt2": "f4fd1424a43fc6cbd631835f4f31ddab913fb7250eb9827abee30fb5218285f5",
        "ace-ipl-dvt": "180a8841a9f6b8cb3af65dfa55c6efc04a3d1b4464006e7ce171ea6c80c3326f",
        "ace-ipl-evt": "393ff5e30cf09dc80c03402e0cb7c78035b17ecc7674a04866d1208c96217b37",
        "ace-palmos-tpl.zip": "e285cf1c6a3ef5cc5de90461c56947f158ed584b3205a0457e2cff2f196e68c5",
        "ace-palmos.zip": "3cf0e93439884f574229b8b3eb71f6a8c3c20453994b28c5aba6b6de17f310b6",
        "ace-spl": "b471b3be93f35d48d6af1e1cc48fa6cb3812f6b4b68ed21dc5cc7cdb2ed925e6",
        "CDMAFirmwareUpdaterApp_Device.prc": "bc2a55f7b20ab3d1e93e3c52dd7c95979d9958a4d2f1d39827c4b50d95213951",
    },
    "1_20_LAP": {
        "ace-htc-tpl.zip": "8afe0f35766f68b5cd5da180da07265fcba767086b3b4201ceaad51ceec62b43",
        "ace-ipl-cvt1": "6bd2d830eb64b1c997beeadcbfb767b4059ce8a55695783db6c38f01d9039456",
        "ace-ipl-cvt2": "ea2b84a35f4d7b8702cf41fb0d49b82d35e9f29b2d3aa3ef079545cd29fcd4cf",
        "ace-ipl-dvt": "76fe33d392a9f5576ae07c5d3df9ffb96a88a268afecc2c75ce9109a69bf7b9d",
        "ace-ipl-evt": "68083269b50f14e49e029835b78f11804459fb622a22cb69752ec870d507fe57",
        "ace-palmos-tpl.zip": "4da67544b3263db39b068d52861983e9b57d91f95e49edf2121bbe7ccd68198e",
        "ace-palmos.zip": "e2de90c9f6e84d9288e86a1e119961becbe49be015268d1751a171cb6ea0feb0",
        "ace-spl": "fc4d8842bf58561042181d38f3edabc45d76472f720d6c4040dbd608b2fcd069",
        "FirmwareFlasher.pdb": "f4812acbd8ceddc9ae68d7562a8f3bb11916e16026732093cb487d76e71e85e7",
        "FirmwareParamInd.pdb": "c7058e511b6adbc2e9114d79a77e7577f40e62eb8c01f3be5d94352e0f1540fc",
        "FirmwarePatch.pdb": "13030325493c78e1db2e38a920025c9dc6b4e447cb1fbf5689231f365de6019b",
        "FirmwarePatch2.pdb": "a0d3ec0ba6f541c03bb560c71b03e6b989df26e8ed7b0c8ec699f0f882ab858e",
        "FirmwareStackRel.pdb": "560e7688b10a68850b2be0f4df354731766f061b7750a78a13c108256a622246",
    },
}


class ImportTest(unittest.TestCase):
    def test_dblk_table(self):
        pdb = bytearray(96)
        pdb[60:68] = b"datahROM"
        struct.pack_into(">H", pdb, 76, 2)
        struct.pack_into(">I", pdb, 78, 96)
        struct.pack_into(">I", pdb, 86, 106)
        pdb += b"DBLK\0\0\0\x02abDBLK\0\0\0\x03cde"
        self.assertEqual(read_dblk(pdb, "test.pdb"), b"abcde")
        for offset, value in ((78, 93), (86, 96), (86, 120), (100, 3), (110, 30)):
            corrupt = pdb.copy()
            struct.pack_into(">I", corrupt, offset, value)
            with self.subTest(offset=offset, value=value), self.assertRaises(ValueError):
                read_dblk(corrupt, "test.pdb")

    def test_reject_non_updater_without_output(self):
        with tempfile.TemporaryDirectory(prefix="frond-treo650-test-") as directory:
            source = Path(directory) / "unrelated.zip"
            dest = Path(directory) / "out"
            source.write_bytes(b"unrelated data")
            result = subprocess.run(
                [sys.executable, IMPORTER, source, dest], capture_output=True, check=False,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"Palm Treo 650 updater EXE or ZIP", result.stderr)
            self.assertFalse(dest.exists())

    @unittest.skipUnless(os.environ.get("TREO650_UPDATERS"), "set TREO650_UPDATERS to check both updaters")
    def test_private_updaters(self):
        fixtures = Path(os.environ["TREO650_UPDATERS"])
        with tempfile.TemporaryDirectory(prefix="frond-treo650-test-") as directory:
            scratch = Path(directory)
            for version, expected in FIXTURES.items():
                stem = f"Treo_650_Updater_{version}"
                source_zip = fixtures / f"{stem}.zip"
                source_exe = scratch / f"{stem}.exe"
                with ZipFile(source_zip) as archive:
                    source_exe.write_bytes(archive.read(source_exe.name))
                for source in (source_zip, source_exe):
                    with self.subTest(updater=source.name):
                        dest = scratch / f"{source.name}.out"
                        subprocess.run([sys.executable, IMPORTER, source, dest], check=True)
                        actual = {
                            piece.name: hashlib.sha256(piece.read_bytes()).hexdigest()
                            for piece in dest.iterdir()
                        }
                        self.assertEqual(actual.pop("ace-ipl"), expected["ace-ipl-cvt2"])
                        self.assertEqual(actual, expected)
                        self.assertEqual(dest.stat().st_mode & 0o777, 0o700)


if __name__ == "__main__":
    unittest.main()
