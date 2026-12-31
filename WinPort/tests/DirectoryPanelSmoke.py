#!/usr/bin/env python3
"""Verify early fallback and late read errors in a macOS TESTING terminal build."""

import argparse
import errno
import os
import pathlib
import re
import sys
import tempfile

from BenchmarkDirectoryOpen import Terminal
from FileOperationSmoke import click, wait_position


def open_panel(executable, root, source, mode):
    terminal = Terminal(executable, root / mode, source.parent, root, mode, ("-set:Language.Main=English",))
    try:
        terminal.select_first()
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
        terminal.select_first()
        terminal.send(b"\x1b[17~")
        terminal.wait_for(b"Rename/Move")
        previous_reads = terminal.panel_reads(source.parent)
        terminal.send(b"\r")
        if inject_error:
            terminal.wait_for(b"Cannot read folder contents")
            terminal.send(b"\r")
        terminal.wait_panel_refresh(source.parent, previous_reads)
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


def check_copy_preflight(executable, root):
    source = root / "source" / "workload"
    source.mkdir(parents=True)
    for index in range(10):
        (source / f"f{index:03}.txt").write_text(f"payload {index}")
    targets = [root / "destination1", root / "destination2"]
    for target in targets:
        target.mkdir()
    options = ("-set:Language.Main=English", "-set:System.MultiCopy=1", "-set:Interface.CopyShowTotal=1")
    environment = {"FAR2L_TEST_ENUMERATION_FAIL_DIRECTORY": str(source)}
    terminal = Terminal(executable, root / "profile", source.parent, targets[0],
                        "posix-fail-later", options, environment)
    try:
        terminal.select_first()
        terminal.send(b"\x1b[15~")
        terminal.wait_for(b"Process multiple destinations")
        previous_reads = terminal.panel_reads(source.parent)
        terminal.send(b"\x19" + b";".join(os.fsencode(target) for target in targets) + b"\r")
        terminal.wait_for(b"Cannot read folder contents")
        terminal.send(b"\r")
        terminal.wait_panel_refresh(source.parent, previous_reads)
        if any(list(target.iterdir()) for target in targets):
            raise RuntimeError("copied files after preflight failed")
        print("F5 stopped both targets after a preflight read error")
    finally:
        terminal.close()



def check_move_through_parent(executable, root):
    source = root / "source"
    item = source / "workload"
    item.mkdir(parents=True)
    (item / "child").write_text("payload")
    inode = item.stat().st_ino
    left_parent, actual_parent = root / "left-parent", root / "actual-parent"
    left_parent.mkdir()
    (actual_parent / "child").mkdir(parents=True)
    (left_parent / "link").symlink_to(actual_parent / "child", target_is_directory=True)
    destination = left_parent / "link" / ".." / "renamed"
    options = ("-set:Language.Main=English", "-set:System.HowCopySymlink=0")
    terminal = Terminal(executable, root / "profile", source, left_parent, None, options)
    try:
        terminal.select_first()
        terminal.send(b"\x1b[17~")
        terminal.wait_for(b"Rename/Move")
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\x19" + os.fsencode(destination) + b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
        moved = actual_parent / "renamed"
        if item.exists() or (left_parent / "renamed").exists() or moved.stat().st_ino != inode:
            raise RuntimeError("F6 resolved the parent before resolving the symlink")
        if (moved / "child").read_text() != "payload":
            raise RuntimeError("F6 moved the wrong contents")
        print("F6 resolved a parent component through the symlink and preserved the inode")
    finally:
        terminal.close()


