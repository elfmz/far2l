#!/usr/bin/env python3
"""Exercise real F5 batches in a TESTING=YES far2l terminal build."""

import argparse
import errno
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
        if path.is_symlink():
            result[path.relative_to(directory).as_posix()] = ("symlink", os.readlink(path))
            continue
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
            terminal.select_first()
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


def run(executable, scenario, batch_selected):
    with tempfile.TemporaryDirectory(prefix="far2l-f5-") as temporary:
        root = pathlib.Path(temporary).resolve()
        left, right = root / "left", root / "right"
        left.mkdir()
        right.mkdir()
        selected = scenario == "selected"
        source, target = (left, right) if selected else (left / "workload", right / "workload")
        directory_link = scenario == "replace-queued-with-directory-link"
        queued_replacement = directory_link or scenario in ("replace-queued-source", "replace-queued-with-link")
        make_files(source, 16 if queued_replacement else 160)
        if scenario == "nested":
            make_files(source / "alpha", 16, 200)
            make_files(source / "beta", 16, 400)
        target.mkdir(exist_ok=True)
        if queued_replacement:
            # One batch, in the same readdir order as the copy cursor.
            order = [item.name for item in source.iterdir()]
            conflict = target / order[1]
            queued_name = order[2]
            # Exercise this case regardless of the filesystem's directory order.
            (source / conflict.name).chmod(0o400)
        else:
            conflict = target / "f0001.dat"
        original = manifest(source)
        expected = {name: original[name] for name in sorted(original)[:24]} if selected else original.copy()
        if scenario in ("skip", "replace-source"):
            conflict.write_bytes(ORIGINAL)
            conflict.chmod(stat.S_IMODE((source / conflict.name).stat().st_mode))
            skipped = manifest(target)

        options = ["-set:Language.Main=English", "-set:System.SmallCopyWorkers=4",
                   "-set:Confirmations.Esc=0", f"-set:System.HowCopySymlink={2 if directory_link else 0}"]
        release = root / "release-publication"
        late_conflict = scenario == "overwrite" or queued_replacement
        revalidate_stage = scenario == "replace-staged-source"
        env = {"FAR2L_TEST_SMALL_COPY_PAUSE_FILE": str(release),
               "FAR2L_TEST_SMALL_COPY_PAUSE_BATCH": "2" if scenario == "cancel" else "1"} \
            if late_conflict or revalidate_stage or scenario == "cancel" else None
        terminal = Terminal(executable, root / "profile", left, right, None, options, env)
        try:
            terminal.select_first()
            if selected:
                terminal.send(b"\x1b[2~" * len(expected))  # Insert selects the file and advances the cursor.
            terminal.drain(0.03)
            previous_reads = terminal.panel_reads(left)
            start_copy(terminal)
            if env is not None:
                wait_until(terminal, lambda: "SmallFileCopy: publication paused" in terminal.log.read_text(),
                           "the batch to stop before publication")
            elif (not selected or batch_selected) and scenario not in ("skip", "replace-source"):
                wait_until(terminal, lambda: "SmallFileCopy: batch started" in terminal.log.read_text(),
                           "the parallel batch to start")

            if late_conflict:
                with conflict.open("xb") as stream:
                    stream.write(ORIGINAL)
                # readdir may pick a read-only source. Avoid a second confirmation.
                conflict.chmod(stat.S_IMODE((source / conflict.name).stat().st_mode) | stat.S_IWUSR)
                release.touch()
            if revalidate_stage:
                marker = "SmallFileCopy: first staged file="
                staged = next((line[len(marker):] for line in terminal.log.read_text().splitlines()
                               if line.startswith(marker)), None)
                if staged is None:
                    raise RuntimeError("the first file had no completed stage")
                item = source / staged
                info = item.stat()
                replacement = root / "replacement"
                replacement.write_bytes(os.urandom(max(info.st_size, 1)))
                replacement.chmod(stat.S_IMODE(info.st_mode))
                os.utime(replacement, ns=(info.st_atime_ns, info.st_mtime_ns))
                replacement.replace(item)
                original = manifest(source)
                expected = original.copy()
                release.touch()
            if scenario in ("skip", "overwrite", "replace-source") or queued_replacement:
                terminal.wait_for(b"File already exists", b"Overwrite", b"Skip")
                if conflict.read_bytes() != ORIGINAL:
                    raise RuntimeError("batch modified a conflict before the dialog was answered")
                if scenario == "replace-source" or queued_replacement:
                    filename = queued_name if queued_replacement else conflict.name
                    if queued_replacement and (target / filename).exists():
                        raise RuntimeError("the next source was already published")
                    source_file = source / filename
                    old = source_file.stat()
                    replacement = root / "replacement"
                    if directory_link or scenario == "replace-queued-with-link":
                        referent = root / "referent"
                        if directory_link:
                            referent.mkdir()
                            (referent / "nested").write_bytes(b"symlink directory contents")
                        else:
                            referent.write_bytes(b"symlink contents")
                        replacement.symlink_to(referent, target_is_directory=directory_link)
                    else:
                        replacement.write_bytes(os.urandom(old.st_size))
                        replacement.chmod(stat.S_IMODE(old.st_mode))
                        os.utime(replacement, ns=(old.st_atime_ns, old.st_mtime_ns))
                    replacement.replace(source_file)
                    original = manifest(source)
                    expected = original.copy()
                terminal.send(b"s" if scenario == "skip" else b"o")
                if directory_link:
                    terminal.wait_for(b"Cannot copy")
                    terminal.send(b"\r")
                    terminal.wait_panel_refresh(left, previous_reads)
                    copied_link = target / queued_name
                    if copied_link.exists() or copied_link.is_symlink():
                        raise RuntimeError("directory symlink was unexpectedly copied without scanning")
                    print("F5 rejected a queued directory symlink requiring traversal")
                    return
            elif scenario == "cancel":
                if not any(target.glob("f*.dat")):
                    raise RuntimeError("no files were published before the second batch")
                terminal.send(b"\x1b")

            terminal.wait_panel_refresh(left, previous_reads)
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


