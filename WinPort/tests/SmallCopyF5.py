#!/usr/bin/env python3
"""Exercise real F5 batches in a TESTING=YES far2l terminal build."""

import argparse
import os
import pathlib
import stat
import sys
import tempfile
import time

from BenchmarkDirectoryOpen import Terminal
from BenchmarkFileOperations import digest


STAMP = 1_702_000_000_123_000_000
STAGED = ".far2l-copy-*"
ORIGINAL = b"existing target"


def manifest(directory):
    result = {}
    for path in directory.rglob("*"):
        if path.is_dir():
            continue
        info = path.stat()
        result[path.relative_to(directory).as_posix()] = (digest(path), stat.S_IMODE(info.st_mode), info.st_mtime_ns)
    return result


def make_files(directory, count=160, seed=0):
    directory.mkdir(exist_ok=True)
    for index in range(count):
        path = directory / f"f{index:04}.dat"
        size = index * 257 if index != 159 else 65536
        path.write_bytes(((index + seed).to_bytes(2, "little") * ((size + 1) // 2))[:size])
        path.chmod((0o400, 0o600, 0o700)[index % 3])
        os.utime(path, ns=(STAMP, STAMP + index * 1_000_000))


def wait_until(terminal, predicate, description):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if predicate():
            return
        terminal.read(0.01)
    raise RuntimeError(f"timed out waiting for {description}")


def start_copy(terminal):
    terminal.send(b"\x1b[15~")
    terminal.wait_for(b"Copy")
    terminal.send(b"\r")


def select_first_folder(terminal):
    terminal.wait_for(b"Help - FAR2L")
    terminal.send(b"\x1b")
    terminal.wait_for(b"OSC52")
    terminal.send(b"\x1b")
    terminal.drain(0.125)
    terminal.send(b"\x1b[B")


def run_concurrent(executable):
    with tempfile.TemporaryDirectory(prefix="far2l-f5-concurrent-") as temporary:
        root = pathlib.Path(temporary).resolve()
        left, right = root / "left", root / "right"
        left.mkdir()
        right.mkdir()
        make_files(left / "first", 256)
        make_files(left / "second", 160, 300)
        options = ["-set:Language.Main=English", "-set:System.SmallCopyWorkers=4"]
        terminal = Terminal(executable, root / "profile", left, right, None, options)
        try:
            select_first_folder(terminal)
            terminal.drain(0.03)
            start_copy(terminal)
            terminal.wait_for(b"Abort")
            wait_until(terminal, lambda: "SmallFileCopy: batch started" in terminal.log.read_text(),
                       "the first batch to start")
            terminal.send(b"\r")  # The default button moves the copy into the background.
            terminal.drain(0.10)
            terminal.send(b"\x1b[B")
            terminal.drain(0.03)
            start_copy(terminal)
            wait_until(terminal, lambda: terminal.log.read_text().count("BackgroundTaskFinished('CP')") == 2,
                       "both jobs to finish")
            if "SmallFileCopy: worker total 8" not in terminal.log.read_text():
                raise RuntimeError("the two worker pools did not overlap")
            if manifest(left) != manifest(right) or any(right.rglob(STAGED)):
                raise RuntimeError("concurrent F5 left incorrect data or temporary files")
            print("concurrent: two F5 jobs shared eight workers and copied 416 files", flush=True)
        except Exception:
            if terminal.log.exists():
                print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
            raise
        finally:
            terminal.close()


def run(executable, scenario):
    with tempfile.TemporaryDirectory(prefix="far2l-f5-") as temporary:
        root = pathlib.Path(temporary).resolve()
        left, right = root / "left", root / "right"
        left.mkdir()
        right.mkdir()
        selected = scenario == "selected"
        source, target = (left, right) if selected else (left / "workload", right / "workload")
        make_files(source)
        if scenario == "nested":
            make_files(source / "alpha", 16, 200)
            make_files(source / "beta", 16, 400)
        original = manifest(source)
        expected = {name: original[name] for name in sorted(original)[:24]} if selected else original.copy()
        target.mkdir(exist_ok=True)
        conflict = target / "f0001.dat"
        if scenario in ("skip", "replace-source"):
            conflict.write_bytes(ORIGINAL)
            conflict.chmod(0o600)
            skipped = manifest(target)

        options = ["-set:Language.Main=English", "-set:System.SmallCopyWorkers=4",
                   "-set:Confirmations.Esc=0"]
        terminal = Terminal(executable, root / "profile", left, right, None, options)
        try:
            select_first_folder(terminal)
            if selected:
                terminal.send(b"\x1b[2~" * len(expected))  # Insert selects the file and advances the cursor.
            terminal.drain(0.03)
            start_copy(terminal)
            terminal.wait_for(b"Abort")
            wait_until(terminal, lambda: "SmallFileCopy: batch started" in terminal.log.read_text(),
                       "the parallel batch to start")

            if scenario == "overwrite":
                # Create the conflict after F5 has entered the parallel path.
                with conflict.open("xb") as stream:
                    stream.write(ORIGINAL)
                conflict.chmod(0o600)
            if scenario in ("skip", "overwrite", "replace-source"):
                terminal.wait_for(b"File already exists", b"Overwrite", b"Skip")
                if conflict.read_bytes() != ORIGINAL:
                    raise RuntimeError("batch modified a conflict before the dialog was answered")
                if scenario == "replace-source":
                    source_file = source / conflict.name
                    old = source_file.stat()
                    replacement = root / "replacement"
                    replacement.write_bytes(os.urandom(old.st_size))
                    replacement.chmod(stat.S_IMODE(old.st_mode))
                    os.utime(replacement, ns=(old.st_atime_ns, old.st_mtime_ns))
                    replacement.replace(source_file)
                    original = manifest(source)
                    expected = original.copy()
                terminal.send(b"s" if scenario == "skip" else b"o")
            elif scenario == "cancel":
                wait_until(terminal, lambda: any(target.glob("f*.dat"))
                           and terminal.log.read_text().count("SmallFileCopy: batch started") >= 2,
                           "published files and a new batch in flight")
                terminal.send(b"\x1b")

            wait_until(terminal, lambda: "BackgroundTaskFinished('CP')" in terminal.log.read_text(),
                       "the F5 operation to finish")
            if scenario.startswith("staged-"):
                fault = scenario.removeprefix("staged-")
                if f"injected {fault} failure" not in terminal.log.read_text():
                    raise RuntimeError(f"the staged {fault} failure did not run")
            if any(target.rglob(STAGED)):
                raise RuntimeError("F5 left temporary files")
            copied = manifest(target)
            if manifest(source) != original:
                raise RuntimeError("F5 changed the source")
            if scenario == "cancel":
                if not 0 < len(copied) < len(expected):
                    raise RuntimeError(f"cancellation left {len(copied)} files, expected a strict subset")
                if any(expected.get(name) != value for name, value in copied.items()):
                    raise RuntimeError("cancellation left incomplete files or incorrect metadata")
            else:
                if scenario == "skip":
                    expected.update(skipped)
                if copied != expected:
                    different = sorted(name for name in copied.keys() | expected.keys()
                                       if copied.get(name) != expected.get(name))
                    raise RuntimeError(f"incorrect bytes, mode, or mtime for {different[:8]}")
            print(f"{scenario}: {len(copied)} files verified", flush=True)
        except Exception:
            if terminal.log.exists():
                print(terminal.log.read_text(errors="replace")[-4000:], file=sys.stderr)
            print(bytes(terminal.output)[-4000:].decode(errors="replace"), file=sys.stderr)
            raise
        finally:
            terminal.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("far2l", type=pathlib.Path)
    scenarios = ("integrity", "nested", "selected", "skip", "overwrite", "replace-source", "cancel", "concurrent")
    staged_failures = ("staged-write", "staged-close")
    parser.add_argument("--scenario", choices=scenarios + staged_failures)
    args = parser.parse_args()
    executable = str(args.far2l.resolve(strict=True))
    os.environ["FAR2L_TEST_SMALL_COPY_DELAY_MS"] = "35"
    if sys.platform.startswith("linux"):
        scenarios += staged_failures
    for scenario in (args.scenario,) if args.scenario else scenarios:
        if scenario == "concurrent":
            run_concurrent(executable)
        else:
            if scenario in staged_failures:
                os.environ["FAR2L_TEST_SMALL_COPY_FAILURE"] = scenario.removeprefix("staged-")
                if sys.platform == "darwin":
                    os.environ["FAR2L_TEST_SMALL_COPY_USE_LINK"] = "1"
            run(executable, scenario)


if __name__ == "__main__":
    main()