def check_move_destination(executable, root, suffix):
    source, target = root / "source", root / "target"
    item = source / "workload"
    item.mkdir(parents=True)
    (item / "child").write_text("payload")
    target.mkdir()
    destination = target / "new"
    options = ("-set:Language.Main=English", "-set:System.HowCopySymlink=0", "-set:Descriptions.UpdateMode=0")
    terminal = Terminal(executable, root / "profile", source, target, None, options)
    try:
        terminal.select_first()
        terminal.send(b"\x1b[17~")
        terminal.wait_for(b"Rename/Move")
        previous_reads = terminal.panel_reads(source)
        # pathlib would strip the terminal slash or dot.
        terminal.send(b"\x19" + os.fsencode(destination) + suffix + b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
        moved = destination / item.name if suffix else destination
        if item.exists() or (moved / "child").read_text() != "payload":
            raise RuntimeError(f"F6 used the wrong destination for new{suffix.decode()}")
        print(f"F6 moved to {moved.relative_to(target)} for new{suffix.decode()}")
    finally:
        terminal.close()


def check_copy_through_parent(executable, root, missing=False):
    source = root / "source"
    item = source / "workload"
    item.mkdir(parents=True)
    (item / "child").write_text("payload")
    (item / "relative-link").symlink_to("child")
    left_parent, actual_parent = root / "left-parent", root / "actual-parent"
    (left_parent / "out").mkdir(parents=True)
    (actual_parent / "out").mkdir(parents=True)
    (actual_parent / "child").mkdir()
    if missing:
        (left_parent / "link").symlink_to(actual_parent, target_is_directory=True)
        destination = left_parent / "link" / "missing" / ".." / "out"
    else:
        (left_parent / "link").symlink_to(actual_parent / "child", target_is_directory=True)
        destination = left_parent / "link" / ".." / "out"
    options = ("-set:Language.Main=English", "-set:System.HowCopySymlink=0")
    terminal = Terminal(executable, root / "profile", source, left_parent, None, options)
    try:
        terminal.select_first()
        terminal.send(b"\x1b[15~")
        terminal.wait_for(b"Copy")
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\x19" + os.fsencode(destination) + b"/\r")
        terminal.wait_panel_refresh(source, previous_reads)
        copied = actual_parent / "out" / "workload"
        if list((left_parent / "out").iterdir()) or (copied / "child").read_text() != "payload":
            raise RuntimeError("F5 split the result between the lexical and filesystem parents")
        if os.readlink(copied / "relative-link") != "child":
            raise RuntimeError("F5 changed the copied relative symlink")
        if missing and not (actual_parent / "missing").is_dir():
            raise RuntimeError("F5 did not create the missing component before resolving ..")
        print("F5 used the same filesystem parent for both data and an as-is symlink")
    finally:
        terminal.close()


def check_copy_destination(executable, root, scenario):
    source, target = root / "source", root / "target"
    source.mkdir(parents=True)
    target.mkdir()
    item = source / "file.dat"
    item.write_bytes(b"source data")
    destination = target / item.name
    if scenario == "dangling":
        destination.symlink_to("../new-target")
    else:
        destination.write_bytes(b"original")
    if scenario == "replace":
        item.chmod(0o1755)
    terminal = Terminal(executable, root / "profile", source, target, None,
                        ("-set:Language.Main=English", "-set:System.SmallCopyWorkers=0", "-set:System.CopyAccessMode=1"))
    try:
        terminal.select_first()
        terminal.send(b"\x1b[15~")
        terminal.wait_for(b"Copy")
        terminal.send(b"\r")
        terminal.wait_for(b"File already exists", b"Overwrite")
        if scenario != "dangling":
            destination.rename(root / "previous")
            if scenario == "replace":
                destination.write_bytes(b"replacement")
                destination.chmod(0o1755)
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"o")
        if scenario != "dangling":
            terminal.wait_for(b"Cannot copy", b"Retry")
            if scenario == "replace" and destination.read_bytes() != b"replacement":
                raise RuntimeError("F5 overwrote an unapproved replacement")
            terminal.send(b"\r")
            if scenario == "replace":
                terminal.wait_for(b"File already exists", b"Overwrite")
                terminal.send(b"o")
        terminal.wait_panel_refresh(source, previous_reads)
        if item.read_bytes() != b"source data" or destination.read_bytes() != b"source data":
            raise RuntimeError(f"F5 did not finish after {scenario}")
        if scenario == "dangling":
            if os.readlink(destination) != "../new-target":
                raise RuntimeError("F5 changed the dangling link")
        elif (root / "previous").read_bytes() != b"original":
            raise RuntimeError("F5 changed the original file after it moved")
        if scenario == "replace" and destination.stat().st_mode & 0o7777 != 0o1755:
            raise RuntimeError("F5 dropped the sticky bit on the staged replacement")
        print(f"F5 destination verified: {scenario}")
    finally:
        terminal.close()


