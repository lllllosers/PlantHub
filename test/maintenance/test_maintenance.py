import contextlib
import hashlib
import io
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from plant_hub_install import FLASH_BYTES, install_blank


class FakeDevice:
    CHIP_NAME = "ESP32-S3"
    secure_download_mode = False

    def __init__(self, nonblank=False, short_read=False):
        self.nonblank = nonblank
        self.short_read = short_read
        self.reads = []
        self.reset = False

    def get_flash_encryption_enabled(self):
        return False

    def get_secure_boot_enabled(self):
        return False

    def run_stub(self):
        return self

    def change_baud(self, baud):
        self.baud = baud

    def read_flash(self, offset, size):
        self.reads.append((offset, size))
        if self.short_read:
            return b""
        if self.nonblank and offset + size == FLASH_BYTES:
            return b"\0" + b"\xff" * (size - 1)
        return b"\xff" * size

    def hard_reset(self):
        self.reset = True


class FakeCommands:
    def __init__(self, flash="16MB", broken=None):
        self.flash = flash
        self.broken = broken
        self.calls = []

    def attach_flash(self, esp):
        pass

    def detect_flash_size(self, esp):
        return self.flash

    def write_flash(self, esp, images, *, erase_all):
        self.calls.append(("write", images, erase_all))
        if self.broken == "write":
            raise OSError("mock write failure")

    def verify_flash(self, esp, images):
        self.calls.append(("verify", images))
        if self.broken == "verify":
            raise OSError("mock verification failure")


