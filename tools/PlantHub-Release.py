"""Archive and package the output of the PlantHub Rev B release_layout target."""

import argparse
from datetime import date
import json
from pathlib import Path
import re
import sys
import tempfile
import zipfile

from plant_hub_install import (
    BOARD, CHIP, FLASH_BYTES, IMAGE_REGIONS, VERSION_PATTERN, app_identity, load_package, sha256, verify_images,
)


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".pio" / "build" / "planthub_rev_b"


def load_build(build, version):
    exported = json.loads((build / "flash-layout.actual.json").read_text(encoding="utf-8"))
    if (exported["board"], exported["chip"], exported["flash_size"]) != (BOARD, CHIP, "16MB"):
        raise ValueError("PlatformIO 烧录配置与 Rev B 基线不一致。")

    def read_recorded(path):
        data = path.read_bytes()
        if sha256(data) != exported["sha256"][str(path)]:
            raise ValueError(f"{path.name} 已改变，请重新导出构建布局。")
        return data

    layout = {"board": BOARD, "chip": CHIP, "flash_bytes": FLASH_BYTES, "images": {}}
    binaries = {}
    for address, filename in exported["images"]:
        path = Path(filename)
        if path.name not in IMAGE_REGIONS or path.name in binaries:
            raise ValueError(f"出现非预期的烧录镜像 {path.name}。")
        layout["images"][path.name] = int(address, 0)
        binaries[path.name] = read_recorded(path)
    actual, elf_sha = app_identity(binaries["firmware.bin"])
    if actual != version:
        raise ValueError(f"应用版本为 {actual}，请求打包 {version}。")
    layout.update(version=version, elf_sha256=elf_sha)
    verify_images(layout, binaries)
    elf = read_recorded(build / "firmware.elf")
    if sha256(elf) != elf_sha:
        raise ValueError("ELF 与应用镜像中的指纹不一致。")
    commit = exported["source_commit"]
    if "-" not in version and (not commit or not re.fullmatch(r"(?:[0-9a-f]{40}|[0-9a-f]{64})", commit)):
        raise ValueError("正式版本须从已提交源码构建并导出布局。")
    archive = {"firmware.bin": binaries["firmware.bin"], "firmware.elf": elf,
               "firmware.map": read_recorded(build / "firmware.map")}
    return layout, binaries, archive, commit


def manifest(files):
    return "".join(f"{sha256(files[name])}  {name}\n" for name in sorted(files)).encode("utf-8")


def write_files(folder, files):
    for name, data in files.items():
        path = folder / name
        with path.open("xb") as stream:
            stream.write(data)
        if sha256(path.read_bytes()) != sha256(data):
            raise OSError(f"复核 {name} 失败。")


def write_zip(path, files):
    with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as package:
        for name, data in files.items():
            package.writestr(name, data)
    with zipfile.ZipFile(path) as package:
        if set(package.namelist()) != set(files) or any(package.read(name) != data for name, data in files.items()):
            raise OSError(f"复核 {path.name} 失败。")


def version_changes(version, changelog):
    headings = re.split(r"(?m)^## ", changelog)
    changes = next((section.partition("\n")[2].strip() for section in headings
                    if section.partition("\n")[0].split(" · ", 1)[0] == f"v{version}"), "")
    return re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", changes)


def firmware_archive_note(version, archive, commit, changes):
    if not changes:
        changes = "本版功能变化以对应变更记录或发布说明为准。"
    return (
        f"PlantHub {version} 固件归档\n\n"
        "这套文件是 Rev B 应用软件的构建产物。适用于 ESP32-S3-DevKitC-1-N16R8。\n"
        "适配版本的 BIN 可用于网页 OTA 或经核对的应用分区救援。空白主控首次安装请使用同构建的完整 USB 安装包。\n"
        "这些文件不包含任何设备的 Wi-Fi、植物配置、用水账本或实际历史。\n"
        "BIN 是供安装的应用程序，ELF 用于定位故障和调试，MAP 用于分析代码与内存占用。\n\n"
        f"本版变化\n{changes}\n\n"
        "本次已校验打包所用二进制。实物验收及发布状态以对应验收记录和发布说明为准。\n"
        f"归档日期 {date.today().isoformat()}\n"
        f"备份类型 构建固件归档\n源码提交 {commit or '未知（构建输入有未提交变更）'}\n"
        f"开发板 {BOARD}\n"
        + "".join(f"{name}  {len(data)} B  SHA-256 {sha256(data)}\n" for name, data in archive.items())
    )


