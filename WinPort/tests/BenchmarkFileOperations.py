#!/usr/bin/env python3
"""Compare F5, F6 and F8 through far2l's terminal UI on disposable trees."""

import argparse
import contextlib
import hashlib
import json
import os
import pathlib
import re
import statistics
import sys
import tempfile
import time

from BenchmarkDirectoryOpen import Terminal


TERMINAL_SEQUENCES = re.compile(rb"(\x1b\[[0-?]*[ -/]*[@-~]|\x1b\][^\x07]*\x07|[\r\n])")
SCENARIOS = {"F5": (3000, 4096), "F6": (12000, 32), "F8": (10000, 32)}
SPARSE_SIZE = 2 * 1024**3 + 123


def digest(path):
    checksum = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(chunk)
    return checksum.digest()


def make_sparse(path):
    with path.open("wb") as stream:
        for offset in (17, SPARSE_SIZE // 3 + 63, SPARSE_SIZE // 2 + 4093):
            stream.seek(offset)
            stream.write(os.urandom(8199))
        stream.seek(1024 * 1024)
        stream.write(bytes(16384))
        stream.truncate(SPARSE_SIZE)
    if path.stat().st_blocks * 512 >= SPARSE_SIZE // 2:
        raise RuntimeError("the fixture filesystem does not support sparse files")


def marker_positions(output, marker):
    row, col = 1, 1
    for part in TERMINAL_SEQUENCES.split(output):
        if part.startswith(b"\x1b["):
            fields = part[2:-1]
            if not re.fullmatch(rb"[0-9;]*", fields):
                continue
            params = [int(i or 1) for i in fields.split(b";")]
            seq = part[-1:]
            if seq in (b"H", b"f"):
                row, col = (params + [1])[:2]
            elif seq == b"G":
                col = params[0]
            elif seq == b"C":
                col += params[0]
            elif seq == b"D":
                col -= params[0]
            elif seq == b"A":
                row -= params[0]
            elif seq == b"B":
                row += params[0]
        elif part == b"\r":
            col = 1
        elif part == b"\n":
            row += 1
        elif not part.startswith(b"\x1b]"):
            if marker in part:
                # The markers are ASCII and far2l draws the panel in fixed cells.
                yield row, col + len(part[:part.index(marker)].decode(errors="replace"))
            col += len(part.decode(errors="replace"))


def wait_panel(terminal, marker, predicate):
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline and terminal.read(deadline - time.monotonic()):
        if any(predicate(y, x) for y, x in marker_positions(terminal.output, marker)):
            terminal.output.clear()
            return
    raise RuntimeError(f"panel did not show {marker!r} in the expected position")


def make_regular_fixture(source, count, size):
    tree = source / "workload"
    tree.mkdir(parents=True)
    payload = os.urandom(size)
    for i in range(count):
        (tree / f"f{i:06}.dat").write_bytes(file_data(payload, i))
    (source / "sentinel.dat").write_bytes(b"keep")
    return payload


def file_data(payload, index):
    header = index.to_bytes(8, "little")[:len(payload)]
    return header + payload[len(header):]


def verify_regular_tree(tree, count, payload):
    names = {path.name for path in tree.iterdir()}
    if names != {f"f{i:06}.dat" for i in range(count)}:
        raise RuntimeError(f"incorrect file names in {tree}")
    if any((tree / f"f{i:06}.dat").read_bytes() != file_data(payload, i) for i in range(count)):
        raise RuntimeError(f"incorrect file contents in {tree}")


def make_dense_fixture(source, size):
    tree = source / "workload"
    tree.mkdir(parents=True)
    (source / "sentinel.dat").write_bytes(b"keep")
    block = os.urandom(8 * 1024**2)
    checksum = hashlib.sha256()
    with (tree / "dense.dat").open("wb") as stream:
        for offset in range(0, size, len(block)):
            data = block[:size - offset]
            stream.write(data)
            checksum.update(data)
    return checksum.digest()


def wait_background_finished(terminal):
    marker = b"BackgroundTaskFinished('CP')"
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if marker in terminal.log.read_bytes():
            return
        terminal.read(0.005)
    raise RuntimeError("background copy or move did not report completion")


def run(executable, operation, count, size, sparse=False, shared=None, workers=None, *,
        dense=False, cow=None, destination_root=None, timings=None):
    with contextlib.ExitStack() as stack:
        directory = stack.enter_context(tempfile.TemporaryDirectory(prefix="far2l-ops-"))
        root = pathlib.Path(directory).resolve()
        source, destination = root / "left", root / "right"
        if destination_root is None:
            destination.mkdir()
        else:
            destination = pathlib.Path(stack.enter_context(tempfile.TemporaryDirectory(
                prefix="far2l-ops-target-", dir=destination_root))).resolve()
        if shared:
            source, payload = shared
        elif dense:
            payload = make_dense_fixture(source, size)
        elif not sparse:
            payload = make_regular_fixture(source, count, size)
        tree = source / "workload"
        sentinel = source / "sentinel.dat"
        if sparse:
            tree.mkdir(parents=True)
            make_sparse(tree / "sparse.dat")
            sentinel.write_bytes(b"keep")
        inode = tree.stat().st_ino
        same_volume = tree.stat().st_dev == destination.stat().st_dev
        if destination_root is not None and same_volume:
            raise RuntimeError("the requested destination is on the source volume")

        options = ["-set:Language.Main=English"]
        if workers is not None:
            options.append(f"-set:System.SmallCopyWorkers={workers}")
        if sparse:
            options.extend(("-set:System.SparseFiles=1", "-set:System.UseCOW=0"))
        if cow is not None and not sparse:
            options.append(f"-set:System.UseCOW={cow}")
        if operation == "F6":
            options.append("-set:System.HowCopySymlink=0")
        if operation == "F8":
            options.extend(("-set:Confirmations.Delete=0", "-set:Confirmations.DeleteFolder=0",
                            "-set:System.DeleteToRecycleBin=0"))

        terminal = Terminal(executable, root / "profile", source, destination, None, options)
        try:
            terminal.wait_for(b"Help - FAR2L")
            terminal.send(b"\x1b")
            terminal.wait_for(b"OSC52")
            terminal.send(b"\x1b")
            terminal.drain(0.125)
            terminal.send(b"\x1b[B")
            terminal.drain(0.03)

            if operation in ("F5", "F6"):
                terminal.send(b"\x1b[15~" if operation == "F5" else b"\x1b[17~")
                terminal.wait_for(b"Copy" if operation == "F5" else b"Rename/Move")
                start = time.perf_counter_ns()
                terminal.send(b"\r")
                wait_panel(terminal, b"workload", lambda y, x: y <= 9 and x >= 60)
            else:
                start = time.perf_counter_ns()
                terminal.send(b"\x1b[19~")
                wait_panel(terminal, b"sentinel", lambda y, x: y == 4 and x < 60)
            duration = (time.perf_counter_ns() - start) / 1e6
            if operation in ("F5", "F6"):
                wait_background_finished(terminal)
            if timings is not None:
                timings["panel_ms"] = round(duration, 3)
                timings["ready_ms"] = round((time.perf_counter_ns() - start) / 1e6, 3)
        except Exception:
            if terminal.log.exists():
                print(terminal.log.read_text(errors="replace")[-3500:], file=sys.stderr)
            raise
        finally:
            terminal.close()

        if sentinel.read_bytes() != b"keep":
            raise RuntimeError("an unselected file changed")
        if operation == "F8":
            if tree.exists():
                raise RuntimeError("the deleted directory is still present")
        elif sparse:
            original = tree / "sparse.dat"
            copied = destination / "workload" / "sparse.dat"
            info = copied.stat()
            if info.st_size != SPARSE_SIZE or info.st_blocks * 512 > 1024 * 1024:
                raise RuntimeError("the destination did not preserve the sparse file")
            if digest(original) != digest(copied):
                raise RuntimeError("the copied sparse file differs")
        elif dense:
            copied = destination / "workload" / "dense.dat"
            if copied.stat().st_size != size or digest(copied) != payload:
                raise RuntimeError("the dense copy differs")
            if digest(tree / "dense.dat") != payload:
                raise RuntimeError("the dense source changed")
        else:
            output = destination / "workload"
            verify_regular_tree(output, count, payload)
            if operation == "F6" and (tree.exists() or (same_volume and output.stat().st_ino != inode)):
                raise RuntimeError("the directory move did not preserve the expected state")
            if operation == "F5":
                verify_regular_tree(tree, count, payload)
        return round(duration, 3)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=pathlib.Path)
    parser.add_argument("candidate", type=pathlib.Path)
    parser.add_argument("--operation", choices=SCENARIOS)
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--warmup-pairs", type=int, default=0)
    parser.add_argument("--files", type=int)
    parser.add_argument("--sparse", action="store_true", help="F5 with one sparse file and CoW disabled")
    parser.add_argument("--large-bytes", type=int, help="F5 with one dense file of this size")
    parser.add_argument("--baseline-cow", type=int, choices=(0, 1))
    parser.add_argument("--candidate-cow", type=int, choices=(0, 1))
    parser.add_argument("--destination-root", type=pathlib.Path, help="temporary target on another volume")
    parser.add_argument("--reuse-source", action="store_true", help="keep one source tree for ordinary F5")
    parser.add_argument("--baseline-workers", type=int, help="override the baseline's small-copy worker count")
    parser.add_argument("--candidate-workers", type=int, help="override the candidate's small-copy worker count")
    args = parser.parse_args()
    if args.pairs < 1 or args.warmup_pairs < 0 or (args.files is not None and args.files < 1):
        parser.error("pairs and files must be positive, warmup pairs must be nonnegative")
    if args.sparse and (args.operation not in (None, "F5") or args.files is not None):
        parser.error("--sparse selects its own F5 fixture")
    dense = args.large_bytes is not None
    if dense and (args.large_bytes < 1 or args.operation != "F5" or args.files is not None or args.sparse):
        parser.error("--large-bytes selects its own --operation F5 fixture")
    if args.destination_root and args.operation not in ("F5", "F6"):
        parser.error("--destination-root requires F5 or F6")
    if args.reuse_source and (args.operation != "F5" or args.sparse):
        parser.error("--reuse-source requires ordinary --operation F5")
    executables = [str(path.resolve(strict=True)) for path in (args.baseline, args.candidate)]
    scenarios = ("F5",) if args.sparse else (args.operation,) if args.operation else SCENARIOS
    with tempfile.TemporaryDirectory(prefix="far2l-ops-input-") as directory:
        for scenario in scenarios:
            count, size = SCENARIOS[scenario]
            count, size = (1, SPARSE_SIZE) if args.sparse else (args.files or count, size)
            if dense:
                count, size = 1, args.large_bytes
            shared = None
            if args.reuse_source:
                source = pathlib.Path(directory).resolve() / "left"
                shared = (source, make_dense_fixture(source, size) if dense else make_regular_fixture(source, count, size))
            results = [[], []]
            ready = [[], []]
            print(json.dumps({"operation": scenario, "files": count, "size": size,
                              "sparse": args.sparse, "reuse_source": args.reuse_source,
                              "workers": [args.baseline_workers, args.candidate_workers],
                              "cow": [args.baseline_cow, args.candidate_cow], "dense": dense,
                              "cross_volume": args.destination_root is not None,
                              "warmup_pairs": args.warmup_pairs}), flush=True)
            for pair in range(-args.warmup_pairs, args.pairs):
                for variant in (0, 1) if pair % 2 == 0 else (1, 0):
                    workers = (args.baseline_workers, args.candidate_workers)[variant]
                    cow = (args.baseline_cow, args.candidate_cow)[variant]
                    timings = {}
                    ms = run(executables[variant], scenario, count, size, args.sparse, shared, workers,
                             dense=dense, cow=cow, destination_root=args.destination_root, timings=timings)
                    if pair < 0:
                        continue
                    results[variant].append(ms)
                    ready[variant].append(timings["ready_ms"])
                    print(json.dumps({"variant": variant, "milliseconds": ms, **timings}), flush=True)
            print(json.dumps({"median_ms": list(map(statistics.median, results)),
                              "median_ready_ms": list(map(statistics.median, ready))}), flush=True)


if __name__ == "__main__":
    main()
