"""Running programs: what they print, how long they take, how much memory they use."""

import os
import pty
import subprocess
import time
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from typing import Final, Self

type Argv = Sequence[str]

# dnf5's progress while it loads repositories, which depends on what its cache
# already had: the lines opening and closing it, and between them the progress
# bars and mirror errors of what it downloads (filelists, the first time a
# `provides` needs them).
LOADING: Final = "Updating and loading repositories:"
LOADED: Final = "Repositories loaded."
DOWNLOADS: Final = (" ", ">>> ")

# Starts of the stderr lines that say nothing about the answer: dnf5's
# progress while it loads repositories, and btd's warning when run as root.
NOISE: Final = (LOADING, "Last metadata expiration check:", LOADED, "warning: avoid running btd as root")


@dataclass(frozen=True, slots=True, kw_only=True)
class Output:
    """What a program printed and returned."""

    stdout: str
    stderr: str
    code: int

    def without_noise(self) -> Self:
        """Drop the stderr lines that differ on purpose."""
        kept: list[str] = []
        loading = False
        for line in self.stderr.splitlines(keepends=True):
            loading = line.startswith(LOADING) or (loading and not line.startswith(LOADED))
            if not line.startswith(NOISE) and not (loading and line.startswith(DOWNLOADS)):
                kept.append(line)
        return type(self)(stdout=self.stdout, stderr="".join(kept), code=self.code)


def environment(extra: Mapping[str, str] | None = None) -> dict[str, str]:
    """Return this process's environment in the C locale, plus ``extra``."""
    return {**os.environ, "LC_ALL": "C.UTF-8", **(extra or {})}


def run(argv: Argv, *, stdin: str = "", env: Mapping[str, str] | None = None, timeout: float = 300) -> Output:
    """Run a program to its end, whatever it returns."""
    done = subprocess.run(
        argv,
        input=stdin,
        capture_output=True,
        text=True,
        check=False,
        timeout=timeout,
        env=environment(env),
    )
    return Output(stdout=done.stdout, stderr=done.stderr, code=done.returncode)


@dataclass(frozen=True, slots=True, order=True)
class Usage:
    """The cost of one run."""

    seconds: float
    max_rss_kib: int


# What both programs end their question with.
QUESTION: Final = b"[y/N]"


def measure_question(argv: Argv, env: Mapping[str, str] | None = None) -> Usage:
    """Time a program until it asks whether to go on, and answer no.

    It runs in a terminal: into a pipe, dnf5 only writes its question after
    the answer. The memory is the whole run's. A program that ends without
    asking had nothing to do, which is an error here.
    """
    ours, theirs = pty.openpty()
    try:
        start = time.perf_counter()
        with subprocess.Popen(
            argv, stdin=theirs, stdout=theirs, stderr=theirs, env=environment(env), start_new_session=True
        ) as child:
            os.close(theirs)
            printed = b""
            while QUESTION not in printed:
                if not (more := _read_terminal(ours)):
                    raise subprocess.CalledProcessError(child.wait(), list(argv), printed)
                printed += more
            elapsed = time.perf_counter() - start
            os.write(ours, b"n\n")
            while _read_terminal(ours):
                pass
            _, status, usage = os.wait4(child.pid, 0)
            child.returncode = os.waitstatus_to_exitcode(status)
    finally:
        os.close(ours)
    return Usage(elapsed, usage.ru_maxrss)


def _read_terminal(terminal: int) -> bytes:
    """Read what there is, or nothing once the program closed its side."""
    try:
        return os.read(terminal, 65536)
    except OSError:  # how Linux says so
        return b""


def measure(argv: Argv, env: Mapping[str, str] | None = None) -> Usage:
    """Time one run of a program that must succeed, with its output discarded.

    ``wait4`` reports the peak memory of exactly that child, which
    ``getrusage`` cannot: it keeps the highest value of every child so far.
    """
    null = os.open(os.devnull, os.O_RDWR)
    try:
        redirect = [(os.POSIX_SPAWN_DUP2, null, fd) for fd in (0, 1, 2)]
        start = time.perf_counter()
        pid = os.posix_spawnp(argv[0], list(argv), environment(env), file_actions=redirect)
        _, status, usage = os.wait4(pid, 0)
        elapsed = time.perf_counter() - start
    finally:
        os.close(null)
    if code := os.waitstatus_to_exitcode(status):
        raise subprocess.CalledProcessError(code, list(argv))
    return Usage(elapsed, usage.ru_maxrss)
