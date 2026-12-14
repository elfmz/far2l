#!/usr/bin/env python3
"""Verify early fallback and late read errors in a macOS TESTING terminal build."""

import argparse
import errno
import os
import pathlib
import re
import sys
import tempfile
import time

from BenchmarkDirectoryOpen import Terminal


def select_folder(terminal):
    terminal.wait_for(b"Help - FAR2L")
    terminal.send(b"\x1b")
    terminal.wait_for(b"OSC52")
    terminal.send(b"\x1b")
    terminal.drain(0.125)
    terminal.send(b"\x1b[B")
    terminal.drain(0.05)


def open_panel(executable, root, source, mode):
    terminal = Terminal(executable, root / mode, source.parent, root, mode, ("-set:Language.Main=English",))
    try:
        select_folder(terminal)
        terminal.send(b"\r")
        if mode == "bulk-fail-later":
            terminal.wait_for(b"Cannot read folder contents")
            terminal.send(b"\r")
        terminal.wait_for(b"f-", os.fsencode(source) + b"}")
        end = re.search(rb"PanelRead .* entries=(\d+) error=(\d+) path=" + re.escape(os.fsencode(source)) + rb"\n",
                        terminal.log.read_bytes())
        if end is None:
            raise RuntimeError("no completed panel scan")
        return tuple(map(int, end.groups()))
    except Exception:
        if terminal.log.exists():
            print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
        raise
    finally:
        terminal.close()


def try_move(executable, root, source, target, inject_error):
    mode = "posix-fail-later" if inject_error else None
    options = ("-set:Language.Main=English", "-set:Interface.CopyShowTotal=0", "-set:System.HowCopySymlink=0")
    terminal = Terminal(executable, root / ("fail" if inject_error else "retry"), source.parent,
                        target, mode, options)
    try:
        select_folder(terminal)
        terminal.send(b"\x1b[17~")
        terminal.wait_for(b"Rename/Move")
        terminal.send(b"\r")
        if inject_error:
            terminal.wait_for(b"Cannot read folder contents")
            terminal.send(b"\r")
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if b"BackgroundTaskFinished('CP')" in terminal.log.read_bytes():
                return
            terminal.read(0.01)
        raise RuntimeError("background move did not complete")
    except Exception:
        if terminal.log.exists():
            print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
        raise
    finally:
        terminal.close()


def check_move(executable, root, target):
    source = root / "left" / "workload"
    source.mkdir(parents=True)
    contents = {f"f{i:03}.dat": f"file {i}".encode() for i in range(8)}
    for name, data in contents.items():
        (source / name).write_bytes(data)
    if source.stat().st_dev == target.stat().st_dev:
        raise RuntimeError("move test needs a second volume")
    os.environ["FAR2L_TEST_ENUMERATION_FAIL_DIRECTORY"] = str(source)

    def destination_files():
        result = {entry.name: entry.read_bytes() for entry in (target / source.name).iterdir()}
        if sys.platform == "darwin":
            for name in list(result):
                # macOS stores metadata in AppleDouble sidecars on exFAT.
                if name.startswith("._") and name[2:] in result and result[name].startswith(b"\0\x05\x16\x07"):
                    del result[name]
        return result

    try_move(executable, root, source, target, True)
    remaining = {entry.name: entry.read_bytes() for entry in source.iterdir()}
    moved = destination_files()
    if not remaining or not moved or remaining.keys() & moved.keys() or remaining | moved != contents:
        raise RuntimeError(f"incorrect interrupted move: remaining={sorted(remaining)}, moved={sorted(moved)}")
    try_move(executable, root, source, target, False)
    if source.exists() or destination_files() != contents:
        raise RuntimeError("retry did not finish the move")
    print(f"cross-volume F6: {len(remaining)} files retained after a read error; retry verified all {len(contents)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("far2l", type=pathlib.Path)
    parser.add_argument("--move-target", type=pathlib.Path, help="test an interrupted F6 on a second volume")
    args = parser.parse_args()
    executable = str(args.far2l.resolve(strict=True))
    os.environ["FAR2L_TEST_PANEL_PROFILE"] = "1"
    with tempfile.TemporaryDirectory(prefix="far2l-panel-") as directory:
        root = pathlib.Path(directory).resolve()
        if args.move_target:
            with tempfile.TemporaryDirectory(prefix="far2l-move-", dir=args.move_target) as target:
                check_move(executable, root, pathlib.Path(target).resolve())
            return
        source = root / "left" / "sample"
        source.mkdir(parents=True)
        for i in range(1600):
            (source / f"f-{i:06}.dat").touch()
        early = open_panel(executable, root, source, "bulk-fail-first")
        if early != (1601, errno.ENOLINK):
            raise RuntimeError(f"early fallback did not show all entries: {early}")
        late = open_panel(executable, root, source, "bulk-fail-later")
        if not (1 < late[0] < early[0] and late[1] == errno.EIO):
            raise RuntimeError(f"late error lost its partial result or status: {late}")
        print(f"early fallback: {early[0] - 1} entries; late error: {late[0] - 1} entries and warning")


if __name__ == "__main__":
    main()
