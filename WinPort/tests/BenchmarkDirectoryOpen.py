#!/usr/bin/env python3
"""Time opening a directory from its parent in the real far2l terminal UI."""

import argparse
import errno
import fcntl
import json
import os
import pathlib
import pty
import re
import select
import signal
import statistics
import struct
import sys
import tempfile
import termios
import time


CSI = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")


class Terminal:
    def __init__(self, executable, profile, parent, other, mode, options=(), extra_environment=None):
        self.output = bytearray()
        self.log = profile / "far2l.log"
        environment = dict(os.environ, TERM="xterm-256color", FAR2L_STD=str(self.log))
        environment.pop("FAR2L_TEST_ENUMERATION", None)
        if mode:
            environment["FAR2L_TEST_ENUMERATION"] = mode
        if extra_environment:
            environment.update(extra_environment)
        # A fresh profile selects its UI language from LC_CTYPE after parsing -set.
        locale = "en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8"
        environment.update(LC_ALL=locale, LANG=locale, LANGUAGE="en")
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
            argv = [
                executable, "--tty", "--nodetect", "--mortal", *options, "-u", str(profile),
                "-cd", str(parent), "-cd", str(other),
            ]
            os.execve(executable, argv, environment)

    def read(self, timeout):
        if not select.select([self.fd], [], [], max(0, timeout))[0]:
            return False
        try:
            data = os.read(self.fd, 32768)
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            data = b""
        if not data:
            raise RuntimeError("far2l closed its terminal")
        self.output.extend(data)
        return True

    def wait_for(self, *markers):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            visible = CSI.sub(b"", self.output)
            if all(marker in visible for marker in markers):
                self.output.clear()
                return
            if not self.read(deadline - time.monotonic()):
                break
        raise RuntimeError(f"terminal did not show {markers!r}")

    def drain(self, duration):
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline:
            self.read(deadline - time.monotonic())
        self.output.clear()

    def send(self, keys):
        os.write(self.fd, keys)

    def select_first(self):
        self.wait_for(b"Help - FAR2L")
        self.send(b"\x1b")
        self.wait_for(b"OSC52")
        self.send(b"\x1b")
        self.drain(0.125)
        self.send(b"\x1b[B")
        self.drain(0.05)

    def panel_reads(self, directory):
        suffix = b" path=" + os.fsencode(directory)
        return sum(line.startswith(b"PanelRead ") and line.endswith(suffix)
                   for line in self.log.read_bytes().splitlines())

    def wait_panel_refresh(self, directory, previous_reads):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if self.panel_reads(directory) > previous_reads:
                return
            self.read(0.01)
        raise RuntimeError(f"panel did not refresh {directory}")

    def close(self):
        os.close(self.fd)
        try:
            os.kill(self.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            if os.waitpid(self.pid, os.WNOHANG)[0]:
                return
            time.sleep(0.01)


def measure(executable, fixture, opens, mode, phase_report=False, *, allow_missing_profiler=False):
    with tempfile.TemporaryDirectory(prefix="far2l-open-profile-") as directory:
        parent = fixture / "left"
        terminal = Terminal(executable, pathlib.Path(directory), parent, fixture / "right", mode)
        try:
            terminal.select_first()

            samples = []
            for _ in range(opens + 1):
                start = time.perf_counter_ns()
                terminal.send(b"\r")
                terminal.wait_for(b"f-000000", os.fsencode(parent / "sample") + b"}")
                samples.append(round((time.perf_counter_ns() - start) / 1e6, 3))

                terminal.send(b"\x1b[H\r")  # Home, then Enter on "..".
                terminal.wait_for(os.fsencode(parent) + b"}")
                terminal.drain(0.025)
            phases = []
            if phase_report:
                suffix = f" path={parent / 'sample'}"
                rows = [line for line in terminal.log.read_text(errors="replace").splitlines()
                        if line.startswith("PanelRead ")]
                for line in rows:
                    if line.endswith(suffix):
                        phases.append({name: int(value) for name, value in
                                       (field.split("=") for field in line[10:-len(suffix)].split())})
                if (rows or not allow_missing_profiler) and (
                        len(phases) != len(samples) or any(row["error"] not in (0, errno.ENOLINK) for row in phases)):
                    raise RuntimeError(f"missing or failed panel reads: {phases!r}")
            return samples[0], samples[1:], phases
        except Exception:
            if terminal.log.exists():
                print(terminal.log.read_text(errors="replace")[-3500:], file=sys.stderr)
            raise
        finally:
            terminal.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=pathlib.Path)
    parser.add_argument("candidate", type=pathlib.Path)
    parser.add_argument("--entries", type=int, default=100000)
    parser.add_argument("--dirs-percent", type=int, default=0, choices=range(101), metavar="0..100")
    parser.add_argument("--sessions", type=int, default=4, help="sessions per build")
    parser.add_argument("--opens", type=int, default=8, help="timed re-entries per session")
    parser.add_argument("--baseline-mode", help="FAR2L_TEST_ENUMERATION value in a TESTING build")
    parser.add_argument("--candidate-mode", help="FAR2L_TEST_ENUMERATION value in a TESTING build")
    parser.add_argument("--phase-report", action="store_true", help="record diagnostic panel timings in a TESTING build")
    parser.add_argument("--fixture-root", type=pathlib.Path, help="directory on the volume to benchmark")
    args = parser.parse_args()
    if min(args.entries, args.sessions, args.opens) < 1:
        parser.error("entries, sessions and opens must be positive")

    executables = [str(args.baseline.resolve(strict=True)), str(args.candidate.resolve(strict=True))]
    modes = [args.baseline_mode, args.candidate_mode]
    if args.phase_report:
        os.environ["FAR2L_TEST_PANEL_PROFILE"] = "1"
    first_results = [[], []]
    results = [[], []]
    with tempfile.TemporaryDirectory(prefix="far2l-open-fixture-", dir=args.fixture_root) as directory:
        root = pathlib.Path(directory).resolve()
        child = root / "left" / "sample"
        child.mkdir(parents=True)
        (root / "right").mkdir()
        for i in range(args.entries):
            entry = child / f"f-{i:06}.dat"
            if i % 100 < args.dirs_percent:
                entry.mkdir()
            else:
                entry.touch()

        print(json.dumps({"entries": args.entries, "dir_percent": args.dirs_percent,
                          "modes": modes, "sessions": args.sessions, "opens": args.opens}), flush=True)
        for repeat in range(args.sessions):
            for variant in (0, 1) if repeat % 2 == 0 else (1, 0):
                first, samples, phases = measure(executables[variant], root, args.opens, modes[variant],
                                                 args.phase_report, allow_missing_profiler=variant == 0)
                first_results[variant].append(first)
                results[variant].extend(samples)
                print(json.dumps({"variant": variant, "first_ms": first, "opens_ms": samples,
                                  **({"phases": phases} if args.phase_report else {})}), flush=True)
    print(json.dumps({"median_first_ms": list(map(statistics.median, first_results)),
                      "median_open_ms": list(map(statistics.median, results))}))


if __name__ == "__main__":
    main()
