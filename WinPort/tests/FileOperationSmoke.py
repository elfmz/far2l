#!/usr/bin/env python3
"""Exercise selection restore, recursive attributes, and trash through far2l's TTY."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import stat
import sys
import tempfile
import time

from BenchmarkDirectoryOpen import Terminal
from BenchmarkFileOperations import marker_positions, wait_background_finished
from DirectoryPanelSmoke import select_folder
from SmallCopyF5 import wait_until


@contextmanager
def panel(executable, root, source, target, options=(), environment=None):
    terminal = Terminal(executable, root / "profile", source, target, None,
                        ("-set:Language.Main=English", *options), environment)
    try:
        select_folder(terminal)
        yield terminal
    except Exception:
        if terminal.log.exists():
            print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
        raise
    finally:
        terminal.close()


def wait_position(terminal, label, occurrences=1):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        matches = list(marker_positions(terminal.output, label))
        if len(matches) >= occurrences:
            return matches[occurrences - 1]
        terminal.read(deadline - time.monotonic())
    raise RuntimeError(f"could not locate {label!r}")


def click(terminal, x, y):
    terminal.send(f"\x1b[<0;{x};{y}M\x1b[<0;{x};{y}m".encode())


def check_refresh(executable, root, source, target):
    for i in range(512):
        (source / f"f{i:03}.txt").write_text(f"payload {i}")
    with panel(executable, root, source, target) as terminal:
        terminal.send(b"\x1b[2~" * 2)  # Select f000 and f001 with Insert.
        terminal.drain(0.1)
        (source / "a-new.txt").touch()
        terminal.send(b"\x12")  # Ctrl+R, with a new name before the selection.
        terminal.wait_for(b"a-new.txt")
        terminal.send(b"\x1b[15~")
        terminal.wait_for(b"Copy")
        terminal.send(b"\r")
        wait_background_finished(terminal)
    copied = {path.name: path.read_text() for path in target.iterdir()}
    if copied != {"f000.txt": "payload 0", "f001.txt": "payload 1"}:
        raise RuntimeError(f"refresh lost or moved the selection: {copied!r}")
    print("Ctrl+R preserved the two selected files after an external insertion")


def check_recursive_mode(executable, root, source, target):
    folder = source / "workload"
    folder.mkdir()
    folder.chmod(0o755)
    child = folder / "child"
    child.touch(mode=0o644)
    nested = folder / "subdirectory"
    nested.mkdir(mode=0o755)
    leaf = nested / "leaf"
    leaf.touch(mode=0o644)
    with panel(executable, root, source, target) as terminal:
        terminal.send(b"\x01")  # Ctrl+A.
        set_y, set_x = wait_position(terminal, b"{ Set }")
        mode_y, mode_x = wait_position(terminal, b"0755", occurrences=2)
        click(terminal, set_x - 21, set_y - 4)  # Process subfolders.
        click(terminal, mode_x, mode_y)
        terminal.send(b"\x1b[H0750\r")
        terminal.wait_for(os.fsencode(source) + b"}")
    modes = [stat.S_IMODE(path.stat().st_mode) for path in (folder, child, nested, leaf)]
    if modes != [0o750] * 4:
        raise RuntimeError(f"incorrect recursive modes: {modes!r}")
    print("Ctrl+A applied permissions to the selected directory and its descendants")


def check_time(executable, root, source, target):
    item = source / "file"
    item.write_text("test")
    modification = int(time.mktime((2024, 2, 4, 12, 34, 56, 0, 0, -1)))
    access = int(time.mktime((2034, 2, 4, 9, 8, 7, 0, 0, -1)))
    os.utime(item, (access, modification))
    with panel(executable, root, source, target) as terminal:
        terminal.send(b"\x01")
        row, column = wait_position(terminal, b"12:34:56.000")
        click(terminal, column, row)
        terminal.send(b"\x1b[H123451000\r")
        terminal.wait_for(os.fsencode(source) + b"}")
    result = item.stat()
    if (result.st_atime, result.st_mtime) != (access, modification - 5):
        raise RuntimeError(f"incorrect access or modification time: {result!r}")
    print("Ctrl+A changed only the requested timestamp")


def check_trash(executable, root, source, target, replace):
    home = root / "home"
    custom = home / ".config" / "far2l" / "trash.sh"
    custom.parent.mkdir(parents=True)
    guard = root / "bin" / "kioclient"
    guard.parent.mkdir()
    guard.write_text("#!/bin/sh\nexit 125\n")
    guard.chmod(0o700)  # Block access to installed trash utilities.
    body = 'mv "$1" "$FAR2L_TEST_TRASH/" || exit 2\n'
    if replace:
        body += 'printf replacement > "$1"\nexit 1\n'
    else:
        body += "exit 0\n"
    custom.write_text(body)
    custom.chmod(0o700)
    item = source / "-quoted ' $item"
    if replace:
        item.write_text("original")
    else:
        item.mkdir()
        (item / "child").write_text("original")

    env = {"HOME": str(home), "PATH": f"{guard.parent}:{os.environ['PATH']}",
           "FAR2L_TEST_TRASH": str(target)}
    options = ("-set:System.DeleteToRecycleBin=1", "-set:Interface.DelShowTotal=1",
               "-set:Confirmations.Delete=0", "-set:Confirmations.DeleteFolder=0")
    moved = target / item.name
    with panel(executable, root, source, target, options, env) as terminal:
        terminal.send(b"\x1b[19~")
        if replace:
            terminal.wait_for(b"Cannot delete the file", b"{ Skip } [ Cancel ]")
            terminal.send(b"\r")
        wait_until(terminal, moved.exists, "selected item in the test trash")

    if replace:
        if moved.read_text() != "original" or item.read_text() != "replacement":
            raise RuntimeError("trash failure affected the replacement")
        print("F8 offered Skip/Cancel after a partial trash failure and preserved the replacement")
    else:
        if item.exists() or (moved / "child").read_text() != "original":
            raise RuntimeError("trash did not move the intact directory")
        moved.rename(item)
        print("F8 moved the directory through the user handler and preserved its contents")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("far2l", type=Path)
    args = parser.parse_args()
    executable = str(args.far2l.resolve(strict=True))
    for scenario in (check_refresh, check_recursive_mode, check_time, check_trash):
        for replace in ((False, True) if scenario == check_trash else (None,)):
            with tempfile.TemporaryDirectory(prefix="far2l-ops-") as work:
                root = Path(work).resolve()
                source, target = root / "source", root / "target"
                source.mkdir()
                target.mkdir()
                if replace is None:
                    scenario(executable, root, source, target)
                else:
                    scenario(executable, root, source, target, replace)


if __name__ == "__main__":
    main()
