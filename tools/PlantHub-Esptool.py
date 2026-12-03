"""Use esptool with single-line progress or run an integrated read-only backup."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

import esptool
from esptool import cmds
from esptool.logger import EsptoolLogger, log
from serial import SerialException

from plant_hub_install import FLASH_BYTES, VERSION_PATTERN


ROOT = Path(__file__).resolve().parents[1]
READ_CHUNK = 1024 * 1024
COM_PORT = re.compile(r"COM[1-9][0-9]*", re.IGNORECASE)


class ProgressLogger(EsptoolLogger):
    dynamic_progress = False
    last_percent = -1
    line_width = 0

    def finish_line(self):
        if self.line_width:
            print(flush=True)
            self.line_width = 0

    def print(self, *args, **kwargs):
        self.finish_line()
        super().print(*args, **kwargs)

    def stage(self, finish=False):
        self.finish_line()
        self.last_percent = -1

    def progress_bar(self, cur_iter, total_iters, prefix="", suffix="", bar_length=30):
        if total_iters <= 0:
            return
        percent = max(0, min(100, cur_iter * 100 // total_iters))
        if percent <= self.last_percent:
            return
        if not self.dynamic_progress and percent < 100 and percent // 10 == self.last_percent // 10:
            return
        self.last_percent = percent
        message = f"{prefix}{percent}%{suffix}".strip()
        if not self.dynamic_progress:
            print(message, flush=True)
            return

        width = max(1, shutil.get_terminal_size().columns - 1)
        if width < len(message):
            message = f"{percent}%"
        print("\r" + message.ljust(min(self.line_width, width)), end="", flush=True)
        self.line_width = len(message)
        if percent == 100:
            self.finish_line()


def configure_output():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")


def archive_backup(image, metadata, digest, *, archive_root=None):
    shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    result = subprocess.run([
        str(shell), "-NoProfile", "-File", str(ROOT / "tools/Save-PlantHubBackup.ps1"),
        "-SourceFile", str(image), "-BackupType", "full-flash", "-ExpectedSha256", digest,
        "-DeviceNumber", str(metadata["number"]), "-Version", metadata["version"],
        "-RunningPartition", metadata["slot"],
        "-DeviceMac", metadata["mac"], "-ChipDescription", metadata["chip"],
        "-SerialPort", metadata["port"], "-BaudRate", str(metadata["baud"]),
        "-FlashVerified", "-Json",
        *(["-SourceCommit", metadata["commit"]] if metadata["commit"] else []),
        *(["-ArchiveRoot", str(archive_root)] if archive_root else []),
    ], capture_output=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or result.stdout.strip() or f"归档退出码 {result.returncode}")
    return Path(json.loads(result.stdout)["Path"])


def backup_flash(esp, metadata, work_root, archive):
    if (esp.CHIP_NAME != "ESP32-S3" or esp.secure_download_mode or esp.get_flash_encryption_enabled()):
        raise ValueError("仅支持可读取明文 Flash 的 ESP32-S3 Rev B 主控。")
    cmds.attach_flash(esp)
    if cmds.detect_flash_size(esp) != "16MB":
        raise ValueError("无法确认 Flash 为 Rev B 的 16 MiB。")
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="读取-", dir=work_root))
    image = work / "完整Flash备份.bin"
    archived = None
    stage = "读取"
    try:
        reader = esp.run_stub()
        reader.change_baud(metadata["baud"])
        log.stage()
        with image.open("xb") as stream:
            for offset in range(0, FLASH_BYTES, READ_CHUNK):
                data = reader.read_flash(offset, READ_CHUNK)
                if len(data) != READ_CHUNK:
                    raise ValueError(f"0x{offset:06X} 区段长度不符，应为 {READ_CHUNK}，实际为 {len(data)}。")
                stream.write(data)
                log.progress_bar(offset + READ_CHUNK, FLASH_BYTES, "正在读取 Flash ")
            stream.flush()
            os.fsync(stream.fileno())
        log.stage(finish=True)
        stage = "独立校验"
        log.print("正在核对设备 Flash 摘要，设备仍保持下载模式。")
        md5 = hashlib.md5()
        sha = hashlib.sha256()
        with image.open("rb") as stream:
            for data in iter(lambda: stream.read(READ_CHUNK), b""):
                md5.update(data)
                sha.update(data)
            length = stream.tell()
        if length != FLASH_BYTES or md5.hexdigest() != reader.flash_md5sum(0, FLASH_BYTES).lower():
            raise ValueError("设备 Flash 与读取文件的长度或摘要不一致。")
        stage = "归档"
        archived = archive(image, metadata, sha.hexdigest())
        log.print(f"备份校验及归档完成\n{archived}\nSHA-256 {sha.hexdigest()}")
        stage = "重启"
        reader.hard_reset()
    except (Exception, KeyboardInterrupt) as exc:
        status = (f"有效归档已保存于 {archived}，重启结果未知。请核对设备状态。"
                  if archived else "工具未发出重启指令。请保持泵动力断开，核对串口和下载状态后再处理。")
        raise RuntimeError(f"{stage}失败。{exc}\n{status}\n本次临时现场保留在 {work}") from exc
    try:
        image.unlink()
        work.rmdir()
    except OSError as exc:
        log.print(f"归档有效。本次临时目录保留在 {work}，整理失败原因：{exc}")
    log.print("已向主控发出正常重启指令。请核对设备在线及自动暂停状态。")
    return archived


def backup_command(argv):
    parser = argparse.ArgumentParser(description="PlantHub 一键完整 Flash 备份")
    parser.add_argument("--port", help="明确指定本地 COM 口，省略时由用户选择")
    parser.add_argument("--baud", type=int, choices=(115200, 230400, 460800, 921600), default=460800)
    args = parser.parse_args(argv)
    if not sys.stdin.isatty():
        raise ValueError("请在 Windows 交互终端中确认设备和泵控安全状态。")
    if not args.port:
        from serial.tools import list_ports
        ports = sorted(port.device for port in list_ports.comports() if COM_PORT.fullmatch(port.device))
        print("本地串口 " + ("、".join(ports) if ports else "未找到") + "。")
    port = (args.port or input("请输入已核对的串口（例如 COM6）：")).strip().upper()
    if not COM_PORT.fullmatch(port):
        raise ValueError("请输入有效的本地 COM 串口。")
    number = int(input("主控编号（1–99，例如 1）：").strip())
    version = input("请输入已从设备页面或维护记录核实的软件版本：").strip().removeprefix("v")
    slot = input("备份前运行分区（APP0/APP1，未知留空）：").strip().lower() or "unknown"
    commit = input("已核对的完整源码提交哈希（未知留空）：").strip()
    if (not 1 <= number <= 99 or not VERSION_PATTERN.fullmatch(version)
            or slot not in ("app0", "app1", "unknown")
            or (commit and not re.fullmatch(r"(?:[a-fA-F0-9]{40}|[a-fA-F0-9]{64})", commit))):
        raise ValueError("请核对编号、软件版本、运行分区及源码提交格式。")
    print("先暂停灌溉，断开水泵动力和驱动连接，仅保留主控 USB。请关闭占用串口的监视器。")
    if input(f"完成安全确认后输入 {port} 继续：").strip().upper() != port:
        raise ValueError("已取消。")
    with esptool.detect_chip(port) as esp:
        if esp.CHIP_NAME != "ESP32-S3" or esp.secure_download_mode:
            raise ValueError("设备不符合 Rev B 要求。工具未发出重启指令，请保留现场。")
        chip = esp.get_chip_description()
        mac = ":".join(f"{byte:02x}" for byte in esp.read_mac())
        print(f"{number:02d}号主控 / {port} / {chip} / MAC {mac} / 软件 {version}")
        if input("核对设备身份及版本后输入“备份”继续：").strip() != "备份":
            raise ValueError("已取消。工具未发出重启指令，请核对下载状态。")
        metadata = dict(number=number, version=version, slot=slot, commit=commit, mac=mac,
                        chip=chip, port=port, baud=args.baud)
        backup_flash(esp, metadata, ROOT / ".pio/设备备份临时", archive_backup)


if __name__ == "__main__":
    configure_output()
    force_static = sys.argv[1:2] == ["--static-progress"]
    if force_static:
        del sys.argv[1]
    log.set_logger(object.__new__(ProgressLogger))
    log.dynamic_progress = not force_static and sys.stdout.isatty()
    try:
        if sys.argv[1:2] == ["backup"]:
            try:
                backup_command(sys.argv[2:])
            except (OSError, RuntimeError, ValueError, EOFError, SerialException, KeyboardInterrupt) as exc:
                sys.exit(f"备份流程未完成。{exc}")
        else:
            esptool._main()
    finally:
        log.finish_line()
