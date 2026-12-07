#!/usr/bin/env python3
"""Package a clean, release-stamped Waveshare ESP32-S3 build (no device I/O)."""

import argparse
import hashlib
import json
import re
from pathlib import Path, PurePosixPath
from zipfile import ZIP_DEFLATED, ZipFile


BOARD = "waveshare-esp32-s3-touch-amoled-2.16"
ASSET = "esp32-agent-desk-waveshare-2.16.zip"
MANIFEST = "firmware-manifest.json"
IDF_VERSION = "v5.5.6"
CHIP = "esp32s3"
FLASH_BYTES = 16 * 1024 * 1024
ROLES = ("bootloader", "partition-table", "app")
PART = r"(0|[1-9][0-9]{0,2})"
TAG = re.compile(rf"v{PART}\.{PART}\.{PART}")
PROJECT = Path(__file__).resolve().parents[1]
NOTICES = (
    "LICENSE",
    "FONT-LICENSE.txt",
    "OCTICONS-LICENSE.txt",
    "WHALE-LICENSE.txt",
    "main/audio/assets/FOLEY-LICENSE.txt",
)


def read_flash_plan(build_dir):
    """Return safe write_flash arguments and (offset, name, local path) rows."""
    build_dir = build_dir.resolve()
    metadata = json.loads((build_dir / "flasher_args.json").read_text(encoding="utf-8"))
    if metadata["extra_esptool_args"]["chip"] != CHIP:
        raise ValueError(f"expected flash metadata for {CHIP}")

    settings = metadata["flash_settings"]
    if (
        settings["flash_size"] != "16MB"
        or settings["flash_mode"] not in ("dio", "dout", "qio", "qout")
        or settings["flash_freq"] not in ("20m", "26m", "40m", "80m")
    ):
        raise ValueError("unsupported board flash settings")
    write_args = [f"--{key} {settings[key]}" for key in ("flash_mode", "flash_size", "flash_freq")]

    files = metadata["flash_files"]
    if len(files) != len(ROLES):
        raise ValueError("expected exactly bootloader, partition table, and application images")
    images = {}
    for role in ROLES:
        image = metadata[role]
        offset, name = image["offset"], image["file"]
        if (
            files.get(offset) != name
            or image["encrypted"] != "false"
            or not re.fullmatch(r"0x[0-9a-fA-F]+", offset)
        ):
            raise ValueError(f"inconsistent or encrypted flash image: {role}")
        if (
            not re.fullmatch(r"(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_.-]+\.bin", name)
            or any(part in (".", "..") for part in name.split("/"))
        ):
            raise ValueError(f"unsafe flash image path: {name!r}")
        path = (build_dir / name).resolve()
        if build_dir not in path.parents or not path.is_file() or path.stat().st_size == 0:
            raise ValueError(f"missing, empty or external flash image: {name!r}")
        images[role] = (int(offset, 16), name, path)

    if len({name.lower() for _, name, _ in images.values()}) != len(ROLES):
        raise ValueError("duplicate flash image paths")
    end = 0
    for offset, name, path in sorted(images.values()):
        if offset < end or offset % 4096:
            raise ValueError(f"overlapping or unaligned flash image: {name}")
        end = offset + path.stat().st_size
        if end > FLASH_BYTES:
            raise ValueError(f"flash image exceeds 16 MB: {name}")
    return write_args, images


def verify_application(path, version):
    # ESP-IDF's app descriptor starts after the 24-byte image and 8-byte segment
    # headers. esp_app_desc_t.version is 16 bytes into that descriptor.
    with path.open("rb") as binary:
        header = binary.read(176)
    if len(header) != 176 or header[0] != 0xE9 or header[32:36] != bytes.fromhex("3254cdab"):
        raise ValueError("application has no ESP-IDF app descriptor")
    if int.from_bytes(header[12:14], "little") != 9:  # ESP32-S3 chip ID
        raise ValueError(f"application image must target {CHIP}")
    actual = header[48:80].split(b"\0", 1)[0]
    if actual != version.encode("ascii"):
        raise ValueError(f"application version stamp {actual!r} does not match {version!r}")
    if header[144:176].split(b"\0", 1)[0] != IDF_VERSION.encode("ascii"):
        raise ValueError(f"application image must use ESP-IDF {IDF_VERSION}")