def release_notes(version, layout, app, commit, changes, usb_name, ota_name):
    if not changes:
        raise ValueError("请在 CHANGELOG.md 中添加正式版本说明。")
    return (
        f"# PlantHub v{version} · Rev B\n\n{changes}\n\n"
        "### 安装包及构建身份\n\n"
        f"- USB 首次安装包 `{usb_name}`，用于兼容空白主控。\n"
        f"- OTA 升级包 `{ota_name}`，用于已经支持网页 OTA 的兼容设备。\n"
        "- 先核对 `SHA256SUMS.txt`，再按包内中文说明安装。两包应用 BIN 逐字节一致。\n"
        f"- 应用源码 `{commit}`，应用 BIN {len(app):,} B。\n"
        f"- 应用 BIN SHA-256 `{sha256(app)}`。\n"
        f"- ELF 固件指纹 `{layout['elf_sha256']}`。\n"
    ).encode("utf-8")


def package(build, version, archive_root, release_root, tools):
    layout, binaries, archive, commit = load_build(build, version)
    changes = version_changes(version, (tools.parent / "CHANGELOG.md").read_text(encoding="utf-8"))
    archive_root.mkdir(parents=True, exist_ok=True)
    release_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".固件-", dir=archive_root) as working_archive, \
            tempfile.TemporaryDirectory(prefix=".安装包-", dir=release_root) as working_release:
        archive_stage = Path(working_archive) / "content"
        release_stage = Path(working_release) / "content"
        archive_stage.mkdir()
        release_stage.mkdir()
        note = firmware_archive_note(version, archive, commit, changes)
        write_files(archive_stage, {**archive, "SHA256SUMS.txt": manifest(archive), "备份说明.txt": note.encode("utf-8")})

        usb = {
            **binaries,
            "flash-layout.json": (json.dumps(layout, indent=2) + "\n").encode("utf-8"),
            "plant_hub_install.py": (tools / "plant_hub_install.py").read_bytes(),
            "安装说明.txt": usb_instructions(version).encode("utf-8"),
        }
        usb["SHA256SUMS.txt"] = manifest(usb)
        check_folder = Path(working_release) / "verify"
        check_folder.mkdir()
        write_files(check_folder, usb)
        load_package(check_folder)

        app_name = f"PlantHub-{version}-RevB-app.bin"
        ota = {app_name: binaries["firmware.bin"], "升级说明.txt": ota_instructions(version).encode("utf-8")}
        ota["SHA256SUMS.txt"] = manifest(ota)
        usb_zip = release_stage / f"PlantHub-{version}-RevB-USB.zip"
        ota_zip = release_stage / f"PlantHub-{version}-RevB-OTA.zip"
        write_zip(usb_zip, usb)
        write_zip(ota_zip, ota)
        with zipfile.ZipFile(usb_zip) as usb_package, zipfile.ZipFile(ota_zip) as ota_package:
            if usb_package.read("firmware.bin") != ota_package.read(app_name):
                raise ValueError("USB 和 OTA 应用镜像字节不一致。")
        delivery = {
            usb_zip.name: usb_zip.read_bytes(), ota_zip.name: ota_zip.read_bytes(),
        }
        if "-" not in version:
            notes = release_notes(version, layout, binaries["firmware.bin"], commit, changes, usb_zip.name, ota_zip.name)
            write_files(release_stage, {"RELEASE-NOTES.md": notes})
            delivery["RELEASE-NOTES.md"] = notes
        write_files(release_stage, {"SHA256SUMS.txt": manifest(delivery)})

        index = 1
        while True:
            leaf = f"v{version}" if index == 1 else f"v{version}-{index:02d}"
            archive_dir, release_dir = archive_root / leaf, release_root / leaf
            if not archive_dir.exists() and not release_dir.exists():
                try:
                    # Windows 的 rename 在目标已存在时失败，保留同版本原构建。
                    archive_stage.rename(archive_dir)
                except FileExistsError:
                    pass
                else:
                    release_stage.rename(release_dir)
                    break
            index += 1
    return archive_dir, release_dir


