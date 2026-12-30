#!/usr/bin/env python3
"""Exercise file operations through far2l's TTY."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import stat
import sys
import tempfile
import time

from BenchmarkDirectoryOpen import CSI, Terminal
from BenchmarkFileOperations import marker_positions
from SmallCopyF5 import wait_until


@contextmanager
def panel(executable, root, source, target, options=(), environment=None):
    terminal = Terminal(executable, root / "profile", source, target, None,
                        ("-set:Language.Main=English", *options), environment)
    try:
        terminal.select_first()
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


def check_mkdir(executable, root, source, target):
    (target / "subdir").mkdir()
    (source / "jump").symlink_to(target / "subdir", target_is_directory=True)
    (source / "exists").mkdir()
    with panel(executable, root, source, target, ("-set:System.MultiMakeDir=1",)) as terminal:
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\x1b[18~")
        terminal.wait_for(b"Make folder")
        terminal.send(b"jump/../created;new/deep/leaf;exists;more/end\r")
        terminal.wait_for(b"Cannot create the folder", b"exists")
        terminal.send(b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
        terminal.send(b"\x1b[18~")
        terminal.wait_for(b"Make folder")
        terminal.send(b"\x19cancelled\x1b")  # Ctrl+Y clears the history entry, then Escape cancels.
        terminal.drain(0.1)

    expected = [target / "created", source / "new/deep/leaf", source / "exists", source / "more/end"]
    if not all(path.is_dir() for path in expected):
        raise RuntimeError("F7 missed a directory before or after a conflict")
    if (source / "created").exists() or (source / "cancelled").exists():
        raise RuntimeError("F7 changed path resolution or created a cancelled directory")
    print("F7 resolved a symlink parent, created missing ancestors, and kept processing after a conflict")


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
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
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
    nested.chmod(0o111)
    with panel(executable, root, source, target, ("-set:System.SudoEnabled=0",)) as terminal:
        terminal.send(b"\x01")  # Ctrl+A.
        set_y, set_x = wait_position(terminal, b"{ Set }")
        mode_y, mode_x = wait_position(terminal, b"0755", occurrences=2)
        click(terminal, set_x - 21, set_y - 4)  # Process subfolders.
        click(terminal, mode_x, mode_y)
        terminal.send(b"\x1b[H0750\r")
        terminal.wait_for(os.fsencode(source) + b"}")
        deadline = time.monotonic() + 5
        while True:
            modes = [stat.S_IMODE(path.stat().st_mode) for path in (folder, child, nested, leaf)]
            if modes == [0o750] * 4 or time.monotonic() >= deadline:
                break
            terminal.read(0.05)
    if modes != [0o750] * 4:
        raise RuntimeError(f"incorrect recursive modes: {modes!r}")
    print("Ctrl+A applied permissions to the selected directory and its descendants")


def wait_for_timestamp(terminal, item, access, modification, timeout=5):
    deadline = time.monotonic() + timeout
    while True:
        result = item.stat()
        if result.st_atime != access:
            raise RuntimeError(f"unexpected access time: {result!r}")
        if result.st_mtime == modification:
            return
        if time.monotonic() >= deadline:
            raise RuntimeError(f"incorrect modification time: {result!r}")
        terminal.read(0.05)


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
        wait_for_timestamp(terminal, item, access, modification - 5)
    print("Ctrl+A changed only the requested timestamp")


def check_blank_times(executable, root, source, target):
    item = source / "file"
    item.touch()
    access, modified = 1_702_000_000_123_456_700, 1_702_100_000_234_567_800
    os.utime(item, ns=(access, modified))
    with panel(executable, root, source, target) as terminal:
        terminal.send(b"\x01")
        row, column = wait_position(terminal, b"lank")
        click(terminal, column, row)
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
    result = item.stat()
    if (result.st_atime_ns, result.st_mtime_ns) != (access, modified):
        raise RuntimeError("blank timestamp fields changed the existing times")
    print("Ctrl+A left sub-millisecond timestamps intact with blank fields")


def check_delete_empty_child(executable, root, source, target):
    folder = source / "workload"
    folder.mkdir()
    (folder / "closed").mkdir(mode=0)
    (folder / "other").touch()
    (folder / "readonly").mkdir()
    (folder / "readonly" / "closed").mkdir(mode=0)
    (folder / "readonly").chmod(0o555)
    options = ("-set:System.DeleteToRecycleBin=0", "-set:System.SudoEnabled=0",
               "-set:Confirmations.Delete=0", "-set:Confirmations.DeleteFolder=0", "-set:Confirmations.RO=0")
    with panel(executable, root, source, target, options) as terminal:
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\x1b[19~")
        terminal.wait_panel_refresh(source, previous_reads)
    if folder.exists():
        raise RuntimeError("F8 left an unreadable empty child or its siblings")
    print("F8 removed an unreadable empty subdirectory without elevation")


def check_delete_links(executable, root, source, target):
    folder = source / "workload"
    folder.mkdir()
    file_target = target / "file"
    file_target.write_text("payload")
    file_target.chmod(0o400)
    directory_target = target / "directory"
    directory_target.mkdir(mode=0o500)
    (folder / "file-link").symlink_to(file_target)
    (folder / "directory-link").symlink_to(directory_target, target_is_directory=True)
    folder.chmod(0o555)
    options = ("-set:System.DeleteToRecycleBin=0", "-set:System.SudoEnabled=0",
               "-set:Confirmations.Delete=0", "-set:Confirmations.DeleteFolder=0", "-set:Confirmations.RO=0")
    try:
        with panel(executable, root, source, target, options) as terminal:
            previous_reads = terminal.panel_reads(source)
            terminal.send(b"\x1b[19~")
            terminal.wait_panel_refresh(source, previous_reads)
        if folder.exists() or file_target.read_text() != "payload":
            raise RuntimeError("F8 did not remove the links or changed their targets")
        modes = [stat.S_IMODE(path.stat().st_mode) for path in (file_target, directory_target)]
        if modes != [0o400, 0o500]:
            raise RuntimeError(f"F8 changed link target permissions: {modes}")
        print("F8 deleted links in a read-only directory and preserved both targets")
    finally:
        if folder.exists():
            folder.chmod(0o755)
        directory_target.chmod(0o700)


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
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\x1b[19~")
        if replace:
            terminal.wait_for(b"Cannot delete the file", b"{ Skip } [ Cancel ]")
            previous_reads = terminal.panel_reads(source)
            terminal.send(b"\r")
            terminal.wait_panel_refresh(source, previous_reads)
        wait_until(terminal, moved.exists, "selected item in the test trash")
        if not replace:
            def completed():
                visible = CSI.sub(b"", terminal.output)
                if b"Cannot delete the file" in visible or b"{ Skip } [ Cancel ]" in visible:
                    raise RuntimeError("trash handler moved the item but far2l reported failure")
                return terminal.panel_reads(source) > previous_reads

            wait_until(terminal, completed, "panel refresh after successful trash operation")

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
    os.environ["FAR2L_TEST_PANEL_PROFILE"] = "1"
    for scenario in (check_mkdir, check_refresh, check_recursive_mode, check_time, check_blank_times,
                     check_delete_empty_child, check_delete_links, check_trash):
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