def flash_readme(version, images):
    rows = "\n".join(f"   | `0x{offset:x}` | `{name}` |" for offset, name, _ in images)
    return f"""# ESP32 Agent Desk {version} — manual flashing / 手动烧录

**仅适用 Waveshare ESP32-S3-Touch-AMOLED-2.16（16 MB Flash / 8 MB PSRAM）。**
仅供此型号；不要烧录到其它尺寸或型号。此固件由 ESP-IDF {IDF_VERSION} 构建，
内置待确认、JiJiDown 版结束音和点击音。不存在自动下载或烧录步骤。

1. 把 ZIP 解压到一个空目录，保留目录结构；进入该目录。
2. 关闭串口监视器和 Agent Desk 主机桥接。使用 USB **数据线**连接板子，确认串口号。
   如果不识别烧录端口，按住 BOOT，点按 RESET 后松开 BOOT，再确认串口号。
3. 在电脑的 Python 环境安装烧录工具：`python -m pip install esptool==4.13.0`。
4. 把下面命令中的 `PORT` 换成实际串口，例如 Windows 的 `COM6` 或 Linux 的
   `/dev/ttyACM0`。请先确认板卡型号；烧录会替换其 bootloader、分区表和应用。

   ```sh
   python -m esptool --chip {CHIP} --port PORT --baud 115200 write_flash "@flash_args"
   ```

   `flash_args` 中的参数和下列偏移均来自本次构建的 `flasher_args.json`。
   如果用图形烧录工具，也请逐一按下列偏移填入文件：

   | 偏移 | 文件 |
   | --- | --- |
{rows}

5. 等烧录完成后重启；如果停在下载模式，松开 BOOT 并点按 RESET。
   此流程不执行整片擦除；从不同分区布局的固件切换前请自行备份数据。

ZIP 的 SHA-256 见同一 GitHub Release 的 `firmware-manifest.json`。
源码及第三方依赖说明：https://github.com/Yutai233/esp32-agent-desk/tree/{version}
"""


def package(build_dir, output_dir, version):
    if not TAG.fullmatch(version):
        raise ValueError("version must be vX.Y.Z (0–999 per component, no leading zeros)")
    write_args, by_role = read_flash_plan(build_dir)
    project = json.loads((build_dir / "project_description.json").read_text(encoding="utf-8"))
    if project["target"] != CHIP or project["git_revision"] != IDF_VERSION:
        raise ValueError(f"build must target {CHIP} and use ESP-IDF {IDF_VERSION}")
    if project["project_version"] != version or project["app_bin"] != by_role["app"][1]:
        raise ValueError("project description does not match the requested release and app image")
    verify_application(by_role["app"][2], version)
    images = sorted(by_role.values())
    flash_args = " ".join(write_args) + "\n"
    flash_args += "".join(f"0x{offset:x} {name}\n" for offset, name, _ in images)

    output_dir.mkdir(parents=True, exist_ok=True)
    bundle_path = output_dir / ASSET
    manifest_path = output_dir / MANIFEST
    # Refuse to overwrite old outputs, which may belong to a different tag.
    if bundle_path.exists() or manifest_path.exists():
        raise ValueError("release outputs already exist; use an empty output directory")
    with ZipFile(bundle_path, "x", compression=ZIP_DEFLATED) as bundle:
        for _, name, path in images:
            bundle.write(path, name)
        bundle.writestr("README.md", flash_readme(version, images))
        bundle.writestr("flash_args", flash_args)
        for notice in NOTICES:
            bundle.write(PROJECT / notice, f"licenses/{PurePosixPath(notice).name}")
    manifest = {
        "schema": 1, "version": version, "board": BOARD, "asset": ASSET,
        "sha256": hashlib.sha256(bundle_path.read_bytes()).hexdigest(),
    }
    with manifest_path.open("x", encoding="utf-8", newline="\n") as file:
        json.dump(manifest, file, indent=2)
        file.write("\n")
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    try:
        manifest = package(args.build_dir, args.output_dir, args.version)
    except (OSError, ValueError, TypeError, KeyError) as exc:
        parser.exit(1, f"package firmware: {exc}\n")
    print(f"{manifest['sha256']}  {manifest['asset']}")


if __name__ == "__main__":
    main()