def check_file_move(executable, root, target, replace, write_only=False, bad_prefix=False, empty=False,
                    operation="resume", skip_delete=False):
    source = root / "source"
    source.mkdir(parents=True)
    filtered = operation in ("copy", "overwrite")
    relative = "sub/file.dat" if filtered else "file.dat"
    if skip_delete:
        relative = "a.dat"
        (source / "z.dat").touch()
        (source / "Descript.ion").write_bytes(b"a.dat original description\r\n")
        (target / "Descript.ion").write_bytes(b"other untouched\r\n")
    item, destination = source / relative, target / relative
    item.parent.mkdir(exist_ok=True)
    original = b"" if empty else b"matching prefix" + bytes(range(256)) * 300
    item.write_bytes(original)
    item.chmod(0o400)
    prefix = b"wrong prefix" if bad_prefix else b"matching prefix"
    if operation != "copy":
        destination.parent.mkdir(exist_ok=True)
        destination.write_bytes(b"" if empty or write_only else prefix)
    if empty:
        stamp = 1_700_000_000_000_000_000
        os.utime(item, ns=(stamp, stamp))
        target_stamp = stamp + (1_000_000_000 if replace == "timestamp" else 0)
        os.utime(destination, ns=(target_stamp, target_stamp))
        destination.chmod(0)
        protected = destination.stat()
    elif replace == "setid":
        destination.chmod(0o4755)
    elif replace == "copy-mode":
        destination.chmod(0o644)
    elif write_only:
        destination.chmod(0o200)
        try:
            with destination.open("rb"):
                pass
        except PermissionError:
            pass
        else:
            print("SKIP write-only resume: this process can read a mode-0200 file")
            return
    elif bad_prefix or replace in ("before-write", "fifo"):
        destination.chmod(0o444)
    options = ("-set:Language.Main=English", "-set:System.HowCopySymlink=0", "-set:System.UseCOW=0",
               "-set:System.SudoEnabled=0", "-set:Confirmations.RO=1")
    if skip_delete:
        options += ("-set:Descriptions.UpdateMode=2",)
    if empty and sys.platform.startswith("linux"):
        options += ("-set:System.CopyXAttr=1",)
    terminal = Terminal(executable, root / "profile", source, target, None, options)
    try:
        terminal.select_first()
        if skip_delete:
            terminal.send(b"\x1b[2~")  # Mark the source before F6.
        terminal.send(b"\x1b[17~")
        if filtered:
            # Filtering a directory forces copy + delete even on the same volume.
            row, column = wait_position(terminal, b"se filter")
            click(terminal, column - 4, row)
        else:
            terminal.wait_for(b"Rename/Move")
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\r")
        if operation == "overwrite":
            terminal.wait_for(b"File already exists", b"Overwrite")
            terminal.send(b"o")
        elif operation != "copy":
            row, column = wait_position(terminal, b"pend" if operation == "append" else b"esume")
            terminal.output.clear()
            click(terminal, column, row)
        if bad_prefix or empty or replace in ("before-write", "fifo"):
            terminal.wait_for(b"The file is read only", b"{ Resume }")
            if replace in ("before-write", "fifo"):
                preserved = destination.with_name("original.data")
                destination.rename(preserved)
                if replace == "fifo":
                    os.mkfifo(destination, 0o600)
                else:
                    destination.write_bytes(prefix)
                    destination.chmod(0o600)
            terminal.send(b"\r")
        if replace in ("before-write", "fifo"):
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\x1b")
            terminal.wait_panel_refresh(source, previous_reads)
            unchanged = destination.is_fifo() if replace == "fifo" else destination.read_bytes() == prefix
            if (item.read_bytes() != original or not unchanged or preserved.read_bytes() != prefix
                    or destination.stat().st_mode & 0o777 != 0o600 or preserved.stat().st_mode & 0o777 != 0o444):
                raise RuntimeError("F6 changed files after the destination was replaced before writing")
            print(f"F6 rejected the replacement before writing ({replace})")
            return
        if replace == "setid":
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\x1b")
            terminal.wait_panel_refresh(source, previous_reads)
            if (item.read_bytes() != original or destination.read_bytes() != prefix
                    or destination.stat().st_mode & 0o7777 != 0o4755):
                raise RuntimeError("rejected F6 resume modified a set-ID target")
            print("F6 preserved the set-ID target and source when appending was unsafe")
            return
        if replace in ("timestamp", "protected-mode"):
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\x1b")
            terminal.wait_panel_refresh(source, previous_reads)
            result = destination.stat()
            if (item.read_bytes() != b"" or result.st_size != 0 or result.st_mode & 0o777
                    or (result.st_dev, result.st_ino, result.st_mtime_ns)
                    != (protected.st_dev, protected.st_ino, protected.st_mtime_ns)):
                raise RuntimeError("F6 changed an empty file with protected metadata")
            print(f"F6 preserved both files when it could not update protected metadata ({replace})")
            return
        if empty:
            terminal.wait_for(b"Do you wish to delete it?")
            terminal.send(b"d")
            terminal.wait_panel_refresh(source, previous_reads)
            result = destination.stat()
            if (item.exists() or result.st_size != 0 or result.st_mode & 0o777
                    or (result.st_dev, result.st_ino, result.st_mtime_ns)
                    != (protected.st_dev, protected.st_ino, protected.st_mtime_ns)):
                raise RuntimeError("empty F6 resume did not preserve the protected destination")
            print("F6 finished an empty resume while retaining mode 0000")
            return
        if bad_prefix:
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\x1b")
            terminal.wait_panel_refresh(source, previous_reads)
            if (item.read_bytes() != original or destination.read_bytes() != prefix
                    or destination.stat().st_mode & 0o777 != 0o444):
                raise RuntimeError("rejected F6 resume changed the read-only destination")
            print("F6 preserved the read-only destination after rejecting a mismatched prefix")
            return
        if write_only:
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\x1b")
            terminal.wait_panel_refresh(source, previous_reads)
            if item.read_bytes() != original or destination.stat().st_size != 0:
                raise RuntimeError("F6 changed files when it could not verify a write-only destination")
            print("F6 left both files intact when the empty destination could not be verified")
            return
        terminal.wait_for(b"Do you wish to delete it?")
        if skip_delete:
            previous_reads = terminal.panel_reads(source)
            terminal.send(b"s")
            terminal.wait_panel_refresh(source, previous_reads)
            expected = prefix + original if operation == "append" else original
            if item.read_bytes() != original or destination.read_bytes() != expected:
                raise RuntimeError("skipping source removal changed the transfer result")
            # Move the cursor to z.dat. F5 must still use the marked a.dat.
            terminal.send(b"\x1b[F\x1b[15~")
            terminal.wait_for(b"Copy a.dat to:")
            terminal.send(b"\x1b")
            for directory, records in ((source, ["a.dat original description"]),
                                       (target, ["other untouched", "a.dat original description"])):
                saved = (directory / "Descript.ion").read_text(encoding="utf-8-sig").splitlines()
                if sorted(saved) != sorted(records):
                    raise RuntimeError(f"F6 {operation} after Skip in {directory}: {saved!r}")
            print(f"F6 {operation} kept the source and both descriptions after Skip")
            return
        if replace == "copy-mode":
            terminal.send(b"d")
            terminal.wait_panel_refresh(source, previous_reads)
            if item.exists() or destination.read_bytes() != original or destination.stat().st_mode & 0o777 != 0o400:
                raise RuntimeError("same-volume F6 resume did not apply source access mode")
            print("Same-volume F6 applied source access mode before deleting the original")
            return
        if replace is not None:
            replaced = item if replace == "source" else destination
            preserved = replaced.with_name("original.data")
            replaced.rename(preserved)
            replaced.write_bytes(b"another process's file")
        terminal.send(b"d")
        if replace is not None:
            terminal.wait_for(b"Cannot move")
            terminal.send(b"\r")
        terminal.wait_panel_refresh(source, previous_reads)
        expected = prefix + original if operation == "append" else original
        if replace is None:
            if item.exists() or destination.read_bytes() != expected:
                raise RuntimeError("F6 did not finish a verified move")
        else:
            actual_source = preserved if replace == "source" else item
            actual_destination = destination if replace == "source" else preserved
            if (not replaced.exists() or replaced.read_bytes() != b"another process's file"
                    or actual_source.read_bytes() != original or actual_destination.read_bytes() != expected):
                raise RuntimeError(f"F6 affected files after the {replace} changed during confirmation")
        print(f"F6 {operation} verified after confirmation (path replaced: {replace or 'none'})")
    except Exception:
        if terminal.log.exists():
            print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
        raise
    finally:
        terminal.close()


