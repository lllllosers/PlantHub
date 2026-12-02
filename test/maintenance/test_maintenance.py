import contextlib
import io
from pathlib import Path
import runpy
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

    def test_backup_chinese_path_sequence_and_failure_preservation(self):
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
            command = ["pwsh", "-NoProfile", "-NonInteractive", "-File", str(ROOT / "tools/Save-PlantHubBackup.ps1"),
                       "-SourceFile", str(source), "-DeviceNumber", "1", "-Version", "0.2.0-dev.2",
                       "-BackupType", "coredump", "-FaultName", "模拟转储", "-ArchiveRoot", str(archive)]
            for suffix in ("", "-02"):
                result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
                self.assertEqual(result.returncode, 0, result.stderr)
                saved = list((archive / "故障诊断").glob(f"????????-模拟转储{suffix}"))
                self.assertEqual(len(saved), 1)
                self.assertEqual((saved[0] / "故障转储.bin").read_bytes(), source.read_bytes())
                self.assertIn("运行分区 未知", (saved[0] / "备份说明.txt").read_text(encoding="utf-8"))
            result = subprocess.run([*command, "-ExpectedSha256", "0" * 64], capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(len(list((archive / "故障诊断").iterdir())), 2)
            self.assertTrue(source.exists())
            self.assertEqual(marker.read_text(encoding="utf-8"), "保留")

            full = folder / "模拟全片.bin"
            with full.open("wb") as stream:
                stream.truncate(FLASH_BYTES)
            result = subprocess.run([*command[:6], str(full), "-DeviceNumber", "1", "-Version", "0.2.0-dev.2",
                                     "-BackupType", "full-flash", "-ArchiveRoot", str(archive)],
                                    capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(result.returncode, 0, result.stderr)
            archived = list((archive / "设备备份" / "01号主控").glob("v0.2.0-dev.2-????????/完整Flash备份.bin"))
            self.assertEqual(len(archived), 1)
            self.assertEqual(archived[0].stat().st_size, FLASH_BYTES)
            self.assertTrue(full.exists())


if __name__ == "__main__":
    unittest.main()