def usage_notice(version):
    if "-" in version:
        return "开发候选版用于审查及经负责人授权的验收。"
    return "使用范围为有人值守、可信家庭局域网的 Rev B 原型。"


def usb_instructions(version):
    return f"""PlantHub {version} · Rev B 空白主控 USB 安装
适用于 ESP32-S3-DevKitC-1-N16R8，16 MiB Flash、8 MiB PSRAM。
使用已有 esptool 5.1.0 的 PlatformIO 专用 Python。解压后在该目录运行（PowerShell）

$python = Join-Path $env:PLATFORMIO_CORE_DIR 'penv\\Scripts\\python.exe'
& $python .\\plant_hub_install.py --check
& $python .\\plant_hub_install.py --port COM编号

把 COM编号换成现场核对的本地串口。安装前断开 12 V 泵动力及驱动输入，仅用 USB 供电。
确认开发板标签和空白用途，按提示核对串口。入口检查芯片、容量并读取全片，只有全片为擦除态才接受写入。
安装完成后将独立核对 Flash 摘要，再重启。已有设备请选择 OTA 升级包。
若中途失败，保留现场。已部分写入的设备须按独立授权的救援流程处理。

通过 115200、LF 串口监视器发送 STATUS，核对主控就绪状况和 Flash、PSRAM 容量。
首次初始化前确认空白主控、泵控空闲、全局自动暂停及应用报告 storage-unavailable。
发送 PROVISION NEW STORAGE，收到授权成功后按 RST，核对 NVS 初始化及应用 ready。
在空闲且自动暂停时发送 FORMAT NEW LITTLEFS，核对 OK LITTLEFS READY 及 STATUS 的挂载状态。
发送 AP START <自选 WPA2 密码>，连接返回的热点，按配网页选择 2.4 GHz Wi-Fi 并填写本次配网码。
回到家庭 Wi-Fi 检查设备页、完成配置和标定。动力恢复及灌溉试验由负责人安排。
{usage_notice(version)}
"""


def ota_instructions(version):
    return f"""PlantHub {version} · Rev B 网页 OTA 升级
适用于已支持网页 OTA 的 Rev B 设备。先核对备份可恢复、当前版本、运行分区及自动状态。
对照 SHA256SUMS.txt 校验应用 BIN。在可信家庭局域网打开 设置 → 固件升级，选择应用 BIN。
待设备重启并核对版本、运行分区及完整固件指纹。检查配置、传感器、账本及历史。
设备保持自动暂停，由用户检查后主动恢复。
降级至 dev.1 前须确认选中配置仍为 PHCF v1。只要含非每日规则，dev.1 就无法读取 PHCF v2。

v0.1.0 设备的原有网页没有 OTA 入口。改用经负责人授权的 USB 应用分区更新。
先确认备份可恢复，断开水泵动力及驱动输入，核对 Rev B 分区布局和实际启动槽。
使用此包内已校验 BIN 更新实际应用槽，APP0 为 0x10000，APP1 为 0x410000。
保留 Bootloader、分区表、otadata、NVS 和 LittleFS。独立校验写入后，再重启并检查数据和自动暂停。
空白主控首次安装使用同版本的完整 USB 安装包。
{usage_notice(version)}
"""


def main():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="应用描述符中的版本，如 0.2.0")
    parser.add_argument("--check-build", action="store_true", help="离线校验构建产物和实际烧录地址")
    args = parser.parse_args()
    if not VERSION_PATTERN.fullmatch(args.version):
        raise ValueError("软件版本格式无效。")
    if args.check_build:
        layout, _, archive, commit = load_build(BUILD, args.version)
        print(json.dumps(layout, ensure_ascii=False, indent=2))
        for name, data in archive.items():
            print(name, len(data), sha256(data))
        print("源码提交", commit or "未知")
    else:
        archived, packaged = package(BUILD, args.version, ROOT / "backups" / "固件归档", ROOT / "release", ROOT / "tools")
        print("固件归档", archived)
        print("安装包", packaged)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as exc:
        sys.exit(f"打包未完成。{exc}")