def check_resumed_link(executable, root, target):
    source = root / "source"
    source.mkdir(parents=True)
    item, destination = source / "file.dat", target / "file.dat"
    referent = root / "content.dat"
    original = b"matching prefix" + bytes(range(256)) * 300
    referent.write_bytes(original)
    item.symlink_to(referent)
    destination.write_bytes(b"matching prefix")
    options = ("-set:Language.Main=English", "-set:System.HowCopySymlink=2", "-set:System.UseCOW=0")
    terminal = Terminal(executable, root / "profile", source, target, None, options)
    try:
        terminal.select_first()
        terminal.send(b"\x1b[17~")
        terminal.wait_for(b"Rename/Move")
        previous_reads = terminal.panel_reads(source)
        terminal.send(b"\r")
        row, column = wait_position(terminal, b"esume")
        click(terminal, column, row)
        terminal.wait_panel_refresh(source, previous_reads)
        if item.is_symlink() or destination.read_bytes() != original or referent.read_bytes() != original:
            raise RuntimeError("F6 did not remove only the link after resuming its contents")
        print("F6 resumed a copied symlink's contents and removed only the original link")
    finally:
        terminal.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("far2l", type=pathlib.Path)
    parser.add_argument("--move-target", type=pathlib.Path, help="test an interrupted F6 on a second volume")
    args = parser.parse_args()
    executable = str(args.far2l.resolve(strict=True))
    os.environ["FAR2L_TEST_PANEL_PROFILE"] = "1"
    with tempfile.TemporaryDirectory(prefix="far2l-panel-") as directory:
        root = pathlib.Path(directory).resolve()
        check_copy_preflight(executable, root / "preflight")
        for scenario in ("dangling", "replace", "remove"):
            check_copy_destination(executable, root / scenario, scenario)
        check_move_through_parent(executable, root / "parent-move")
        for index, suffix in enumerate((b"/.", b"/", b"")):
            check_move_destination(executable, root / f"move-destination-{index}", suffix)
        check_copy_through_parent(executable, root / "parent-copy")
        check_copy_through_parent(executable, root / "parent-copy-missing", missing=True)
        same_volume = root / "same-volume"
        same_volume.mkdir()
        check_file_move(executable, root / "rprobe-copy-mode", same_volume, "copy-mode")
        for index, operation in enumerate(("append", "resume")):
            target = root / f"skip-target-{index}"
            target.mkdir()
            check_file_move(executable, root / f"skip-{index}", target, None,
                            operation=operation, skip_delete=True)
        for operation in ("copy", "overwrite", "append"):
            for index, replace in enumerate((None, "source", "destination")):
                tag = f"{operation[0]}probe-{index}"
                target = root / f"target-{tag}"
                target.mkdir()
                check_file_move(executable, root / tag, target, replace, operation=operation)
        if os.geteuid():
            with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=root) as target:
                check_file_move(executable, root / "rprobe-protected-mode", pathlib.Path(target),
                                   "protected-mode", empty=True)
        if args.move_target:
            with tempfile.TemporaryDirectory(prefix="far2l-move-", dir=args.move_target) as target:
                check_move(executable, root, pathlib.Path(target).resolve())
            for index, replace in enumerate((None, "source", "destination")):
                with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                    check_file_move(executable, root / f"rprobe-{index}", pathlib.Path(target).resolve(), replace)
            with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                check_file_move(executable, root / "rprobe-bad-prefix", pathlib.Path(target).resolve(),
                                   None, bad_prefix=True)
            for variant in ("before-write", "fifo", "setid"):
                with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                    check_file_move(executable, root / f"rprobe-{variant}", pathlib.Path(target).resolve(), variant)
            for variant in (None, "timestamp") if os.geteuid() else (None,):
                with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                    check_file_move(executable, root / f"rprobe-empty-{variant}", pathlib.Path(target).resolve(),
                                       variant, empty=True)
            if sys.platform.startswith("linux"):
                with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                    check_file_move(executable, root / "rprobe-write-only", pathlib.Path(target).resolve(),
                                       None, write_only=True)
            with tempfile.TemporaryDirectory(prefix="far2l-rprobe-", dir=args.move_target) as target:
                check_resumed_link(executable, root / "rprobe-linked", pathlib.Path(target).resolve())
            return
        if sys.platform != "darwin":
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
