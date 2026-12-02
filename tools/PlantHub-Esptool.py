"""Use esptool's CLI with progress that does not move the cursor up."""

import shutil
import sys

import esptool
from esptool.logger import EsptoolLogger, log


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


if __name__ == "__main__":
    configure_output()
    force_static = sys.argv[1:2] == ["--static-progress"]
    if force_static:
        del sys.argv[1]
    log.set_logger(object.__new__(ProgressLogger))
    log.dynamic_progress = not force_static and sys.stdout.isatty()
    try:
        esptool._main()
    finally:
        log.finish_line()
