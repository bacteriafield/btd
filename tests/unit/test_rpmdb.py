"""The SQLite reader against SQLite itself, and the rpmdb against rpm."""

import ctypes
import sqlite3
from collections.abc import Callable, Sequence
from contextlib import closing
from enum import IntEnum
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NamedTuple

import pytest
from hypothesis import given, settings
from hypothesis import strategies as st

from btd_harness.native import I64, Error, NativeError, OutPointer, bind, check
from btd_harness.process import run


@bind
def ut_sqlite_dump(path: bytes, table: bytes, out: OutPointer, /) -> Error: ...


@bind
def ut_sqlite_get(path: bytes, table: bytes, rowid: I64, out: OutPointer, /) -> Error: ...


@bind
def ut_rpmdb_dump(out: OutPointer, /) -> Error: ...


@bind
def ut_rpmdb_deps(name: bytes, kind: int, out: OutPointer, /) -> Error: ...


@bind
def ut_rpmdb_owners(path: bytes, out: OutPointer, /) -> Error: ...


def text[*Ts](function: Callable[[*Ts, ctypes.c_void_p], bytes | None], *args: *Ts) -> str:
    """Call a function whose last argument receives a string."""
    out = ctypes.c_void_p()
    check(function(*args, out))
    return ctypes.string_at(out).decode() if out.value else ""


class Kind(IntEnum):
    """The kinds of ``enum rpm_dep``, with rpm's query tag for each."""

    PROVIDES = 0
    REQUIRES = 1
    RECOMMENDS = 2


class Row(NamedTuple):
    """A row of the made-up tables: a rowid, an integer and a blob."""

    rowid: int
    number: int
    data: bytes

    def dump(self) -> str:
        """Format the row like the C side does."""
        return f"{self.rowid}|{self.number}|{self.data.hex()}\n"


i64 = st.integers(-(2**63), 2**63 - 1)
blobs = st.one_of(
    st.binary(max_size=60), st.integers(0, 40_000).map(lambda size: bytes(range(256)) * (size // 256))
)
tables = st.lists(st.builds(Row, i64, i64, blobs), max_size=150, unique_by=lambda row: row.rowid)


def write_db(path: Path, page_size: int, rows: Sequence[Row]) -> None:
    with closing(sqlite3.connect(path)) as db:
        db.execute(f"PRAGMA page_size={page_size}")
        db.execute("CREATE TABLE t (id INTEGER PRIMARY KEY, number INTEGER, data BLOB)")
        db.execute("CREATE TABLE other (x)")
        db.commit()
        # The first column of a rowid table is stored as NULL; put the number
        # and the blob in the first two instead.
        db.execute("CREATE TABLE rows (number INTEGER, data BLOB)")
        db.executemany("INSERT INTO rows (rowid, number, data) VALUES (?, ?, ?)", rows)
        db.commit()


@settings(max_examples=60)
@given(tables, st.sampled_from([512, 1024, 4096, 65536]))
def test_reads_what_sqlite_writes(rows: list[Row], page_size: int) -> None:
    """Cover multi-level b-trees, overflow chains, every integer width and negative rowids."""
    with TemporaryDirectory() as directory:
        path = Path(directory) / "db.sqlite"
        write_db(path, page_size, rows)
        raw = str(path).encode()
        assert text(ut_sqlite_dump, raw, b"rows") == "".join(row.dump() for row in sorted(rows))
        for row in rows[:10]:
            assert text(ut_sqlite_get, raw, b"rows", row.rowid) == row.dump()


def test_missing_rows_and_other_files(tmp_path: Path) -> None:
    path = tmp_path / "db.sqlite"
    write_db(path, 4096, [Row(1, 2, b"x")])
    with pytest.raises(NativeError):
        text(ut_sqlite_get, str(path).encode(), b"rows", 7)
    path.write_bytes(b"not a database" * 100)
    with pytest.raises(NativeError, match="not an sqlite file"):
        text(ut_sqlite_dump, str(path).encode(), b"rows")


def test_refuses_a_database_being_written(tmp_path: Path) -> None:
    path = tmp_path / "db.sqlite"
    write_db(path, 4096, [Row(1, 2, b"x")])
    path.with_name("db.sqlite-wal").write_bytes(b"changes not in the main file yet")
    with pytest.raises(NativeError, match="write-ahead log"):
        text(ut_sqlite_dump, str(path).encode(), b"rows")


@pytest.mark.fedora
def test_every_installed_package_matches_rpm() -> None:
    nevra = "%{NAME}-%|EPOCH?{%{EPOCH}:}|%{VERSION}-%{RELEASE}.%{ARCH}"
    query = nevra + "|%{LONGSIZE}|%{INSTALLTIME}|%{VENDOR}|%{SUMMARY}\\n"
    lines = run(["rpm", "-qa", "--qf", query]).stdout.splitlines()
    # btd, like dnf5, leaves out an epoch of 0 even when the package sets it.
    want = [line.replace("-0:", "-", 1) for line in lines if not line.startswith("gpg-pubkey")]
    assert sorted(text(ut_rpmdb_dump).splitlines()) == sorted(want)


@pytest.mark.fedora
@pytest.mark.parametrize("kind", Kind)
def test_dependencies_match_rpm(kind: Kind) -> None:
    tag = kind.name.removesuffix("S")
    query = f"[%{{{tag}NAME}} %{{{tag}VERSION}}\n]"
    assert text(ut_rpmdb_deps, b"dnf5", kind) == run(["rpm", "-q", "dnf5", "--qf", query]).stdout


@pytest.mark.fedora
def test_file_owners() -> None:
    assert text(ut_rpmdb_owners, b"/usr/bin/bash") == "bash\n"
    assert "filesystem" in text(ut_rpmdb_owners, b"/usr/share").splitlines()
    assert text(ut_rpmdb_owners, b"/no/such/file") == ""