class MaintenanceTests(unittest.TestCase):
    def check_install(self, esp, commands, confirm):
        images = [(0, b"boot"), (0x8000, b"table"), (0xE000, b"ota"), (0x10000, b"app")]
        with contextlib.redirect_stdout(io.StringIO()):
            install_blank(esp, images, commands, confirm)
        return images

    def test_installer_rejects_unknown_nonblank_short_read_and_cancel(self):
        for device, commands, answer in (
            (FakeDevice(), FakeCommands(None), True),
            (FakeDevice(nonblank=True), FakeCommands(), True),
            (FakeDevice(short_read=True), FakeCommands(), True),
            (FakeDevice(), FakeCommands(), False),
        ):
            with self.assertRaises(ValueError):
                self.check_install(device, commands, lambda _: answer)
            self.assertFalse(commands.calls)
            self.assertFalse(device.reset)

    def test_installer_only_resets_after_independent_verification(self):
        for stage in ("write", "verify", None):
            esp = FakeDevice()
            cmd = FakeCommands(broken=stage)
            if stage:
                with self.assertRaises(OSError):
                    self.check_install(esp, cmd, lambda _: True)
                self.assertFalse(esp.reset)
                self.assertEqual(len(cmd.calls), 1 if stage == "write" else 2)
            else:
                images = self.check_install(esp, cmd, lambda _: True)
                self.assertEqual(cmd.calls, [("write", images, False), ("verify", images)])
                self.assertEqual(sum(length for _, length in esp.reads), FLASH_BYTES)
                self.assertTrue(esp.reset)

    def test_progress_does_not_move_cursor_up_and_uses_utf8(self):
        module = runpy.run_path(str(ROOT / "tools" / "PlantHub-Esptool.py"))
        for dynamic in (False, True):
            raw = io.BytesIO()
            stream = io.TextIOWrapper(raw, encoding="gbk")
            logger = object.__new__(module["ProgressLogger"])
            logger.dynamic_progress = dynamic
            with patch.object(sys, "stdout", stream):
                module["configure_output"]()
                for percent in range(101):
                    logger.progress_bar(percent, 100, "写入 → ")
                logger.finish_line()
                stream.flush()
            output = raw.getvalue().decode("utf-8")
            self.assertNotIn("\x1b", output)
            self.assertIn("写入 → 100%", output)
            if dynamic:
                self.assertIn("\r", output)
            else:
                self.assertEqual(len(output.splitlines()), 11)
                self.assertNotIn("\r", output.replace("\r\n", "\n"))

    def test_same_session_full_backup_and_failures(self):
        module = runpy.run_path(str(ROOT / "tools" / "PlantHub-Esptool.py"))
        for failure in (None, "read", "verify", "archive", "reset"):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory(prefix="PlantHub-模拟读取-") as tmp:
                calls = []
                work = Path(tmp)
                payload = b"\xa5" * FLASH_BYTES
                sha = hashlib.sha256(payload).hexdigest()

                class Reader(FakeDevice):
                    def read_flash(self, offset, size):
                        calls.append(("read", offset))
                        return payload[offset:offset + size] if failure != "read" or not offset else b""

                    def flash_md5sum(self, address, size):
                        calls.append(("verify", address, size))
                        return "different" if failure == "verify" else hashlib.md5(payload).hexdigest()

                    def hard_reset(self):
                        calls.append(("reset",))
                        if failure == "reset":
                            raise OSError("模拟复位失败")

                def archive(image, metadata, digest):
                    calls.append(("archive",))
                    self.assertEqual(sha, digest)
                    self.assertEqual(payload, image.read_bytes())
                    if failure == "archive":
                        raise OSError("模拟归档失败")
                    return work / "成功归档.bin"

                with contextlib.redirect_stdout(io.StringIO()), \
                        patch.object(module["cmds"], "attach_flash"), \
                        patch.object(module["cmds"], "detect_flash_size", return_value="16MB"):
                    if failure:
                        with self.assertRaisesRegex(RuntimeError, "临时现场保留"):
                            module["backup_flash"](Reader(), {"baud": 460800}, work, archive)
                        self.assertEqual(len(list(work.glob("*/完整Flash备份.bin"))), 1)
                    else:
                        self.assertEqual(module["backup_flash"](Reader(), {"baud": 460800}, work, archive),
                                         work / "成功归档.bin")
                        self.assertFalse(list(work.iterdir()))
                expected = [("read", pos) for pos in range(0, FLASH_BYTES, module["READ_CHUNK"])]
                if failure == "read":
                    self.assertEqual(expected[:2], calls)
                else:
                    expected.append(("verify", 0, FLASH_BYTES))
                    if failure != "verify":
                        expected.append(("archive",))
                    if failure in (None, "reset"):
                        expected.append(("reset",))
                    self.assertEqual(expected, calls)

    def test_backup_entry_help(self):
        result = subprocess.run(["cmd.exe", "/d", "/c", str(ROOT / "Backup-PlantHub.bat"), "--help"],
                                capture_output=True, encoding="utf-8")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("一键完整 Flash 备份", result.stdout)
        self.assertIn("--baud", result.stdout)

    def test_backup_wrapper_calls_windows_powershell_archive(self):
        module = runpy.run_path(str(ROOT / "tools" / "PlantHub-Esptool.py"))
        with tempfile.TemporaryDirectory(prefix="PlantHub-一键备份-") as directory:
            root = Path(directory)
            image = root / "临时完整镜像.bin"
            image.write_bytes(b"\x5a" * FLASH_BYTES)
            sha = hashlib.sha256(image.read_bytes()).hexdigest()
            metadata = dict(number=1, version="0.2.0-dev.3", slot="unknown", commit="",
                            mac="02:00:00:00:00:01", chip="ESP32-S3 模拟设备", port="COM99", baud=460800)
            path = module["archive_backup"](image, metadata, sha, archive_root=root / "归档")
            self.assertEqual(path.name, "完整Flash备份.bin")
            self.assertEqual(path.read_bytes(), image.read_bytes())
            note = (path.parent / "备份说明.txt").read_text(encoding="utf-8-sig")
            self.assertIn("源码提交 未知", note)
            self.assertIn("芯片 ESP32-S3 模拟设备", note)
            self.assertIn("独立摘要校验通过", note)

    def test_backup_chinese_path_sequence_and_failure_preservation(self):
        for shell in filter(None, (shutil.which("powershell.exe"), shutil.which("pwsh.exe"))):
            version = subprocess.check_output([shell, "-NoProfile", "-Command", "$PSVersionTable.PSVersion.ToString()"],
                                              text=True).strip()
            with self.subTest(shell=version):
                self.check_archive(shell)

    def check_archive(self, shell):
        with tempfile.TemporaryDirectory(prefix="PlantHub-备份-") as directory:
            folder = Path(directory)
            source = folder / "待归档.bin"
            with source.open("wb") as stream:
                stream.truncate(0x10000)
            archive = folder / "备份"
            legacy = archive / "01号主控" / "旧布局测试"
            legacy.mkdir(parents=True)
            marker = legacy / "旧归档.txt"
            marker.write_text("保留", encoding="utf-8")
            command = [shell, "-NoProfile", "-NonInteractive", "-File", str(ROOT / "tools/Save-PlantHubBackup.ps1"),
                       "-SourceFile", str(source), "-DeviceNumber", "1", "-Version", "0.2.0-dev.2",
                       "-BackupType", "coredump", "-FaultName", "模拟转储", "-ArchiveRoot", str(archive), "-Json"]
            for suffix in ("", "-02"):
                result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
                self.assertEqual(result.returncode, 0, result.stderr)
                saved = list((archive / "故障诊断").glob(f"????????-模拟转储{suffix}"))
                self.assertEqual(len(saved), 1)
                self.assertEqual((saved[0] / "故障转储.bin").read_bytes(), source.read_bytes())
                self.assertEqual(Path(json.loads(result.stdout)["Path"]), saved[0] / "故障转储.bin")
                self.assertIn("运行分区 未知", (saved[0] / "备份说明.txt").read_text(encoding="utf-8-sig"))
            result = subprocess.run([*command, "-ExpectedSha256", "0" * 64], capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(len(list((archive / "故障诊断").iterdir())), 2)
            self.assertTrue(source.exists())
            self.assertEqual(marker.read_text(encoding="utf-8"), "保留")

            full = folder / "模拟全片.bin"
            with full.open("wb") as stream:
                stream.truncate(FLASH_BYTES)
            result = subprocess.run([*command[:6], str(full), "-DeviceNumber", "1", "-Version", "0.2.0-dev.2",
                                     "-BackupType", "full-flash", "-ArchiveRoot", str(archive), "-Json",
                                     "-FlashVerified", "-ExpectedSha256", hashlib.sha256(full.read_bytes()).hexdigest()],
                                    capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(result.returncode, 0, result.stderr)
            archived = list((archive / "设备备份" / "01号主控").glob("v0.2.0-dev.2-????????/完整Flash备份.bin"))
            self.assertEqual(len(archived), 1)
            self.assertEqual(archived[0].stat().st_size, FLASH_BYTES)
            self.assertTrue(full.exists())
            self.assertIn("独立摘要校验通过", (archived[0].parent / "备份说明.txt").read_text(encoding="utf-8-sig"))


if __name__ == "__main__":
    unittest.main()
