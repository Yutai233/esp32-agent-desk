import hashlib
import json
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

from tools import package_firmware_release as release


class PackageFirmwareReleaseTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.build = Path(temporary.name) / "build"
        self.out = Path(temporary.name) / "dist"
        self.build.mkdir()
        self.version = "v0.10.999"
        # Deliberately use a different app offset: the ZIP must follow the build metadata.
        self.images = {
            "bootloader": ("0x0", "bootloader/bootloader.bin"),
            "partition-table": ("0x8000", "partition_table/partition-table.bin"),
            "app": ("0x20000", "desk.bin"),
        }
        self.metadata = {
            "flash_settings": {"flash_mode": "dio", "flash_size": "16MB", "flash_freq": "80m"},
            "extra_esptool_args": {"chip": "esp32s3"},
            "flash_files": dict(self.images.values()),
        }
        for role, (offset, name) in self.images.items():
            path = self.build / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(role.encode())
            self.metadata[role] = {"offset": offset, "file": name, "encrypted": "false"}
        self.write_metadata()
        self.project = {
            "target": "esp32s3", "git_revision": "v5.5.6",
            "project_version": self.version, "app_bin": "desk.bin",
        }
        self.write_project()
        self.write_app(self.version)

    def write_metadata(self):
        (self.build / "flasher_args.json").write_text(json.dumps(self.metadata), encoding="utf-8")

    def write_project(self):
        (self.build / "project_description.json").write_text(json.dumps(self.project), encoding="utf-8")

    def write_app(self, version, idf_version=b"v5.5.6", chip_id=9):
        header = bytearray(176)
        header[0] = 0xE9
        header[12:14] = chip_id.to_bytes(2, "little")
        header[32:36] = bytes.fromhex("3254cdab")
        encoded = version.encode("ascii")
        header[48:48 + len(encoded)] = encoded
        header[144:144 + len(idf_version)] = idf_version
        (self.build / "desk.bin").write_bytes(header)

    def test_bundle_and_manifest_preserve_build_offsets(self):
        release.package(self.build, self.out, self.version)
        bundle_path = self.out / "esp32-agent-desk-waveshare-2.16.zip"
        self.assertEqual(json.loads((self.out / "firmware-manifest.json").read_text()), {
            "schema": 1,
            "version": self.version,
            "board": "waveshare-esp32-s3-touch-amoled-2.16",
            "asset": bundle_path.name,
            "sha256": hashlib.sha256(bundle_path.read_bytes()).hexdigest(),
        })
        with ZipFile(bundle_path) as bundle:
            self.assertIsNone(bundle.testzip())
            self.assertEqual(bundle.read("flash_args").decode().splitlines(), [
                "--flash_mode dio --flash_size 16MB --flash_freq 80m",
                "0x0 bootloader/bootloader.bin",
                "0x8000 partition_table/partition-table.bin",
                "0x20000 desk.bin",
            ])
            for _, name in self.images.values():
                self.assertEqual(bundle.read(name), (self.build / name).read_bytes())
            self.assertIn("| `0x20000` | `desk.bin` |", bundle.read("README.md").decode())
        with self.assertRaisesRegex(ValueError, "already exist"):
            release.package(self.build, self.out, self.version)

    def test_noncanonical_versions_are_rejected(self):
        for version in ("dev", "1.2.3", "v01.2.3", "v1.2.1000", "v1.2.3-rc.1", "v1.2.3\n"):
            with self.subTest(version=version), self.assertRaisesRegex(ValueError, r"vX\.Y\.Z"):
                release.package(self.build, self.out, version)
        self.assertFalse(self.out.exists())

    def test_cannot_relabel_dev_image_using_release_metadata(self):
        self.write_app("dev")
        with self.assertRaisesRegex(ValueError, "application version stamp"):
            release.package(self.build, self.out, self.version)
        self.assertFalse(self.out.exists())

    def test_rejects_other_toolchain(self):
        self.project["git_revision"] = "v5.5.5"
        self.write_project()
        with self.assertRaisesRegex(ValueError, r"ESP-IDF v5\.5\.6"):
            release.package(self.build, self.out, self.version)
        self.project["git_revision"] = "v5.5.6"
        self.write_project()
        self.write_app(self.version, idf_version=b"v5.5.5")
        with self.assertRaisesRegex(ValueError, r"application image must use ESP-IDF v5\.5\.6"):
            release.package(self.build, self.out, self.version)

    def test_rejects_mismatched_chip_in_actual_image(self):
        self.write_app(self.version, chip_id=5)
        with self.assertRaisesRegex(ValueError, "application image must target esp32s3"):
            release.package(self.build, self.out, self.version)

    def test_rejects_external_and_overlapping_images(self):
        self.metadata["app"]["file"] = self.metadata["flash_files"]["0x20000"] = "../desk.bin"
        self.write_metadata()
        with self.assertRaisesRegex(ValueError, "unsafe flash image path"):
            release.package(self.build, self.out, self.version)
        self.metadata["app"]["file"] = self.metadata["flash_files"]["0x20000"] = "desk.bin"
        (self.build / "partition_table/partition-table.bin").write_bytes(bytes(0x18001))
        self.write_metadata()
        with self.assertRaisesRegex(ValueError, "overlapping"):
            release.package(self.build, self.out, self.version)


if __name__ == "__main__":
    unittest.main()
