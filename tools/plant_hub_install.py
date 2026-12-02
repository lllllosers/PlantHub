"""Offline package validation and USB installation for blank PlantHub Rev B boards."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import zlib


BOARD = "esp32-s3-devkitc1-n16r8"
CHIP = "esp32s3"
FLASH_BYTES = 0x1000000
# Rev B 分区基线。打包时还须匹配 PlatformIO 的实际烧录参数。
PARTITIONS = (
    ("nvs", 1, 2, 0x9000, 0x5000),
    ("otadata", 1, 0, 0xE000, 0x2000),
    ("app0", 0, 0x10, 0x10000, 0x400000),
    ("app1", 0, 0x11, 0x410000, 0x400000),
    ("spiffs", 1, 0x82, 0x810000, 0x7E0000),
    ("coredump", 1, 3, 0xFF0000, 0x10000),
)
IMAGE_REGIONS = {
    "bootloader.bin": (0x0000, 0x8000),
    "partitions.bin": (0x8000, 0x9000),
    "boot_app0.bin": (PARTITIONS[1][3], PARTITIONS[2][3]),
    "firmware.bin": (PARTITIONS[2][3], PARTITIONS[3][3]),
}
VERSION_PATTERN = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9]+(?:[.-][A-Za-z0-9]+)*)?")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def image_header(data):
    if (len(data) < 24 or data[0] != 0xE9 or not 1 <= data[1] <= 16
            or data[12:14] != b"\x09\x00" or data[3] >> 4 != 4):
        raise ValueError("镜像头不是 ESP32-S3 16 MiB 镜像。")
    if data[23] != 1 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise ValueError("镜像内置 SHA-256 校验失败。")
    offset, checksum = 24, 0xEF
    for _ in range(data[1]):
        _, size = struct.unpack_from("<II", data, offset)
        offset += 8
        if offset + size > len(data) - 32:
            raise ValueError("镜像段超出文件边界。")
        for byte in memoryview(data)[offset:offset + size]:
            checksum ^= byte
        offset += size
    checksum_at = offset | 15
    if checksum_at != len(data) - 33 or data[checksum_at] != checksum:
        raise ValueError("镜像段长度或校验字节异常。")


def app_identity(data):
    image_header(data)
    if (data[32:36] != b"\x32\x54\xcd\xab"
            or data[288:304] != b"PlantHub.RevB\x00\x00\x00"
            or struct.unpack_from("<I", data, 28)[0] < 296):
        raise ValueError("缺少 PlantHub Rev B 应用描述符。")
    version = data[304:328].split(b"\0", 1)[0].decode("ascii")
    if not VERSION_PATTERN.fullmatch(version) or 0 not in data[304:328] or not any(data[176:208]):
        raise ValueError("应用描述符的版本或 ELF 指纹无效。")
    return version, data[176:208].hex()


def verify_partition_table(data):
    entries = []
    for offset in range(0, len(data), 32):
        record = data[offset:offset + 32]
        if record[:2] == b"\xeb\xeb":
            if (record[2:16] != b"\xff" * 14 or record[16:] != hashlib.md5(data[:offset]).digest()
                    or data[offset + 32:] != b"\xff" * (len(data) - offset - 32)
                    or tuple(entries) != PARTITIONS):
                raise ValueError("分区表校验或 Rev B 布局不匹配。")
            return
        signature, kind, subtype, address, size, label, flags = struct.unpack("<HBBII16sI", record)
        if signature != 0x50AA or flags or address + size > FLASH_BYTES:
            raise ValueError("分区项无效。")
        entries.append((label.split(b"\0", 1)[0].decode("ascii"), kind, subtype, address, size))
    raise ValueError("分区表缺少校验记录。")


def verify_images(layout, binaries):
    if layout["board"] != BOARD or layout["chip"] != CHIP or layout["flash_bytes"] != FLASH_BYTES:
        raise ValueError("安装包的开发板、芯片或 Flash 容量不符。")
    if set(layout["images"]) != set(IMAGE_REGIONS) or set(binaries) != set(IMAGE_REGIONS):
        raise ValueError("安装包镜像列表不完整。")
    for name, (offset, limit) in IMAGE_REGIONS.items():
        data = binaries[name]
        if layout["images"][name] != offset or not 0 < len(data) <= limit - offset:
            raise ValueError(f"{name} 的地址或边界不符。")
    image_header(binaries["bootloader.bin"])
    verify_partition_table(binaries["partitions.bin"])
    # Arduino Rev B 烧录项的第一扇区选择 APP0，第二扇区没有有效记录。
    sequence = struct.pack("<I", 1)
    crc = struct.pack("<I", zlib.crc32(sequence, 0xFFFFFFFF))
    initial = sequence + b"\xff" * 24 + crc + b"\xff" * (4096 - 32) + b"\0" * 4 + b"\xff" * (4096 - 4)
    if binaries["boot_app0.bin"] != initial:
        raise ValueError("初始 OTA 数据没有按 Rev B 基线选择 APP0。")
    if app_identity(binaries["firmware.bin"]) != (layout["version"], layout["elf_sha256"]):
        raise ValueError("应用镜像与安装包身份不符。")


def load_package(root):
    names = [*IMAGE_REGIONS, "flash-layout.json", "plant_hub_install.py", "安装说明.txt"]
    expected = {}
    for line in (root / "SHA256SUMS.txt").read_text(encoding="utf-8").splitlines():
        digest, sep, name = line.partition("  ")
        if not sep or name not in names or name in expected or not re.fullmatch("[0-9a-f]{64}", digest):
            raise ValueError("安装包 SHA-256 清单格式错误。")
        expected[name] = digest
    if set(expected) != set(names):
        raise ValueError("安装包 SHA-256 清单缺少文件。")
    checked = {}
    for name in names:
        data = (root / name).read_bytes()
        if sha256(data) != expected[name]:
            raise ValueError(f"{name} 的 SHA-256 不匹配。")
        checked[name] = data
    layout = json.loads(checked["flash-layout.json"])
    binaries = {name: checked[name] for name in IMAGE_REGIONS}
    verify_images(layout, binaries)
    return layout, [(layout["images"][name], binaries[name]) for name in IMAGE_REGIONS]


def install_blank(esp, images, commands, confirm):
    if (esp.CHIP_NAME != "ESP32-S3" or esp.secure_download_mode
            or esp.get_flash_encryption_enabled() or esp.get_secure_boot_enabled()):
        raise ValueError("需要未启用安全下载、Flash 加密或安全启动的 ESP32-S3。")
    commands.attach_flash(esp)
    if commands.detect_flash_size(esp) != "16MB":
        raise ValueError("无法确认设备具备 16 MiB Flash。")
    reader = esp.run_stub()
    reader.change_baud(460800)
    block = b"\xff" * (256 * 1024)
    for offset in range(0, FLASH_BYTES, len(block)):
        if reader.read_flash(offset, len(block)) != block:
            raise ValueError(f"Flash 在 0x{offset:06X} 区段含数据或读取不完整，安装停止。")
        if (offset + len(block)) % (4 * 1024 * 1024) == 0:
            print(f"已核对 {(offset + len(block)) // (1024 * 1024)} / 16 MiB")
    if not confirm("安装"):
        raise ValueError("已取消安装。")
    commands.write_flash(reader, images, erase_all=False)
    commands.verify_flash(reader, images)
    reader.hard_reset()


def main():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    parser = argparse.ArgumentParser(description="PlantHub Rev B 空白设备 USB 安装")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="只校验本地安装包")
    mode.add_argument("--port", help="明确指定空白主控的 COM 端口")
    args = parser.parse_args()
    layout, images = load_package(Path(__file__).resolve().parent)
    print(f"安装包校验通过。PlantHub {layout['version']} / {BOARD}")
    for address, data in images:
        print(f"0x{address:06X}  {len(data)} B")
    if args.check:
        return
    if not re.fullmatch(r"COM[1-9][0-9]*", args.port, re.IGNORECASE) or not sys.stdin.isatty():
        raise ValueError("请在交互终端指定本地 COM 端口。")
    print("核对实体标签 ESP32-S3-DevKitC-1-N16R8，断开水泵动力和驱动输入，仅保留 USB。")
    port = args.port.upper()
    if input(f"确认接入空白设备后输入 {port} 继续：").strip() != port:
        raise ValueError("串口未确认。")
    import esptool
    from esptool import cmds

    def confirm(stage):
        token = f"{stage} {port}"
        return input(f"请输入 {token}：").strip() == token

    with esptool.detect_chip(port) as esp:
        print(f"已连接 {esp.get_chip_description()}，端口 {port}。")
        install_blank(esp, images, cmds, confirm)
    print("镜像已写入并独立校验。按安装说明完成存储授权初始化及首次配网。")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, struct.error, RuntimeError) as exc:
        sys.exit(f"安装未完成。{exc}")
