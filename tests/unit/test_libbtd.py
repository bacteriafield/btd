"""libbtd: the cache of installed packages, its plans, and comparing them."""

import ctypes
import os
import sqlite3
from contextlib import closing
from pathlib import Path

import pytest

from testkit.native import Error, NativeError, OutPointer, bind, check
from testkit.process import run

RPMDB = Path("/usr/lib/sysimage/rpm/rpmdb.sqlite")


@bind
def ut_installed(rpmdb: bytes, cache: bytes, out: OutPointer, /) -> Error: ...


@bind
def ut_plan(action: int, specs: bytes, out: OutPointer, /) -> Error: ...


@bind
def ut_plan_same(a: bytes, b: bytes, /) -> bool: ...


INSTALL, REMOVE = 0, 1


def installed(rpmdb: Path, cache: Path) -> list[str]:
    """Return the installed packages, as libbtd sees them."""
    out = ctypes.c_void_p()
    check(ut_installed(bytes(rpmdb), bytes(cache), out))
    return ctypes.string_at(out).decode().splitlines() if out.value else []


def plan(action: int, specs: str) -> list[str]:
    """Return what libbtd plans."""
    out = ctypes.c_void_p()
    check(ut_plan(action, specs.encode(), out))
    return ctypes.string_at(out).decode().splitlines() if out.value else []


@pytest.fixture
def rpmdb(tmp_path: Path) -> Path:
    """Return a copy of the rpmdb, small enough to read over and over."""
    small = tmp_path / "rpmdb.sqlite"
    with closing(sqlite3.connect(f"file:{RPMDB}?mode=ro&immutable=1", uri=True)) as source:
        rows = source.execute("SELECT hnum, blob FROM Packages LIMIT 40").fetchall()
    with closing(sqlite3.connect(small)) as db, db:
        db.execute("CREATE TABLE Packages (hnum INTEGER PRIMARY KEY AUTOINCREMENT, blob BLOB NOT NULL)")
        db.executemany("INSERT INTO Packages VALUES (?, ?)", rows)
    return small


@pytest.mark.fedora
def test_installed_packages_are_rpms(tmp_path: Path) -> None:
    query = ["rpm", "-qa", "--qf", r"%{NAME}|%|EPOCH?{%{EPOCH}:}|%{VERSION}-%{RELEASE}|%{ARCH}\n"]
    theirs = [line for line in run(query).stdout.splitlines() if not line.startswith("gpg-pubkey|")]
    fresh, cached = installed(RPMDB, tmp_path), installed(RPMDB, tmp_path)
    # An epoch of zero is the same as none.
    assert sorted(line.rpartition("|")[0] for line in fresh) == sorted(
        line.replace("|0:", "|") for line in theirs
    )
    assert cached == fresh


@pytest.mark.fedora
def test_the_cache_is_private_and_reused(rpmdb: Path, tmp_path: Path) -> None:
    packages = installed(rpmdb, tmp_path / "cache")
    cache = tmp_path / "cache" / "installed.solv"
    assert cache.stat().st_mode & 0o777 == 0o600
    written = cache.stat().st_ino
    assert installed(rpmdb, tmp_path / "cache") == packages
    assert cache.stat().st_ino == written
    assert [path.name for path in cache.parent.iterdir()] == [cache.name]


@pytest.mark.fedora
def test_a_changed_rpmdb_is_read_again(rpmdb: Path, tmp_path: Path) -> None:
    packages = installed(rpmdb, tmp_path / "cache")
    before = rpmdb.stat()
    with closing(sqlite3.connect(rpmdb)) as db, db:
        db.execute("DELETE FROM Packages WHERE hnum = (SELECT max(hnum) FROM Packages)")
    # Even when the file's size and time say nothing.
    os.utime(rpmdb, ns=(before.st_atime_ns, before.st_mtime_ns))
    assert rpmdb.stat().st_size == before.st_size
    assert len(installed(rpmdb, tmp_path / "cache")) == len(packages) - 1


@pytest.mark.fedora
@pytest.mark.parametrize("damage", ["truncated", "garbled", "writable", "link", "directory", "fifo"])
def test_a_cache_not_to_trust_is_not_used(rpmdb: Path, tmp_path: Path, damage: str) -> None:
    packages = installed(rpmdb, tmp_path / "cache")
    cache = tmp_path / "cache" / "installed.solv"
    whole = cache.read_bytes()
    elsewhere = tmp_path / "elsewhere"
    match damage:
        case "truncated":
            cache.write_bytes(whole[: len(whole) // 2])
        case "garbled":
            cache.write_bytes(whole[:200] + bytes(byte ^ 0x55 for byte in whole[200:]))
        case "writable":
            cache.chmod(0o666)
        case "link":
            elsewhere.write_bytes(b"not to be touched")
            cache.unlink()
            cache.symlink_to(elsewhere)
        case "directory":
            cache.unlink()
            cache.mkdir()
        case _:
            cache.unlink()
            os.mkfifo(cache)
    assert installed(rpmdb, tmp_path / "cache") == packages
    if damage == "link":
        assert elsewhere.read_bytes() == b"not to be touched"
    if damage != "directory":
        assert not cache.is_symlink()
        assert cache.read_bytes() == whole


@pytest.mark.fedora
def test_without_a_place_for_the_cache(rpmdb: Path) -> None:
    assert installed(rpmdb, Path("/proc/nowhere"))


def test_same_plans() -> None:
    plans = b"0:1:app:1 0:2:lib:1 1:1:tool:2 <tool:1"
    assert ut_plan_same(plans, b"1:1:tool:2 <tool:1 0:2:lib:1 0:1:app:1")
    assert ut_plan_same(b"", b"")


@pytest.mark.parametrize(
    "other",
    [
        "0:1:app:1",
        "0:1:app:1 0:2:lib:2 1:1:tool:2 <tool:1",  # a version
        "0:1:app:1 0:1:lib:1 1:1:tool:2 <tool:1",  # a reason
        "0:1:app:1 4:2:lib:1 1:1:tool:2 <tool:1",  # an action
        "0:1:app:1 0:2:lib:1 1:1:tool:2",
        "0:1:app:1 0:2:lib:1 1:1:tool:2 <tool:0",
        "0:1:app:1 0:2:lib:1 <tool:1 1:1:tool:2",
    ],
)
def test_plans_that_differ(other: str) -> None:
    assert not ut_plan_same(b"0:1:app:1 0:2:lib:1 1:1:tool:2 <tool:1", other.encode())


@pytest.mark.fedora
@pytest.mark.parametrize(
    ("action", "spec"), [(INSTALL, "nosuchpackage"), (INSTALL, "vim*"), (INSTALL, "bash"), (REMOVE, "sudo")]
)
def test_what_is_left_to_libdnf5(action: int, spec: str) -> None:
    """Patterns, what is installed already, protected packages..."""
    with pytest.raises(NativeError):
        plan(action, spec)