def batch_unavailable():
    if sys.platform == "darwin":
        return None
    if not sys.platform.startswith("linux") or not hasattr(os, "O_TMPFILE"):
        return f"small-file batching unavailable on {sys.platform}"
    with tempfile.TemporaryDirectory(prefix="far2l-f5-probe-") as directory:
        try:
            fd = os.open(directory, os.O_TMPFILE | os.O_WRONLY, 0o600)
        except OSError as error:
            if error.errno in (errno.EOPNOTSUPP, errno.EINVAL, errno.EISDIR, errno.ENOSYS):
                return f"temporary filesystem cannot stage unnamed files ({error.strerror})"
            raise
        os.close(fd)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("far2l", type=pathlib.Path)
    scenarios = ("integrity", "nested", "selected", "skip", "overwrite", "replace-source",
                 "replace-queued-source", "replace-queued-with-link", "replace-queued-with-directory-link", "cancel", "concurrent")
    staged_failures = ("staged-write", "staged-close")
    linux_cases = (*staged_failures, "replace-staged-source")
    parser.add_argument("--background-copy", action="store_true",
                        help="also check selected files in the pool and concurrent operations")
    parser.add_argument("--scenario", choices=scenarios + linux_cases)
    args = parser.parse_args()
    executable = str(args.far2l.resolve(strict=True))
    reason = batch_unavailable()
    if reason:
        print("SKIP:", reason)
        return
    os.environ["FAR2L_TEST_SMALL_COPY_DELAY_MS"] = "35"
    os.environ["FAR2L_TEST_PANEL_PROFILE"] = "1"
    if not args.background_copy:
        scenarios = tuple(s for s in scenarios if s != "concurrent")
    if sys.platform.startswith("linux"):
        scenarios += linux_cases
    for scenario in (args.scenario,) if args.scenario else scenarios:
        if scenario == "concurrent":
            run_concurrent(executable)
        else:
            if scenario in staged_failures:
                os.environ["FAR2L_TEST_SMALL_COPY_FAILURE"] = scenario.removeprefix("staged-")
            else:
                os.environ.pop("FAR2L_TEST_SMALL_COPY_FAILURE", None)
            run(executable, scenario, args.background_copy)


if __name__ == "__main__":
    main()
