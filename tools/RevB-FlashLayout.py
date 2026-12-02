"""Export the actual PlatformIO USB upload images without opening a device."""

import json
import hashlib
from pathlib import Path
import subprocess

Import("env")


def export_layout(source, target, env):
    firmware = Path(env.subst("$BUILD_DIR/${PROGNAME}.bin")).resolve()
    images = [(env.subst(offset), str(Path(env.subst(path)).resolve()))
              for offset, path in env.get("FLASH_EXTRA_IMAGES", [])]
    images.append((env.subst("$ESP32_APP_OFFSET"), str(firmware)))
    repo = env.subst("$PROJECT_DIR")
    paths = ["src", "frontend", "partitions.csv", "platformio.ini", "tools"]
    changes = subprocess.run(
        ["git", "status", "--porcelain", "--untracked-files=all", "--", *paths],
        cwd=repo, capture_output=True, check=True,
    ).stdout
    commit = None if changes else subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=repo, text=True,
    ).strip()
    outputs = [Path(path) for _, path in images] + [firmware.with_suffix(".elf"), firmware.with_suffix(".map")]
    layout = {
        "board": env.subst("$BOARD"),
        "chip": env.BoardConfig().get("build.mcu"),
        "flash_size": env.BoardConfig().get("upload.flash_size"),
        "images": images,
        "source_commit": commit,
        "sha256": {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in outputs},
    }
    firmware.with_name("flash-layout.actual.json").write_text(
        json.dumps(layout, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )


env.AddCustomTarget(
    "release_layout",
    ["$BUILD_DIR/${PROGNAME}.bin", *[path for _, path in env.get("FLASH_EXTRA_IMAGES", [])]],
    export_layout,
    title="Export flash layout",
    description="Export the actual images and addresses for offline package validation",
)
